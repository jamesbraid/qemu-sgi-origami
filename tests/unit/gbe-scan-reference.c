/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Baseline: 31bd5b20a136c5c7ae13ee85a7e6ce6ef7eafd7d hw/display/sgi/gbe.c.
 * Frozen resolver; only the state type, RAM read and clock check changed.
 */
#include "qemu/osdep.h"
#include "hw/display/sgi/gbe-scan.h"
#include "gbe-scan-reference.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"

#define FROZEN_CMAP_COUNT 4608

static unsigned lo(uint32_t value)
{
    return value & 4095;
}

static unsigned hi(uint32_t value)
{
    return (value >> 12) & 4095;
}

static void unsupported(const char *what)
{
    qemu_log_mask(LOG_UNIMP, "sgi-o2-gbe: unsupported %s\n", what);
}

/* Endpoints equal to the period alias zero; larger comparators never match. */
static void table_input(uint8_t *flags, const char *name)
{
    /* Bit zero records initialization; bit one suppresses repeated reports. */
    if (!(*flags & 3)) {
        unsupported(name);
        *flags |= 2;
    }
}

static unsigned interval(GBEScan *s, unsigned index, unsigned start,
                         unsigned end, unsigned period)
{
    if (!period || start > period || end > period) {
        if (!(s->invalid_timing_reported & BIT(index))) {
            unsupported("timing interval");
            s->invalid_timing_reported |= BIT(index);
        }
        return 0;
    }
    return (end % period + period - start % period) % period;
}

static unsigned distance(unsigned point, unsigned start, unsigned period)
{
    return (point + period - start % period) % period;
}

static bool plane_held(GBEScan *s, unsigned plane)
{
    return plane ? s->ovr[0] & BIT(13) : s->frm[0] & BIT(15);
}

typedef struct GBEPlaneRow {
    uint64_t address;
    bool valid;
    uint8_t bytes[512];
} GBEPlaneRow;

static uint32_t plane_pixel(GBEScan *s, const GBEScanHost *host,
                            unsigned plane, uint64_t stream, GBEPlaneRow *cache)
{
    uint32_t shape = plane ? s->ovr[0] : s->frm[0];
    uint32_t ctl = plane ? s->ovr[1] : s->frm[2];
    unsigned depth = plane ? 0 : (shape >> 13) & 3;
    unsigned bpp = 1u << depth;
    unsigned width = (((shape >> 5) & 255) * 512 + (shape & 31) * 32) / bpp;
    unsigned tiles = ((shape >> 5) & 255) + !!(shape & 31);
    uint64_t x, y, index, addr;
    uint16_t entry;

    if (plane_held(s, plane) || !(ctl & 1) || s->plane_fault[plane] ||
        !s->list_count[plane]) {
        return 0;
    }
    if (!width || depth == 3) {
        s->plane_fault[plane] = true;
        unsupported("plane depth or storage width");
        return 0;
    }
    x = stream % width;
    y = stream / width;
    index = (y / 128) * tiles + x / (512 / bpp);
    if (y >= (s->frm[1] >> 16) || index >= s->list_count[plane]) {
        unsupported("pixel stream beyond storage height");
        s->plane_fault[plane] = true;
        return 0;
    }
    entry = s->lists[plane][index];
    if (!entry) {
        return 0;
    }
    addr = ((uint64_t)entry << 16) + (y % 128) * 512;
    if (!cache->valid || cache->address != addr) {
        if (!host->dma_read(host->opaque, addr, cache->bytes,
                            sizeof(cache->bytes))) {
            s->plane_fault[plane] = true;
            return 0;
        }
        cache->address = addr;
        cache->valid = true;
    }
    unsigned offset = (x % (512 / bpp)) * bpp;
    return bpp == 1 ? cache->bytes[offset] : bpp == 2 ?
           lduw_be_p(cache->bytes + offset) : ldl_be_p(cache->bytes + offset);
}

static bool did_read(GBEScan *s, const GBEScanHost *host, unsigned offset,
                     unsigned size, uint32_t *result)
{
    if (offset > 65536 - size) {
        goto fail;
    }
    for (unsigned pos = offset; pos < offset + size;) {
        unsigned first = pos;
        if (s->did_valid[pos]) {
            pos++;
            continue;
        }
        while (pos < offset + size && !s->did_valid[pos]) {
            pos++;
        }
        if (!host->dma_read(host->opaque,
                            ((uint64_t)(s->fetched_did & 65535) << 16) +
                            first, s->did_cache + first, pos - first)) {
            goto fail;
        }
        memset(s->did_valid + first, 1, pos - first);
    }
    *result = size == 4 ? ldl_be_p(s->did_cache + offset) :
                        lduw_be_p(s->did_cache + offset);
    return true;
fail:
    s->did_fault = true;
    unsupported("DID table extent");
    return false;
}

static unsigned display_id(GBEScan *s, const GBEScanHost *host,
                           unsigned raster_x, unsigned raster_y)
{
    unsigned xp = lo(s->vt[1]), yp = hi(s->vt[1]);
    int x, y, last = -1;
    uint32_t entry = 0;
    unsigned offset = 0;

    if (!(s->fetched_did & BIT(16)) || s->did_fault) {
        return 0;
    }
    if (xp <= 20) {
        unsupported("DID horizontal alignment");
        return 0;
    }
    x = (int)distance(raster_x, lo(s->vt[17]), xp) - 20;
    y = (sextract32(s->vt[17], 12, 12) +
         distance(raster_y, hi(s->vt[4]), yp) + 1) & 4095;
    if (x < 0 || x > 2047 || y > 2047) {
        unsupported("DID coordinate");
        return 0;
    }
    for (unsigned i = 0; i < 16384; i++) {
        if (!did_read(s, host, i * 4, 4, &entry)) {
            return 0;
        }
        int end = entry & 2047;
        if (end <= last) {
            goto malformed;
        }
        if (y <= end) {
            offset = ((entry >> 19) & 127) * 512 +
                     ((entry >> 11) & 255) * 2;
            break;
        }
        last = end;
        if (i == 16383) {
            goto malformed;
        }
    }
    last = -1;
    unsigned limit = (offset & ~511u) + 512;
    for (; offset + 2 <= limit; offset += 2) {
        if (!did_read(s, host, offset, 2, &entry)) {
            return 0;
        }
        int end = entry & 2047;
        if (end <= last) {
            goto malformed;
        }
        if (x <= end) {
            return entry >> 11;
        }
        last = end;
    }
malformed:
    s->did_fault = true;
    unsupported("malformed DID runs");
    return 0;
}

static uint32_t color_map(GBEScan *s, unsigned index)
{
    if (index >= FROZEN_CMAP_COUNT) {
        unsupported("color-map index");
        return 0;
    }
    table_input(&s->cmap_written[index], "uninitialized color-map entry");
    return s->cmap[index] >> 8;
}

static uint32_t gamma_map(GBEScan *s, uint32_t color)
{
    unsigned r = color >> 16 & 255, g = color >> 8 & 255, b = color & 255;
    table_input(&s->gmap_written[r], "uninitialized gamma entry");
    table_input(&s->gmap_written[g], "uninitialized gamma entry");
    table_input(&s->gmap_written[b], "uninitialized gamma entry");
    return (s->gmap[r] >> 8 & 0xff0000) |
           (s->gmap[g] >> 8 & 0x00ff00) |
           (s->gmap[b] >> 8 & 0x0000ff);
}

static unsigned expand(unsigned value, unsigned bits)
{
    switch (bits) {
    case 2: return value * 85;
    case 3: return value << 5 | value << 2 | value >> 1;
    case 4: return value * 17;
    case 5: return value << 3 | value >> 2;
    default:
        g_assert_not_reached();
    }
}

static uint32_t normal_color(GBEScan *s, uint32_t pixel, unsigned id)
{
    unsigned wid = s->wid[id], buffer = wid & 3, mode = wid >> 2 & 7;
    unsigned depth = s->frm[0] >> 13 & 3;
    unsigned bits = 8u << depth, cm = wid >> 5 & 31;
    unsigned need[] = { 8, 16, 8, 16, 16, 32 };
    unsigned r, g, b;
    uint32_t color;

    table_input(&s->wid_written[id], "uninitialized WID");
    if (mode >= 6 || !buffer || depth == 3) {
        goto invalid;
    }
    if (buffer != 3) {
        bits /= 2;
        pixel = buffer == 2 ? pixel >> bits : pixel & MAKE_64BIT_MASK(0, bits);
    }
    if (bits < need[mode]) {
        goto invalid;
    }
    switch (mode) {
    case 0:
        color = color_map(s, cm << 8 | (pixel & 255));
        break;
    case 1:
        color = color_map(s, pixel & 4095);
        break;
    case 2:
        r = expand(pixel >> 5 & 7, 3);
        g = expand(pixel >> 2 & 7, 3);
        b = expand(pixel & 3, 2);
        goto rgb;
    case 3:
        r = expand(pixel >> 12 & 15, 4);
        g = expand(pixel >> 8 & 15, 4);
        b = expand(pixel >> 4 & 15, 4);
        goto rgb;
    case 4:
        r = expand(pixel >> 10 & 31, 5);
        g = expand(pixel >> 5 & 31, 5);
        b = expand(pixel & 31, 5);
        goto rgb;
    case 5:
        r = pixel >> 24;
        g = pixel >> 16 & 255;
        b = pixel >> 8 & 255;
    rgb:
        color = cm ? (color_map(s, cm << 8 | r) & 0xff0000) |
                     (color_map(s, cm << 8 | g) & 0x00ff00) |
                     (color_map(s, cm << 8 | b) & 0x0000ff) :
                     r << 16 | g << 8 | b;
        break;
    default:
        g_assert_not_reached();
    }
    return wid & BIT(10) ? color : gamma_map(s, color);
invalid:
    unsupported("normal pixel mode or buffer depth");
    return 0;
}

/*
 * Where CRS_0 puts the glyph's top-left corner on the display; false if the
 * line period is too short for the 54-dot lead or the frame has no lines.
 */
static bool cursor_position(GBEScan *s, int *cx, int *cy)
{
    unsigned xp = lo(s->vt[1]), yp = hi(s->vt[1]);

    if (xp <= 54 || !yp) {
        return false;
    }
    *cx = (int16_t)s->crs[0] +
          (int)distance(lo(s->vt[15]) % xp, lo(s->vt[18]), xp) - 54;
    *cy = (int16_t)(s->crs[0] >> 16) + sextract32(s->vt[18], 12, 12) +
          distance(lo(s->vt[16]) % yp, hi(s->vt[4]), yp);
    return true;
}

static uint32_t cursor_color(GBEScan *s, unsigned x, unsigned y,
                              uint32_t under)
{
    int cx, cy;
    unsigned index;

    if (!(s->crs[1] & 1)) {
        return under;
    }
    if (!cursor_position(s, &cx, &cy)) {
        unsupported("cursor horizontal alignment");
        return under;
    }
    if (s->crs[1] & 2) {
        return (x == cx || y == cy) ? s->crs[2] >> 8 : under;
    }
    int gx = (int)x - cx, gy = (int)y - cy;
    if (gx < 0 || gy < 0 || gx >= 32 || gy >= 32) {
        return under;
    }
    index = s->glyph[gy * 2 + gx / 16] >> (30 - (gx % 16) * 2) & 3;
    return index ? s->crs[index + 1] >> 8 : under;
}

void frozen_gbe_scan_resolve_row(GBEScan *s, const GBEScanHost *host,
                                 unsigned y, uint32_t *dst)
{
    unsigned xp = lo(s->vt[1]), yp = hi(s->vt[1]);
    unsigned w = host->width;
    unsigned producer = interval(s, 13, hi(s->vt[13]), lo(s->vt[13]), xp);
    unsigned ph = interval(s, 14, hi(s->vt[14]), lo(s->vt[14]), yp);
    GBEPlaneRow cache[2] = { 0 };
    unsigned ry = yp ? (lo(s->vt[16]) + y) % yp : 0;
    unsigned py = yp ? distance(ry, hi(s->vt[14]), yp) : 0;

    /*
     * Approximation: with no pixel clock the console shows no picture.
     * What a monitor shows without one is not established.
     */
    if (!host->clocked) {
        memset(dst, 0, w * sizeof(*dst));
        return;
    }

    if (producer && producer + 2 <= xp) {
        producer += 2;
    } else {
        producer = 0;
    }
    for (unsigned x = 0; x < w; x++) {
        uint32_t color = 0;
        unsigned rx = xp ? (lo(s->vt[15]) + x) % xp : 0;
        unsigned px = xp ? distance(rx, (hi(s->vt[13]) + 19) % xp, xp) : 0;
        if (producer >= 3 && px < producer && py < ph) {
            uint64_t stream = (uint64_t)py * producer + px;
            uint32_t normal = plane_pixel(s, host, 0, stream, &cache[0]);
            uint32_t overlay = plane_pixel(s, host, 1, stream, &cache[1]);
            color = normal_color(s, normal, display_id(s, host, rx, ry));
            if (overlay) {
                color = gamma_map(s, color_map(s, 4352 + overlay));
            }
        }
        if (!(producer >= 3 && px < producer && py < ph)) {
            color = normal_color(s, 0, display_id(s, host, rx, ry));
        }
        dst[x] = cursor_color(s, x, y, color);
    }
}
