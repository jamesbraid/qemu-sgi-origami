/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Frozen reference: hw/mips/sgi/crime-engine.c at d4155b204cd, verbatim
 * but for the frozen_ entry-point names, the texture include path, the byte
 * order of linear 32-bit RGB colour transfers and the byte lanes of linear
 * and clip-ID clears.
 */
#include "qemu/osdep.h"
#include "hw/mips/sgi/crime-texture.h"
#include "hw/mips/sgi/crime-engine.h"
#include "frozen_crime_engine.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"
#include "qemu/host-utils.h"
#include "fpu/softfloat.h"
#include "qemu/units.h"

#define CRIME_CLIP_TLB 0x10016e0
#define CRIME_LINEAR_TLB 0x1001700
#define CRIME_TRANSFER 0x1003000
#define CRIME_TLB_ENTRY_MASK 0x800fffffU
#define CRIME_TRANSFER_PARAMETERS 10

typedef struct CrimeTransferSpan {
    uint64_t physical;
    uint64_t offset;
    unsigned length;
} CrimeTransferSpan;

typedef struct CrimeTransferSuppression {
    unsigned validity_clear;
    unsigned outside_mask;
} CrimeTransferSuppression;

static MemTxResult crime_transfer_fail(CrimeEngine *s, hwaddr offset,
                                       const char *reason)
{
    s->refusal->reason = reason;
    s->refusal->offset = offset;
    return MEMTX_ERROR;
}

static MemTxResult crime_ram_read(CrimeEngine *s, uint64_t address,
                                  void *data, unsigned length)
{
    return s->host->read(s->host->opaque, address, data, length) ?
           MEMTX_OK : MEMTX_ERROR;
}

static MemTxResult crime_ram_write(CrimeEngine *s, uint64_t address,
                                   const void *data, unsigned length)
{
    return s->host->write(s->host->opaque, address, data, length) ?
           MEMTX_OK : MEMTX_ERROR;
}

static void crime_note(CrimeEngine *s, CrimeNote note, uint64_t a, uint64_t b,
                       uint64_t c)
{
    s->host->note(s->host->opaque, note, a, b, c);
}

static void crime_healthy_memory_notice(CrimeEngine *s)
{
    if (!s->healthy_memory_reported) {
        crime_note(s, CRIME_NOTE_HEALTHY_MEMORY, 0, 0, 0);
        s->healthy_memory_reported = true;
    }
}

static bool crime_transfer_parameter(unsigned offset, unsigned *index)
{
    switch (offset) {
    case 0x00: case 0x08: case 0x18: case 0x20: case 0x28:
    case 0x30: case 0x38: case 0x40: case 0x48:
        *index = offset / 8;
        return true;
    default:
        return false;
    }
}

static bool crime_transfer_resolve(CrimeEngine *s, uint64_t physical,
                                   unsigned length, CrimeTransferSpan *span)
{
    uint64_t identity;

    if (!s->host->resolve(s->host->opaque, physical, length, &identity)) {
        return false;
    }
    span->physical = physical;
    span->offset = identity;
    span->length = length;
    return true;
}

static bool crime_transfer_spans(CrimeEngine *s, unsigned bank,
                                  uint32_t first, uint32_t last,
                                  CrimeTransferSpan *spans, unsigned *count,
                                  uint64_t *length,
                                  CrimeTransferSuppression *suppressed)
{
    uint64_t position = first;

    if (last < first) {
        return false;
    }
    *length = (uint64_t)last - first + 1;
    if (*length > 0x20000 - (first & 0xfff)) {
        return false;
    }
    *count = 0;
    while (position <= last) {
        unsigned entry_index = (position >> 12) & 31;
        uint64_t word = s->transfer.tlb[bank * 16 + entry_index / 2];
        uint32_t entry = entry_index & 1 ? word : word >> 32;
        unsigned bytes = MIN((uint64_t)(4096 - (position & 0xfff)),
                             (uint64_t)last - position + 1);
        uint64_t physical = ((uint64_t)(entry & 0xfffff) << 12) |
                            (position & 0xfff);

        /* Raw storage is retained; classification is a command policy. */
        if (!(entry & 0x80000000U) || (entry & ~CRIME_TLB_ENTRY_MASK)) {
            if (!suppressed) {
                return false;
            }
            if (!(entry & 0x80000000U)) {
                suppressed->validity_clear++;
            } else {
                suppressed->outside_mask++;
            }
        } else {
            if (!crime_transfer_resolve(s, physical, bytes, &spans[*count])) {
                return false;
            }
            (*count)++;
        }
        position += bytes;
    }
    return true;
}

static bool crime_transfer_overlap(const CrimeTransferSpan *a,
                                    const CrimeTransferSpan *b)
{
    return a->offset < b->offset + b->length &&
           b->offset < a->offset + a->length;
}

static MemTxResult crime_tiled_commit(CrimeEngine *s, hwaddr offset,
                                       const uint32_t *parameter);

static MemTxResult crime_clip_commit(CrimeEngine *s, hwaddr offset,
                                       const uint32_t *p)
{
    unsigned x0 = p[6] >> 16, y0 = p[6] & 0xffff;
    unsigned x1 = p[7] >> 16, y1 = p[7] & 0xffff;
    unsigned width, height;
    g_autofree CrimeTransferSpan *spans = NULL;
    uint8_t fill[512 + 3];

    if ((p[0] & ~0xffU) || p[1] != UINT32_MAX || p[9] != 1 ||
        x0 > x1 || y0 > y1 || x1 >= 512 || y1 >= 2048) {
        return crime_transfer_fail(s, offset, "unsupported CLIP clear");
    }
    width = x1 - x0 + 1;
    height = y1 - y0 + 1;
    spans = g_new(CrimeTransferSpan, height);
    for (unsigned row = 0; row < height; row++) {
        unsigned y = y0 + row, index = y / 128;
        uint64_t word = s->transfer.clip[index / 4];
        uint16_t entry = word >> (48 - 16 * (index % 4));
        uint64_t physical = ((uint64_t)(entry & 0x7fff) << 16) +
                            (y % 128) * 512 + x0;

        if (!(entry & 0x8000) ||
            !crime_transfer_resolve(s, physical, width, &spans[row])) {
            return crime_transfer_fail(s, offset, "invalid CLIP destination");
        }
        for (unsigned earlier = 0; earlier < row; earlier++) {
            if (crime_transfer_overlap(&spans[row], &spans[earlier])) {
                return crime_transfer_fail(s, offset,
                                           "CLIP destination aliases itself");
            }
        }
    }
    if (p[0] & 1) {
        crime_healthy_memory_notice(s);
    }
    /* MMIO holds the BQL across preflight and these ordinary RAM writes. */
    for (unsigned i = 0; i < sizeof(fill); i++) {
        fill[i] = p[3] >> (8 * (3 - (i & 3)));
    }
    for (unsigned row = 0; row < height; row++) {
        if (crime_ram_write(s, spans[row].physical,
                            fill + (spans[row].physical & 3), width) !=
            MEMTX_OK) {
            return crime_transfer_fail(s, offset,
                                       "validated CLIP RAM write failed");
        }
    }
    return MEMTX_OK;
}

static MemTxResult crime_transfer_commit(CrimeEngine *s, hwaddr offset,
                                          unsigned index, uint32_t value)
{
    static const uint8_t zero_page[4096];
    uint32_t parameter[CRIME_TRANSFER_PARAMETERS];
    CrimeTransferSpan source[32], destination[32];
    CrimeTransferSuppression suppressed = { 0 };
    unsigned source_count = 0, destination_count;
    uint64_t source_length, destination_length;
    uint32_t mode, src, dst;
    bool copy;
    g_autofree uint8_t *buffer = NULL;
    const uint8_t *fill = zero_page;
    unsigned position;

    memcpy(parameter, s->transfer.parameter, sizeof(parameter));
    if (index < CRIME_TRANSFER_PARAMETERS) {
        parameter[index] = value;
    }
    mode = parameter[0];
    copy = mode & (1U << 11);
    src = (mode >> 5) & 7;
    dst = (mode >> 2) & 7;
    if (s->legacy_software && (dst < 3 || dst == 6)) {
        MemTxResult result = dst == 6 ?
            crime_clip_commit(s, offset, parameter) :
            crime_tiled_commit(s, offset, parameter);

        if (result == MEMTX_OK && index < CRIME_TRANSFER_PARAMETERS) {
            s->transfer.parameter[index] = value;
        }
        return result;
    }
    if ((mode & ~0x8ffU) || (dst != 4 && dst != 5) ||
        (copy && src != 4 && src != 5) || parameter[1] != UINT32_MAX) {
        return crime_transfer_fail(s, offset,
                                   "unsupported transfer mode or mask");
    }
    if (!crime_transfer_spans(s, dst - 4, parameter[6], parameter[7],
                              destination, &destination_count,
                              &destination_length, copy ? NULL : &suppressed)) {
        return crime_transfer_fail(s, offset,
                                   "invalid destination translation or bounds");
    }
    if (copy &&
        (!crime_transfer_spans(s, src - 4, parameter[4], parameter[5],
                               source, &source_count, &source_length, NULL) ||
         source_length != destination_length)) {
        return crime_transfer_fail(s, offset,
                                   "invalid source translation or bounds");
    }
    for (unsigned i = 0; i < destination_count; i++) {
        for (unsigned j = 0; j < i; j++) {
            if (crime_transfer_overlap(&destination[i], &destination[j])) {
                return crime_transfer_fail(s, offset,
                                           "destination aliases itself");
            }
        }
        for (unsigned j = 0; j < source_count; j++) {
            if (crime_transfer_overlap(&destination[i], &source[j])) {
                return crime_transfer_fail(s, offset,
                                           "source and destination overlap");
            }
        }
    }
    if ((mode & 1) || (copy && (mode & 2))) {
        crime_healthy_memory_notice(s);
    }
    /* MMIO holds the BQL, so the validated RAM mappings remain stable. */
    if (copy) {
        buffer = g_malloc(destination_length);
        position = 0;
        for (unsigned i = 0; i < source_count; i++) {
            CrimeTransferSpan *span = &source[i];

            if (crime_ram_read(s, span->physical, buffer + position,
                               span->length) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                           "validated RAM read failed");
            }
            position += span->length;
        }
    } else {
        if (parameter[3] && destination_count) {
            size_t fill_size = MIN(destination_length, sizeof(zero_page)) + 3;

            buffer = g_malloc(fill_size);
            for (size_t i = 0; i < fill_size; i++) {
                buffer[i] = parameter[3] >> (8 * (3 - (i & 3)));
            }
            fill = buffer;
        }
        if (index < CRIME_TRANSFER_PARAMETERS) {
            s->transfer.parameter[index] = value;
        }
    }
    position = 0;
    for (unsigned i = 0; i < destination_count; i++) {
        CrimeTransferSpan *span = &destination[i];

        if (crime_ram_write(s, span->physical, copy ? buffer + position :
                            fill + (buffer ? span->physical & 3 : 0),
                            span->length) != MEMTX_OK) {
            return crime_transfer_fail(s, offset, "validated RAM write failed");
        }
        position += span->length;
    }
    if (copy) {
        if (index < CRIME_TRANSFER_PARAMETERS) {
            s->transfer.parameter[index] = value;
        }
    } else if (suppressed.validity_clear || suppressed.outside_mask) {
        crime_note(s, CRIME_NOTE_LINEAR_CLEAR_SUPPRESSED,
                   suppressed.validity_clear + suppressed.outside_mask,
                   suppressed.validity_clear, suppressed.outside_mask);
    }
    return MEMTX_OK;
}

static bool crime_renderer_touches(hwaddr offset, unsigned size,
                                    hwaddr start, unsigned length)
{
    return offset < start + length && start < offset + size;
}

/* The admitted state is sparse; padding is not another writable register. */
typedef struct CrimeRenderRegister {
    unsigned offset;
    unsigned size;
    bool readable;
    bool native_only;
} CrimeRenderRegister;

static const CrimeRenderRegister crime_render_registers[] = {
    { 0x000, 4, true }, { 0x008, 4, true },
    { 0x010, 4, true }, { 0x018, 4, true },
    { 0x020, 8, true }, { 0x028, 8, true }, { 0x030, 8, true },
    { 0x038, 8, true }, { 0x040, 8, true }, { 0x048, 8, true },
    { 0x050, 4, true }, { 0x058, 4, true },
    { 0x060, 4, false }, { 0x070, 4, false }, { 0x074, 4, false },
    { 0x078, 4, false }, { 0x0a0, 4, false },
    { 0x0a8, 4, false }, { 0x0ac, 4, false },
    { 0x0b0, 4, false }, { 0x0b4, 4, false },
    { 0x0c0, 4, true }, { 0x0c4, 4, true },
    { 0x0d0, 4, false }, { 0x0d8, 4, true },
    { 0x1b0, 4, true }, { 0x1b8, 4, true },
    /* Parameter retention does not admit additional START commands. */
    { 0x080, 4, false, true }, { 0x084, 4, false, true },
    { 0x088, 4, false, true }, { 0x08c, 4, false, true },
    { 0x090, 4, false, true }, { 0x094, 4, false, true },
    { 0x0e0, 4, false, true }, { 0x0e4, 4, false, true },
    { 0x0e8, 4, false, true }, { 0x0ec, 4, false, true },
    { 0x0f0, 4, false, true }, { 0x0f4, 4, false, true },
    { 0x0f8, 4, false, true }, { 0x0fc, 4, false, true },
    { 0x100, 4, false, true }, { 0x104, 4, false, true },
    { 0x108, 4, false, true }, { 0x10c, 4, false, true },
    { 0x110, 4, true, true }, { 0x118, 8, true, true },
    { 0x120, 8, false, true }, { 0x128, 8, false, true },
    { 0x130, 4, false, true }, { 0x134, 4, false, true },
    { 0x138, 8, false, true },
    { 0x140, 8, false, true }, { 0x148, 8, false, true },
    { 0x150, 8, false, true }, { 0x158, 4, false, true },
    { 0x15c, 4, false, true }, { 0x160, 4, true, true },
    { 0x168, 4, true, true }, { 0x170, 4, true, true },
    { 0x178, 4, false, true }, { 0x180, 4, false, true },
    { 0x188, 4, false, true }, { 0x190, 4, false, true },
    { 0x194, 4, false, true }, { 0x198, 4, true, true },
    { 0x1a0, 4, true, true }, { 0x1a8, 4, true, true },
    { 0x1c0, 4, true, true }, { 0x1c8, 8, false, true },
    { 0x1d0, 8, false, true }, { 0x1d8, 8, false, true },
    { 0x1e0, 4, true, true }, { 0x1e8, 4, true, true },
};

static const CrimeRenderRegister *crime_render_register(unsigned offset)
{
    for (unsigned i = 0; i < ARRAY_SIZE(crime_render_registers); i++) {
        if (crime_render_registers[i].offset == offset) {
            return &crime_render_registers[i];
        }
    }
    return NULL;
}

bool frozen_crime_engine_register(unsigned offset, unsigned *size)
{
    const CrimeRenderRegister *reg = crime_render_register(offset);

    if (reg) {
        *size = reg->size;
    }
    return reg;
}

static bool crime_render_texture_start(unsigned offset)
{
    switch (offset) {
    case 0x120: case 0x128: case 0x130:
    case 0x138: case 0x140: case 0x148: case 0x150:
    case 0x158: case 0x15c:
        return true;
    default:
        return false;
    }
}

static bool crime_render_state_access(hwaddr offset, unsigned size)
{
    if (crime_renderer_touches(offset, size, 0x1001000, 0x800)) {
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(crime_render_registers); i++) {
        const CrimeRenderRegister *reg = &crime_render_registers[i];

        if (crime_renderer_touches(offset, size, 0x1002000 + reg->offset,
                                    reg->size)) {
            return true;
        }
    }
    return false;
}

typedef struct CrimeRenderPixel {
    uint64_t source;
    uint64_t destination;
    uint64_t source_id;
    uint64_t destination_id;
    uint32_t mask;
    uint32_t color;
    unsigned x, y;
    uint64_t sz_address, sz_identity;
    uint32_t sz_value, sz_mask;
} CrimeRenderPixel;

typedef enum CrimeRenderTranslation {
    CRIME_RENDER_TRANSLATION_ERROR,
    CRIME_RENDER_INVALID_TILE,
    CRIME_RENDER_MAPPED,
} CrimeRenderTranslation;

/* Resolve through the populated-bank decoder before coherent DMA. */
static CrimeRenderTranslation crime_framebuffer_translate(CrimeEngine *s,
                                                           unsigned bank,
                                                           uint64_t byte_x,
                                                           unsigned y,
                                                           unsigned bytes,
                                                           uint64_t *physical,
                                                           uint64_t *identity)
{
    uint64_t index = (uint64_t)(y / 128) * 16 + byte_x / 512;
    uint64_t word, address;
    uint16_t entry;
    CrimeTransferSpan span;

    if (bank >= 3 || byte_x >= 8192 || y >= 2048 || index >= 256) {
        return CRIME_RENDER_TRANSLATION_ERROR;
    }
    word = s->render.tlb[bank * 64 + index / 4];
    entry = word >> (48 - 16 * (index % 4));
    if (!(entry & 0x8000)) {
        return CRIME_RENDER_INVALID_TILE;
    }
    address = ((uint64_t)(entry & 0x7fff) << 16) +
              (y % 128) * 512 + byte_x % 512;
    if (!crime_transfer_resolve(s, address, bytes, &span)) {
        return CRIME_RENDER_TRANSLATION_ERROR;
    }
    *physical = address;
    *identity = span.offset;
    return CRIME_RENDER_MAPPED;
}

static CrimeRenderTranslation crime_render_translate(CrimeEngine *s,
                                                      unsigned bank,
                                                      unsigned x, unsigned y,
                                                      unsigned bytes,
                                                      unsigned stride,
                                                      uint64_t *physical,
                                                      uint64_t *identity)
{
    if (x >= 2048) {
        return CRIME_RENDER_TRANSLATION_ERROR;
    }
    return crime_framebuffer_translate(s, bank,
                                        (uint64_t)x * stride + stride - bytes,
                                        y, bytes, physical, identity);
}

static CrimeRenderTranslation crime_render_linear(CrimeEngine *s,
                                                   unsigned bank,
                                                   uint32_t address,
                                                   uint64_t *physical,
                                                   uint64_t *identity)
{
    CrimeTransferSpan span;
    unsigned count;
    uint64_t length;

    if (!crime_transfer_spans(s, bank - 4, address, address, &span,
                              &count, &length, NULL)) {
        return CRIME_RENDER_TRANSLATION_ERROR;
    }
    *physical = span.physical;
    *identity = span.offset;
    return CRIME_RENDER_MAPPED;
}

static int crime_render_compare_destination(const void *a, const void *b,
                                             void *opaque)
{
    const CrimeRenderPixel *pixels = opaque;
    uint64_t x = pixels[*(const uint32_t *)a].destination_id;
    uint64_t y = pixels[*(const uint32_t *)b].destination_id;

    return (x > y) - (x < y);
}

static uint32_t crime_render_byte_mask(const CrimeRenderPixel *p,
                                        unsigned byte, unsigned bytes)
{
    return (p->mask >> (8 * (bytes - 1 - byte))) & 0xff;
}

/* Sorting identities must not change the programmed retirement order. */
static bool crime_render_validate(CrimeRenderPixel *pixels, unsigned count,
                                   unsigned bytes, bool check_overlap,
                                   bool *overlap)
{
    g_autofree uint32_t *order = NULL;

    unsigned enabled = 0;

    *overlap = false;
    if (!count) {
        return true;
    }
    order = g_try_new(uint32_t, count);
    if (!order) {
        return false;
    }
    for (unsigned i = 0; i < count; i++) {
        if (pixels[i].mask) {
            order[enabled++] = i;
        }
    }
    g_qsort_with_data(order, enabled, sizeof(*order),
                      crime_render_compare_destination, pixels);
    for (unsigned i = 0; i < enabled; i++) {
        CrimeRenderPixel *p = &pixels[order[i]];

        for (unsigned j = i; j > 0; j--) {
            CrimeRenderPixel *q = &pixels[order[j - 1]];

            if (q->destination_id + bytes <= p->destination_id) {
                break;
            }
            for (unsigned b = 0; b < bytes; b++) {
                uint64_t address = p->destination_id + b;

                if (crime_render_byte_mask(p, b, bytes) &&
                    address >= q->destination_id &&
                    address < q->destination_id + bytes &&
                    crime_render_byte_mask(q, address - q->destination_id,
                                            bytes)) {
                    return false;
                }
            }
        }
        if (check_overlap) {
            unsigned lo = 0, hi = enabled;

            while (lo < hi) {
                unsigned mid = lo + (hi - lo) / 2;
                uint64_t destination = pixels[order[mid]].destination_id;

                if (destination < p->source_id) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            if (lo < enabled && pixels[order[lo]].destination_id ==
                              p->source_id) {
                *overlap = true;
            }
        }
    }
    return true;
}

static uint32_t crime_render_load_pixel(const uint8_t *data, unsigned bytes)
{
    switch (bytes) {
    case 1:
        return data[0];
    case 2:
        return lduw_be_p(data);
    default:
        return ldl_be_p(data);
    }
}

static void crime_render_store_pixel(uint8_t *data, unsigned bytes,
                                      uint32_t value)
{
    switch (bytes) {
    case 1:
        data[0] = value;
        break;
    case 2:
        stw_be_p(data, value);
        break;
    default:
        stl_be_p(data, value);
        break;
    }
}

static uint32_t crime_render_rop(unsigned operation, uint32_t source,
                                  uint32_t destination)
{
    switch (operation) {
    case 0: return 0;
    case 1: return source & destination;
    case 2: return source & ~destination;
    case 3: return source;
    case 4: return ~source & destination;
    case 5: return destination;
    case 6: return source ^ destination;
    case 7: return source | destination;
    case 8: return ~(source | destination);
    case 9: return ~(source ^ destination);
    case 10: return ~destination;
    case 11: return source | ~destination;
    case 12: return ~source;
    case 13: return ~source | destination;
    case 14: return ~(source & destination);
    default: return UINT32_MAX;
    }
}

static MemTxResult crime_render_execute(CrimeEngine *s, hwaddr offset,
                                         CrimeRenderPixel *pixels,
                                         unsigned count, unsigned bytes,
                                         bool copy, unsigned rop,
                                         bool read_destination)
{
    for (unsigned i = 0; i < count; i++) {
        CrimeRenderPixel *p = &pixels[i];
        uint8_t source_data[4], destination_data[4];
        uint32_t source = p->color, destination = 0, result;

        if (copy) {
            if (crime_ram_read(s, p->source, source_data, bytes) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                           "validated source failed");
            }
            source = crime_render_load_pixel(source_data, bytes);
        }
        if (read_destination) {
            if (crime_ram_read(s, p->destination, destination_data,
                               bytes) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                           "validated destination failed");
            }
            destination = crime_render_load_pixel(destination_data, bytes);
        }
        result = crime_render_rop(rop, source, destination);
        result = (destination & ~p->mask) | (result & p->mask);
        crime_render_store_pixel(destination_data, bytes, result);
        if (crime_ram_write(s, p->destination, destination_data,
                            bytes) != MEMTX_OK) {
            return crime_transfer_fail(s, offset, "validated RAM write failed");
        }
    }
    return MEMTX_OK;
}

static bool crime_render_mode(uint32_t mode, unsigned *bank, unsigned *bytes,
                                unsigned *stride)
{
    unsigned storage_depth = (mode >> 8) & 3;
    unsigned pixel_type = (mode >> 4) & 15;
    unsigned pixel_depth = (mode >> 2) & 3;

    *bank = (mode >> 10) & 7;
    if ((*bank >= 3 && *bank != 4 && *bank != 5) || (mode & 3)) {
        return false;
    }
    *bytes = 1U << pixel_depth;
    *stride = 1U << storage_depth;
    if (*bank >= 4) {
        return pixel_type == 0 && pixel_depth == 0 && storage_depth == 0;
    }
    return (pixel_type == 0 && pixel_depth == 0 &&
            (storage_depth == 0 || storage_depth == 2)) ||
           (pixel_type == 2 && storage_depth == pixel_depth &&
            (pixel_depth == 1 || pixel_depth == 2));
}

typedef struct CrimeRenderClip {
    unsigned xmin, ymin, xmax, ymax;
} CrimeRenderClip;

static CrimeRenderClip crime_render_clip(uint64_t value)
{
    return (CrimeRenderClip) {
        .xmin = value >> 48, .ymin = (value >> 32) & 0xffff,
        .xmax = (value >> 16) & 0xffff, .ymax = value & 0xffff,
    };
}

static bool crime_render_inside(const CrimeRenderClip *clip, int x, int y)
{
    return x >= clip->xmin && x < clip->xmax &&
           y >= clip->ymin && y < clip->ymax;
}

typedef struct CrimeRenderGeometry {
    unsigned opcode, samples, steps, width, thickness, capacity;
    int x0, y0, x1, y1, dx, dy, lower;
    bool xmajor;
    int64_t vertex[3][2];
    int shade_anchor[2];
} CrimeRenderGeometry;


static int64_t crime_render_edge(const int64_t a[2], const int64_t b[2],
                                  int64_t x, int64_t y)
{
    return (b[0] - a[0]) * (y - a[1]) -
           (b[1] - a[1]) * (x - a[0]);
}


static bool crime_render_gl_field(uint64_t raw, int64_t *field)
{
    if (raw <= 0x0007ffff) {
        *field = raw;
    } else if (raw >= 0x00800000 && raw <= 0x0087ffff) {
        *field = raw - 0x00800000;
    } else if (raw >= 0x48000000 && raw <= 0x4807ffff) {
        *field = raw - 0x48000000;
    } else {
        return false;
    }
    return true;
}

#define CRIME_LINE_SCALE (INT64_C(1) << 20)

typedef struct CrimeGLLine {
    int64_t vertex[2][2];
    int64_t p[2], q[2], u, v, j14, k0, slope;
    float64 normal;
    unsigned width;
    bool xmajor, aa, empty;
} CrimeGLLine;

static int64_t crime_line_floor(int64_t value, int64_t divisor)
{
    return value / divisor - (value % divisor < 0);
}

static uint64_t crime_line_gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t r = a % b;

        a = b;
        b = r;
    }
    return a;
}

static Int128 crime_line_product(int64_t a, int64_t b)
{
    uint64_t low, high;

    muls64(&low, &high, a, b);
    return int128_make128(low, high);
}

static bool crime_line_constant(Int128 value, int64_t *result)
{
    if (!int128_gt(value, int128_makes64(-(INT64_C(1) << 54))) ||
        !int128_lt(value, int128_makes64(INT64_C(1) << 54))) {
        return false;
    }
    *result = (int64_t)int128_getlo(value);
    return true;
}

static bool crime_gl_line_state(const uint64_t *p, CrimeGLLine *line)
{
    uint32_t primitive = p[0x60 / 4];
    uint32_t aa = p[0x190 / 4], cov = p[0x194 / 4];
    int64_t dx, dy;
    float_status fs = { 0 };

    if ((primitive >> 24) != 1 || (primitive & 0x00f80000) ||
        !(p[0x18 / 4] & 0x400000)) {
        return false;
    }
    for (unsigned v = 0; v < 2; v++) {
        for (unsigned axis = 0; axis < 2; axis++) {
            int64_t field;
            int16_t origin = p[0x58 / 4] >> (axis ? 0 : 16);

            if (!crime_render_gl_field(p[(0x80 + 8 * v + 4 * axis) / 4],
                                       &field)) {
                return false;
            }
            line->vertex[v][axis] = field + 64 * (int64_t)origin;
        }
    }
    dx = line->vertex[1][0] - line->vertex[0][0];
    dy = line->vertex[1][1] - line->vertex[0][1];
    line->xmajor = llabs(dx) >= llabs(dy);
    line->aa = p[0x18 / 4] & 0x1000;
    line->empty = !dx && !dy;
    line->width = MAX(1, ((primitive & 0xffff) + 16) / 32);
    if (!line->aa) {
        return true;
    }
    line->slope = (int16_t)(aa >> 16);
    if (line->slope < -16384 || line->slope > 16384 ||
        (cov & ~0x7f7fU) || !(cov & 127) || (cov & 127) > 64 ||
        !((cov >> 8) & 127) || ((cov >> 8) & 127) > 64) {
        return false;
    }
    if (line->empty) {
        return true;
    }
    {
        unsigned major = line->xmajor ? 0 : 1, minor = 1 - major;
        int64_t a = line->vertex[0][major], b = line->vertex[1][major];
        int d = b > a ? 1 : -1;
        int16_t origin = p[0x58 / 4] >> (minor ? 0 : 16);
        int64_t k1, start, end, reference, base, k, remainder;
        int64_t delta[2], divisor, r;
        unsigned cs = (cov >> 8) & 127, ce = cov & 127;

        line->k0 = d * crime_line_floor(d * a + 32, 64);
        k1 = d * (-crime_line_floor(-(d * b + 32), 64) - 1);
        start = 64 * line->k0 + d * (32 - (int)cs);
        end = 64 * k1 + d * ((int)ce - 32);
        if (d * (end - start) <= 0) {
            return false;
        }
        reference = line->vertex[0][minor] * 16384 +
                    line->slope * (64 * line->k0 - a);
        base = 64 * ((aa & 65535) + 16384 * (int64_t)origin);
        k = crime_line_floor(reference - base, 4194304);
        remainder = reference - base - k * 4194304;
        k += remainder * 2 > 4194304;
        line->j14 = (aa & 65535) + 16384 * (int64_t)origin + 65536 * k;
        line->p[major] = 16384 * start;
        line->q[major] = 16384 * end;
        line->p[minor] = 64 * line->j14 +
                         line->slope * (start - 64 * line->k0);
        line->q[minor] = 64 * line->j14 +
                         line->slope * (end - 64 * line->k0);
        for (unsigned axis = 0; axis < 2; axis++) {
            if (llabs(line->p[axis]) >= (INT64_C(1) << 38) ||
                llabs(line->q[axis]) >= (INT64_C(1) << 38)) {
                return false;
            }
        }
        if (line->p[0] > line->q[0] ||
            (line->p[0] == line->q[0] && line->p[1] > line->q[1])) {
            for (unsigned axis = 0; axis < 2; axis++) {
                int64_t t = line->p[axis];

                line->p[axis] = line->q[axis];
                line->q[axis] = t;
            }
        }
        delta[0] = line->q[0] - line->p[0];
        delta[1] = line->q[1] - line->p[1];
        divisor = crime_line_gcd(llabs(delta[0]), llabs(delta[1]));
        line->u = delta[0] / divisor;
        line->v = delta[1] / divisor;
        if (llabs(line->u) > 16384 || llabs(line->v) > 16384 ||
            !crime_line_constant(int128_add(
                crime_line_product(line->u, line->u),
                crime_line_product(line->v, line->v)),
                                 &r) || r <= 0 || r > (INT64_C(1) << 29)) {
            return false;
        }
        set_float_rounding_mode(float_round_nearest_even, &fs);
        line->normal = float64_sqrt(int64_to_float64(r, &fs), &fs);
    }
    return true;
}

typedef struct CrimeLinePoint {
    float64 x, y;
} CrimeLinePoint;

typedef struct CrimeLinePlane {
    float64 x, y, constant;
    bool skip;
} CrimeLinePlane;

static float64 crime_line_evaluate(const CrimeLinePlane *plane,
                                     CrimeLinePoint p, float_status *fs)
{
    float64 a = float64_mul(plane->x, p.x, fs);
    float64 b = float64_mul(plane->y, p.y, fs);

    return float64_add(float64_add(a, b, fs), plane->constant, fs);
}

static void crime_line_cap(Int128 constant, int64_t u, int64_t v,
                             bool *skip, bool *empty)
{
    Int128 lo = INT128_MAX, hi = INT128_MIN;

    for (unsigned corner = 0; corner < 4; corner++) {
        int64_t x = corner & 1 ? CRIME_LINE_SCALE / 2 : -CRIME_LINE_SCALE / 2;
        int64_t y = corner & 2 ? CRIME_LINE_SCALE / 2 : -CRIME_LINE_SCALE / 2;
        Int128 value = int128_sub(
            int128_add(crime_line_product(u, x), crime_line_product(v, y)),
            constant);

        lo = int128_min(lo, value);
        hi = int128_max(hi, value);
    }
    *skip = int128_nonneg(lo);
    *empty = int128_le(hi, int128_zero());
}

static bool crime_gl_line_area(const CrimeGLLine *line, int x, int y,
                                 float64 *area)
{
    int64_t a[2], b[2], ka, kb, h;
    Int128 ia, ib, ih;
    CrimeLinePlane planes[4] = { 0 };
    CrimeLinePoint polygon[12], next[12];
    unsigned count = 4;
    float_status fs = { 0 };
    float64 u, v, fa, fb, fh, total = float64_zero;
    bool empty;

    *area = float64_zero;
    if (line->empty) {
        return true;
    }
    if (x <= -(1 << 18) || x >= (1 << 18) ||
        y <= -(1 << 18) || y >= (1 << 18)) {
        return false;
    }
    set_float_rounding_mode(float_round_nearest_even, &fs);
    for (unsigned axis = 0; axis < 2; axis++) {
        int64_t center = (int64_t)(axis ? y : x) * CRIME_LINE_SCALE;

        a[axis] = line->p[axis] - center;
        b[axis] = line->q[axis] - center;
        if (llabs(a[axis]) >= (INT64_C(1) << 39) ||
            llabs(b[axis]) >= (INT64_C(1) << 39)) {
            return false;
        }
    }
    ia = int128_add(crime_line_product(line->u, a[0]),
                    crime_line_product(line->v, a[1]));
    ib = int128_add(crime_line_product(line->u, b[0]),
                    crime_line_product(line->v, b[1]));
    ih = int128_sub(crime_line_product(line->u, a[1]),
                    crime_line_product(line->v, a[0]));
    if (!crime_line_constant(ia, &ka) || !crime_line_constant(ib, &kb) ||
        !crime_line_constant(ih, &h)) {
        return false;
    }
    crime_line_cap(ia, line->u, line->v, &planes[0].skip, &empty);
    if (empty) {
        return true;
    }
    crime_line_cap(int128_neg(ib), -line->u, -line->v, &planes[1].skip, &empty);
    if (empty) {
        return true;
    }
    u = int64_to_float64(line->u, &fs);
    v = int64_to_float64(line->v, &fs);
    fa = int64_to_float64_scalbn(ka, -20, &fs);
    fb = int64_to_float64_scalbn(kb, -20, &fs);
    fh = int64_to_float64_scalbn(h, -20, &fs);
    planes[0].x = u;
    planes[0].y = v;
    planes[0].constant = float64_chs(fa);
    planes[1].x = float64_chs(u);
    planes[1].y = float64_chs(v);
    planes[1].constant = fb;
    planes[2].x = v;
    planes[2].y = float64_chs(u);
    planes[2].constant = float64_add(line->normal, fh, &fs);
    planes[3].x = float64_chs(v);
    planes[3].y = u;
    planes[3].constant = float64_sub(line->normal, fh, &fs);
    polygon[0] = (CrimeLinePoint) { float64_chs(float64_half),
                                   float64_chs(float64_half) };
    polygon[1] = (CrimeLinePoint) { float64_half, float64_chs(float64_half) };
    polygon[2] = (CrimeLinePoint) { float64_half, float64_half };
    polygon[3] = (CrimeLinePoint) { float64_chs(float64_half), float64_half };
    for (unsigned plane = 0; plane < 4 && count; plane++) {
        unsigned n = 0;
        CrimeLinePoint previous = polygon[count - 1];
        float64 fp = crime_line_evaluate(&planes[plane], previous, &fs);
        bool previous_inside = float64_le(float64_zero, fp, &fs);

        if (planes[plane].skip) {
            continue;
        }
        for (unsigned i = 0; i < count; i++) {
            CrimeLinePoint current = polygon[i];
            float64 fc = crime_line_evaluate(&planes[plane], current, &fs);
            bool inside = float64_le(float64_zero, fc, &fs);

            if (previous_inside != inside) {
                float64 t = float64_div(fp, float64_sub(fp, fc, &fs), &fs);
                float64 dx = float64_sub(current.x, previous.x, &fs);
                float64 dy = float64_sub(current.y, previous.y, &fs);

                if (n >= ARRAY_SIZE(next)) {
                    return false;
                }
                next[n++] = (CrimeLinePoint) {
                    float64_add(previous.x, float64_mul(t, dx, &fs), &fs),
                    float64_add(previous.y, float64_mul(t, dy, &fs), &fs),
                };
            }
            if (inside) {
                if (n >= ARRAY_SIZE(next)) {
                    return false;
                }
                next[n++] = current;
            }
            previous = current;
            fp = fc;
            previous_inside = inside;
        }
        memcpy(polygon, next, n * sizeof(*polygon));
        count = n;
    }
    for (unsigned i = 1; i + 1 < count; i++) {
        float64 ax = float64_sub(polygon[i].x, polygon[0].x, &fs);
        float64 ay = float64_sub(polygon[i].y, polygon[0].y, &fs);
        float64 bx = float64_sub(polygon[i + 1].x, polygon[0].x, &fs);
        float64 by = float64_sub(polygon[i + 1].y, polygon[0].y, &fs);
        float64 cross = float64_sub(float64_mul(ax, by, &fs),
                                    float64_mul(ay, bx, &fs), &fs);

        total = float64_add(total, float64_abs(cross), &fs);
    }
    total = float64_div(total, int64_to_float64(2, &fs), &fs);
    if (float64_is_any_nan(total) || float64_is_infinity(total) ||
        (get_float_exception_flags(&fs) &
         (float_flag_invalid | float_flag_divbyzero | float_flag_overflow))) {
        return false;
    }
    *area = float64_lt(total, float64_zero, &fs) ? float64_zero :
            float64_lt(float64_one, total, &fs) ? float64_one : total;
    return true;
}

/* Coefficients of 1, epsilon and epsilon squared, with positive denominator. */
typedef struct CrimeLineInterval {
    int64_t n[3], d;
} CrimeLineInterval;

static int crime_line_interval_compare(const CrimeLineInterval *a,
                                         const CrimeLineInterval *b)
{
    for (unsigned i = 0; i < 3; i++) {
        int64_t difference = a->n[i] * b->d - b->n[i] * a->d;

        if (difference) {
            return difference > 0 ? 1 : -1;
        }
    }
    return 0;
}

static bool crime_gl_line_diamond(const CrimeGLLine *line, int x, int y)
{
    CrimeLineInterval lower = { .n = { 0, 0, 0 }, .d = 1 };
    CrimeLineInterval upper = { .n = { 1, 0, 0 }, .d = 1 };
    int64_t ax = line->vertex[0][0] - 64 * (int64_t)x;
    int64_t ay = 64 * (int64_t)y - line->vertex[0][1];
    int64_t bx = line->vertex[1][0] - 64 * (int64_t)x;
    int64_t by = 64 * (int64_t)y - line->vertex[1][1];
    bool final_inside = true;

    if (line->xmajor) {
        ay -= 32 * (line->width - 1);
        by -= 32 * (line->width - 1);
    } else {
        ax -= 32 * (line->width - 1);
        bx -= 32 * (line->width - 1);
    }
    for (unsigned plane = 0; plane < 4; plane++) {
        int64_t sx = plane & 1 ? 1 : -1;
        int64_t sy = plane & 2 ? 1 : -1;
        int64_t da = sx * ax + sy * ay;
        int64_t db = sx * bx + sy * by;
        CrimeLineInterval bound = { .n = { 32 - da, 64 * sx, 64 * sy },
                                    .d = db - da };
        bool end_positive = 32 - db > 0 ||
                            (32 - db == 0 && sx > 0);

        final_inside &= end_positive;
        if (!bound.d) {
            if (!(32 - da > 0 || (32 - da == 0 && sx > 0))) {
                return false;
            }
            continue;
        }
        if (bound.d < 0) {
            bound.d = -bound.d;
            for (unsigned i = 0; i < 3; i++) {
                bound.n[i] = -bound.n[i];
            }
            if (crime_line_interval_compare(&lower, &bound) < 0) {
                lower = bound;
            }
        } else if (crime_line_interval_compare(&upper, &bound) > 0) {
            upper = bound;
        }
    }
    return !final_inside && crime_line_interval_compare(&lower, &upper) < 0;
}

static bool crime_render_triangle(const uint64_t *p, CrimeRenderGeometry *g)
{
    uint32_t primitive = p[0x60 / 4];
    int64_t area, xmin, xmax, ymin, ymax;

    if (primitive & 0x00f80000) {
        return false;
    }
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned axis = 0; axis < 2; axis++) {
            uint64_t raw = p[(0x80 + 8 * i + 4 * axis) / 4];
            int16_t origin = p[0x58 / 4] >> (axis ? 0 : 16);
            int64_t field;

            if (!crime_render_gl_field(raw, &field)) {
                return false;
            }
            g->vertex[i][axis] = field + (int64_t)origin * 64;
        }
    }
    /* Loaded starts refer to the original traversal-selected integer sample. */
    for (unsigned axis = 0; axis < 2; axis++) {
        int64_t selected = g->vertex[primitive & 0x20000 ? 0 : 2][axis];

        g->shade_anchor[axis] = selected / 64 - (selected % 64 < 0);
    }
    /* The bounded six-bit transport requires 64-bit edge products. */
    area = crime_render_edge(g->vertex[0], g->vertex[1],
                              g->vertex[2][0], g->vertex[2][1]);
    if (area < 0) {
        for (unsigned axis = 0; axis < 2; axis++) {
            int64_t v = g->vertex[1][axis];

            g->vertex[1][axis] = g->vertex[2][axis];
            g->vertex[2][axis] = v;
        }
    }
    xmin = MAX(MIN(g->vertex[0][0],
                   MIN(g->vertex[1][0], g->vertex[2][0])), 0);
    ymin = MAX(MIN(g->vertex[0][1],
                   MIN(g->vertex[1][1], g->vertex[2][1])), 0);
    xmax = MIN(MAX(g->vertex[0][0],
                   MAX(g->vertex[1][0], g->vertex[2][0])), 2047 * 64);
    ymax = MIN(MAX(g->vertex[0][1],
                   MAX(g->vertex[1][1], g->vertex[2][1])), 2047 * 64);
    if (!area || xmin > xmax || ymin > ymax) {
        g->samples = g->capacity = 0;
        return true;
    }
    /* Clipping before division leaves nonnegative signed floor/ceil inputs. */
    xmin = DIV_ROUND_UP(xmin, 64);
    ymin = DIV_ROUND_UP(ymin, 64);
    xmax /= 64;
    ymax /= 64;
    if (xmin > xmax || ymin > ymax) {
        g->samples = g->capacity = 0;
        return true;
    }
    g->dx = primitive & 0x10000 ? -1 : 1;
    g->dy = primitive & 0x20000 ? 1 : -1;
    g->x0 = g->dx > 0 ? xmin : xmax;
    g->y0 = g->dy > 0 ? ymin : ymax;
    g->width = xmax - xmin + 1;
    g->samples = g->capacity = g->width * (ymax - ymin + 1);
    g->thickness = 1;
    return true;
}

static bool crime_render_triangle_inside(const CrimeRenderGeometry *g,
                                          int x, int y)
{
    for (unsigned i = 0; i < 3; i++) {
        const int64_t *a = g->vertex[i], *b = g->vertex[(i + 1) % 3];
        int64_t dx = b[0] - a[0], dy = b[1] - a[1];
        int64_t edge = crime_render_edge(a, b, (int64_t)x * 64,
                                          (int64_t)y * 64);

        if (edge < 0 || (!edge && !(dy < 0 || (!dy && dx > 0)))) {
            return false;
        }
    }
    return true;
}

static bool crime_render_gl_rectangle(const uint64_t *p, CrimeRenderGeometry *g)
{
    uint32_t primitive = p[0x60 / 4];
    uint32_t traversal = 0x30000U;
    int xy[2][2];
    int xmin, xmax, ymin, ymax;

    if (p[0x18 / 4] & 0x40000) {
        traversal |= 0x40000;
    }
    if ((primitive & ~traversal) != 0x03000000) {
        return false;
    }
    for (unsigned v = 0; v < 2; v++) {
        for (unsigned axis = 0; axis < 2; axis++) {
            int64_t field;
            int16_t origin = p[0x58 / 4] >> (axis ? 0 : 16);

            if (!crime_render_gl_field(p[(0x80 + 8 * v + 4 * axis) / 4],
                                       &field) || (field & 63)) {
                return false;
            }
            xy[v][axis] = field / 64 + origin;
        }
    }
    g->dx = primitive & 0x10000 ? -1 : 1;
    g->dy = primitive & 0x20000 ? 1 : -1;
    if (g->dx * (xy[1][0] - xy[0][0]) < 0 ||
        g->dy * (xy[1][1] - xy[0][1]) < 0) {
        return false;
    }
    xmin = MAX(MIN(xy[0][0], xy[1][0]), 0);
    ymin = MAX(MIN(xy[0][1], xy[1][1]), 0);
    xmax = MIN(MAX(xy[0][0], xy[1][0]), 2047);
    ymax = MIN(MAX(xy[0][1], xy[1][1]), 2047);
    if (p[0x18 / 4] & 0x40000) {
        if (xy[0][1] != xy[1][1]) {
            return false;
        }
        /* Stipple advances from the programmed start, before clipping. */
        g->x0 = xy[0][0];
        g->y0 = xy[0][1];
        g->width = abs(xy[1][0] - xy[0][0]) + 1;
        g->samples = g->width;
        g->capacity = ymin <= ymax && xmin <= xmax ? xmax - xmin + 1 : 0;
        return true;
    }
    if (xmin > xmax || ymin > ymax) {
        g->samples = g->capacity = 0;
        return true;
    }
    g->x0 = g->dx > 0 ? xmin : xmax;
    g->y0 = g->dy > 0 ? ymin : ymax;
    g->x1 = xy[1][0];
    g->y1 = xy[1][1];
    g->width = xmax - xmin + 1;
    g->samples = g->capacity = g->width * (ymax - ymin + 1);
    return true;
}

static bool crime_render_gl_point(const uint64_t *p, CrimeRenderGeometry *g)
{
    int sample[2];

    if (p[0x60 / 4] & ~0x70000U) {
        return false;
    }
    for (unsigned axis = 0; axis < 2; axis++) {
        int64_t field, coordinate;
        int16_t origin = p[0x58 / 4] >> (axis ? 0 : 16);

        if (!crime_render_gl_field(p[(0x80 + 4 * axis) / 4], &field)) {
            return false;
        }
        coordinate = field + 64 * (int64_t)origin;
        /* Follows the device: an O2 floors Y. */
        sample[axis] = crime_line_floor(coordinate + (axis ? 0 : 32), 64);
    }
    g->x0 = sample[0];
    g->y0 = sample[1];
    g->samples = g->capacity = sample[0] >= 0 && sample[0] < 2048 &&
                               sample[1] >= 0 && sample[1] < 2048;
    return true;
}

static MemTxResult crime_render_fail(CrimeEngine *s, hwaddr offset,
                                     const char *reason, const uint64_t *p,
                                     uint64_t value, unsigned access_size)
{
    s->refusal->reason = reason;
    s->refusal->offset = offset;
    s->refusal->value = value;
    s->refusal->size = access_size;
    memcpy(s->refusal->params, p, sizeof(s->refusal->params));
    return MEMTX_ERROR;
}

static bool crime_render_geometry(const uint64_t *p, CrimeRenderGeometry *g)
{
    uint32_t primitive = p[0x60 / 4];

    g->opcode = primitive >> 24;
    if (!g->opcode && (p[0x18 / 4] & 0x400000)) {
        return crime_render_gl_point(p, g);
    }
    if (g->opcode == 1 && (p[0x18 / 4] & 0x400000)) {
        return !(primitive & 0x00f80000);
    }
    if (g->opcode == 2) {
        return crime_render_triangle(p, g);
    }
    if (g->opcode == 3 && (p[0x18 / 4] & 0x400000)) {
        return crime_render_gl_rectangle(p, g);
    }
    g->x0 = p[0x70 / 4] >> 16;
    g->y0 = p[0x70 / 4] & 0xffff;
    g->x1 = p[0x74 / 4] >> 16;
    g->y1 = p[0x74 / 4] & 0xffff;
    if (g->opcode <= 1) {
        if (primitive & 0x00f80000) {
            return false;
        }
        g->samples = g->capacity = g->thickness = 1;
        if (!g->opcode) {
            return true;
        }
    } else if ((primitive & ~0x30000U) != 0x3000000 ||
               g->x0 >= 2048 || g->y0 >= 2048 ||
               g->x1 >= 2048 || g->y1 >= 2048) {
        return false;
    }
    if (g->opcode == 1) {
        unsigned ax = abs(g->x1 - g->x0), ay = abs(g->y1 - g->y0);

        g->steps = MAX(ax, ay);
        g->samples = g->steps + 1 - !!(primitive & 0x40000);
        g->thickness = MAX(1, DIV_ROUND_UP(primitive & 0xffff, 32));
        g->lower = -((int)(g->thickness - 1) / 2);
        g->xmajor = ax >= ay;
        g->capacity = MIN(g->samples, 2048U) * g->thickness;
        if (!g->steps) {
            g->capacity *= g->thickness;
        }
    } else {
        g->dx = primitive & 0x10000 ? -1 : 1;
        g->dy = primitive & 0x20000 ? 1 : -1;
        if ((g->x1 - g->x0) * g->dx < 0 ||
            (g->y1 - g->y0) * g->dy < 0) {
            return false;
        }
        g->width = abs(g->x1 - g->x0) + 1;
        g->samples = g->capacity = g->width * (abs(g->y1 - g->y0) + 1);
        g->thickness = 1;
    }
    return true;
}

static void crime_render_sample(const CrimeRenderGeometry *g, unsigned i,
                                 int *x, int *y)
{
    if (g->opcode >= 2) {
        *x = g->x0 + g->dx * (int)(i % g->width);
        *y = g->y0 + g->dy * (int)(i / g->width);
    } else if (g->opcode == 1 && g->steps) {
        /* Selected floor interpolation; skip-last keeps this denominator. */
        *x = ((int64_t)(g->steps - i) * g->x0 + (int64_t)i * g->x1) /
             g->steps;
        *y = ((int64_t)(g->steps - i) * g->y0 + (int64_t)i * g->y1) /
             g->steps;
    } else {
        *x = g->x0;
        *y = g->y0;
    }
}

static bool crime_render_alpha_pass(uint32_t color, uint32_t test)
{
    uint8_t alpha = color, reference = test;

    switch ((test >> 8) & 15) {
    case 0: return false;
    case 1: return alpha < reference;
    case 2: return alpha == reference;
    case 3: return alpha <= reference;
    case 4: return alpha > reference;
    case 5: return alpha != reference;
    case 6: return alpha >= reference;
    case 7: return true;
    default:
        g_assert_not_reached();
    }
}

typedef struct CrimeColorMode {
    unsigned bank, bytes, format;
    uint32_t mask;
} CrimeColorMode;

typedef struct CrimeColorPixel {
    uint64_t source[4], destination[4];
    uint32_t mask, result;
} CrimeColorPixel;

typedef struct CrimeColorByte {
    uint64_t identity;
    bool enabled;
} CrimeColorByte;

static bool crime_color_mode(uint32_t value, CrimeColorMode *mode)
{
    unsigned depth = (value >> 2) & 3;
    unsigned type = (value >> 4) & 15;

    mode->bank = (value >> 10) & 7;
    if ((value & 3) || (mode->bank >= 3 && mode->bank != 4 &&
                              mode->bank != 5) ||
        ((value >> 8) & 3) != depth) {
        return false;
    }
    if (type == 1 && depth == 0) {
        mode->format = 0;
    } else if (type == 2 && depth == 1) {
        mode->format = 1;
    } else if (type == 2 && depth == 2) {
        mode->format = 2;
    } else if (type == 1 && depth == 2) {
        mode->format = mode->bank >= 4 ? 4 : 3;
    } else {
        return false;
    }
    mode->bytes = 1U << depth;
    mode->mask = mode->format == 3 ? 0xffffff00U :
                 mode->format == 4 ? 0x00ffffffU :
                 UINT32_MAX >> (32 - 8 * mode->bytes);
    return true;
}

static uint32_t crime_color_convert(uint32_t value, unsigned source,
                                     unsigned destination)
{
    unsigned r, g, b, a = 255;

    if (source == 0) {
        r = value >> 5;
        g = (value >> 2) & 7;
        b = value & 3;
        r = (r << 5) | (r << 2) | (r >> 1);
        g = (g << 5) | (g << 2) | (g >> 1);
        b *= 0x55;
    } else if (source == 1) {
        r = (value >> 10) & 31;
        g = (value >> 5) & 31;
        b = value & 31;
        r = (r << 3) | (r >> 2);
        g = (g << 3) | (g >> 2);
        b = (b << 3) | (b >> 2);
        a = value & 0x8000 ? 255 : 0;
    } else {
        if (source == 4) {
            value <<= 8; /* linear RGB has its unused byte first */
        }
        r = value >> 24;
        g = (value >> 16) & 255;
        b = (value >> 8) & 255;
        if (source == 2) {
            a = value & 255;
        }
    }
    switch (destination) {
    case 0:
        return ((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6);
    case 1:
        return ((a >> 7) << 15) | ((r >> 3) << 10) |
               ((g >> 3) << 5) | (b >> 3);
    case 4:
        return (r << 16) | (g << 8) | b;
    default:
        return (r << 24) | (g << 16) | (b << 8) |
               (destination == 2 ? a : 0);
    }
}

static int crime_color_compare(const void *a, const void *b)
{
    const CrimeColorByte *x = a, *y = b;

    return (x->identity > y->identity) - (x->identity < y->identity);
}

static bool crime_color_envelope(uint64_t first, uint64_t pitch,
                                  unsigned width, unsigned height,
                                  unsigned bytes)
{
    uint64_t last = first + (height - 1) * pitch + (uint64_t)width * bytes - 1;

    return last <= UINT32_MAX && (last >> 12) - (first >> 12) < 32;
}

static MemTxResult crime_render_color(CrimeEngine *s, hwaddr offset,
                                       const uint64_t *p,
                                       const CrimeRenderGeometry *geometry)
{
    CrimeColorMode src, dst;
    CrimeRenderClip scissor = crime_render_clip(p[0x48 / 4]), screen[5];
    uint32_t draw = p[0x18 / 4], clip = p[0x10 / 4];
    unsigned width = geometry->width, height = geometry->samples / width;
    unsigned screen_count = 0, count = 0, operation;
    unsigned sx = p[0xa0 / 4] >> 16, sy = p[0xa0 / 4] & 0xffff;
    uint64_t source_pitch = 0, destination_pitch;
    g_autofree CrimeColorPixel *pixels = NULL;
    g_autoptr(GArray) sources =
        g_array_new(false, false, sizeof(CrimeColorByte));
    g_autoptr(GArray) destinations =
        g_array_new(false, false, sizeof(CrimeColorByte));

    if (!crime_color_mode(p[0], &src) || !crime_color_mode(p[8 / 4], &dst) ||
        (src.bank < 4 && dst.bank < 4) || (draw & ~0x3002f8U) ||
        geometry->opcode != 3 || (clip & ~0x3ffU) ||
        ((clip & 31) & ~((clip >> 5) & 31))) {
        return crime_transfer_fail(s, offset, "unsupported color transfer");
    }
    operation = draw & 0x200 ? p[0x1b0 / 4] : 3;
    if (operation > 15) {
        return crime_transfer_fail(s, offset,
                                       "unsupported color raster operation");
    }
    for (unsigned n = 0; n < 5; n++) {
        if (clip & (1U << (5 + n))) {
            screen[screen_count] = crime_render_clip(p[(0x20 + 8 * n) / 4]);
            if (screen[screen_count].xmin > screen[screen_count].xmax ||
                screen[screen_count].ymin > screen[screen_count].ymax) {
                return crime_transfer_fail(s, offset,
                                           "invalid color screen mask");
            }
            screen_count++;
        }
    }
    if (screen_count > 1 || ((draw & 0x100000) &&
        (scissor.xmin > scissor.xmax || scissor.ymin > scissor.ymax))) {
        return crime_transfer_fail(s, offset, "unsupported color clipping");
    }
    if (src.bank >= 4) {
        if (p[0xa8 / 4] != src.bytes || p[0xac / 4] < src.bytes ||
            p[0xac / 4] >= 0x10000000) {
            return crime_transfer_fail(s, offset,
                                       "unsupported color source step");
        }
        source_pitch = (uint64_t)(width - 1) * src.bytes + p[0xac / 4];
        if (!crime_color_envelope(p[0xa0 / 4], source_pitch, width, height,
                                  src.bytes)) {
            return crime_transfer_fail(s, offset,
                                       "invalid color source envelope");
        }
    } else if (sx >= 2048 || sy >= 2048 || sx + width > 2048 ||
               sy + height > 2048 || p[0xa8 / 4] != 1 || p[0xac / 4] != 1) {
        return crime_transfer_fail(s, offset, "invalid color tiled source");
    }
    destination_pitch = (uint64_t)width * dst.bytes;
    if (dst.bank >= 4 && (p[0xb4 / 4] != dst.bytes ||
        !crime_color_envelope(p[0xb0 / 4], destination_pitch, width, height,
                              dst.bytes))) {
        return crime_transfer_fail(s, offset,
                                       "invalid color destination envelope");
    }
    pixels = g_new(CrimeColorPixel, geometry->samples);
    for (unsigned i = 0; i < geometry->samples; i++) {
        CrimeColorPixel *pixel = &pixels[count];
        uint64_t source = p[0xa0 / 4] + (i / width) * source_pitch +
                          (uint64_t)(i % width) * src.bytes;
        uint64_t destination = p[0xb0 / 4] + (uint64_t)i * dst.bytes;
        uint32_t mask = dst.mask & (draw & 0x80 ? p[0x1b8 / 4] : UINT32_MAX);
        int x, y;
        bool screen_pass = !screen_count;

        crime_render_sample(geometry, i, &x, &y);
        for (unsigned n = 0; n < screen_count; n++) {
            screen_pass |= crime_render_inside(&screen[n], x, y) ==
                           !!(clip & 31);
        }
        if (!screen_pass || ((draw & 0x100000) &&
            !crime_render_inside(&scissor, x, y))) {
            continue;
        }
        for (unsigned b = 0; b < dst.bytes; b++) {
            unsigned lane = (dst.bank >= 4 ? destination + b :
                             (uint64_t)x * dst.bytes + b) & 3;
            if (!(draw & (1U << (6 - lane)))) {
                mask &= ~(0xffU << (8 * (dst.bytes - 1 - b)));
            }
        }
        if (!mask) {
            continue;
        }
        pixel->mask = mask;
        for (unsigned endpoint = 0; endpoint < 2; endpoint++) {
            const CrimeColorMode *mode = endpoint ? &dst : &src;
            for (unsigned b = 0; b < mode->bytes; b++) {
                CrimeColorByte byte = { 0 };
                uint64_t *physical = endpoint ? &pixel->destination[b] :
                                                &pixel->source[b];
                CrimeRenderTranslation translation;
                if (mode->bank >= 4) {
                    translation = crime_render_linear(s, mode->bank,
                        (endpoint ? destination : source) + b,
                        physical, &byte.identity);
                } else {
                    unsigned tx = endpoint ? x : sx + x -
                        MIN(geometry->x0, geometry->x1);
                    unsigned ty = endpoint ? y : sy + y -
                        MIN(geometry->y0, geometry->y1);
                    translation = crime_framebuffer_translate(s, mode->bank,
                        (uint64_t)tx * mode->bytes + b, ty, 1,
                        physical, &byte.identity);
                }
                if (translation != CRIME_RENDER_MAPPED) {
                    return crime_transfer_fail(s, offset,
                                               "invalid color mapping");
                }
                byte.enabled = endpoint &&
                    ((mask >> (8 * (mode->bytes - 1 - b))) & 255);
                g_array_append_val(endpoint ? destinations : sources, byte);
            }
        }
        count++;
    }
    g_array_sort(destinations, crime_color_compare);
    for (unsigned i = 1; i < destinations->len; i++) {
        CrimeColorByte *a = &g_array_index(destinations, CrimeColorByte, i - 1);
        CrimeColorByte *b = &g_array_index(destinations, CrimeColorByte, i);
        if (a->identity == b->identity && a->enabled && b->enabled) {
            return crime_transfer_fail(s, offset, "color destination aliases");
        }
    }
    for (unsigned i = 0; i < sources->len; i++) {
        if (bsearch(&g_array_index(sources, CrimeColorByte, i),
                    destinations->data, destinations->len,
                    sizeof(CrimeColorByte), crime_color_compare)) {
            return crime_transfer_fail(s, offset,
                                       "color source overlaps destination");
        }
    }
    /* The BQL keeps ordinary RAM mappings stable through staging and commit. */
    for (unsigned i = 0; i < count; i++) {
        CrimeColorPixel *pixel = &pixels[i];
        uint8_t source_data[4], destination_data[4];
        uint32_t source, destination;
        for (unsigned b = 0; b < src.bytes; b++) {
            if (crime_ram_read(s, pixel->source[b], &source_data[b],
                               1) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                       "validated color source failed");
            }
        }
        for (unsigned b = 0; b < dst.bytes; b++) {
            if (crime_ram_read(s, pixel->destination[b], &destination_data[b],
                               1) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                           "validated color destination failed");
            }
        }
        source = crime_color_convert(crime_render_load_pixel(source_data,
                                     src.bytes), src.format, dst.format);
        destination = crime_render_load_pixel(destination_data, dst.bytes);
        pixel->result = (destination & ~pixel->mask) |
                       (crime_render_rop(operation, source, destination) &
                        pixel->mask);
    }
    for (unsigned i = 0; i < count; i++) {
        CrimeColorPixel *pixel = &pixels[i];
        uint8_t data[4];
        crime_render_store_pixel(data, dst.bytes, pixel->result);
        for (unsigned b = 0; b < dst.bytes; b++) {
            if ((pixel->mask >> (8 * (dst.bytes - 1 - b))) & 255) {
                if (crime_ram_write(s, pixel->destination[b], &data[b],
                                    1) != MEMTX_OK) {
                    return crime_transfer_fail(s, offset,
                                               "validated color write failed");
                }
            }
        }
    }
    return MEMTX_OK;
}

typedef struct CrimeTriangleOutput {
    unsigned bank, bytes, format, shift;
    uint32_t mask;
} CrimeTriangleOutput;

static bool crime_triangle_output(uint32_t raw, CrimeTriangleOutput *o)
{
    unsigned type = (raw >> 4) & 15;
    unsigned depth = (raw >> 2) & 3;
    unsigned storage = (raw >> 8) & 3;
    bool split = raw & 2;

    o->bank = (raw >> 10) & 7;
    o->shift = 0;
    if (o->bank >= 3) {
        return false;
    }
    if (depth == 2 && storage == 2 && !split &&
        (type == 1 || type == 2)) {
        o->format = type == 2 ? 2 : 3;
        o->mask = type == 2 ? UINT32_MAX : 0xffffff00U;
    } else if (type == 2 && depth == 1 &&
               ((storage == 1 && !split) || storage == 2)) {
        o->format = 1;
        o->shift = storage == 2 && split && (raw & 1) ? 16 : 0;
        o->mask = 0xffffU << o->shift;
    } else {
        return false;
    }
    o->bytes = 1U << storage;
    return true;
}

/* Selected model precision, preserving exact five-bit destination values. */
#define CRIME_COLOR_ONE INT64_C(7905)
#define CRIME_COLOR_DEN (CRIME_COLOR_ONE * CRIME_COLOR_ONE)

static int64_t crime_blend_factor(unsigned selector, unsigned channel,
                                   const int64_t *source,
                                   const int64_t *destination,
                                   const int64_t *constant, bool source_factor)
{
    switch (selector) {
    case 0:
        return 0;
    case 1:
        return CRIME_COLOR_ONE;
    case 2:
        return source_factor ? destination[channel] : source[channel];
    case 3:
        return CRIME_COLOR_ONE -
               (source_factor ? destination[channel] : source[channel]);
    case 4:
        return source[3];
    case 5:
        return CRIME_COLOR_ONE - source[3];
    case 6:
        return destination[3];
    case 7:
        return CRIME_COLOR_ONE - destination[3];
    case 8:
        return constant[channel];
    case 9:
        return CRIME_COLOR_ONE - constant[channel];
    case 10:
        return constant[3];
    case 11:
        return CRIME_COLOR_ONE - constant[3];
    case 12:
        return channel == 3 ? CRIME_COLOR_ONE :
               MIN(source[3], CRIME_COLOR_ONE - destination[3]);
    default:
        g_assert_not_reached();
    }
}

static uint32_t crime_color_pack(const CrimeTriangleOutput *o,
                                  const uint64_t *p, const int64_t src[4],
                                  uint32_t old, unsigned x, unsigned y)
{
    /* Follows the device's measured matrix, so the rest stays compared. */
    static const unsigned matrix[4][4] = {
        { 1, 9, 5, 13 }, { 11, 3, 15, 7 },
        { 4, 12, 0, 8 }, { 14, 6, 10, 2 },
    };
    int64_t dst[4], constant[4];
    uint32_t draw = p[0x18 / 4], func = p[0x1a8 / 4];
    uint32_t selected = old >> o->shift, packed = 0;
    unsigned operation = (func >> 8) & 15;

    for (unsigned k = 0; k < 4; k++) {
        unsigned shift = 24 - 8 * k;

        constant[k] = ((p[0x1a0 / 4] >> shift) & 255) * 31;
        if (o->format == 1) {
            dst[k] = k == 3 ? ((selected >> 15) & 1) * CRIME_COLOR_ONE :
                     ((selected >> (10 - 5 * k)) & 31) * 255;
        } else {
            dst[k] = o->format == 3 && k == 3 ? CRIME_COLOR_ONE :
                     ((selected >> shift) & 255) * 31;
        }
    }
    for (unsigned k = 0; k < 4; k++) {
        int64_t n = src[k] * CRIME_COLOR_ONE, q;

        if (draw & 0x400) {
            int64_t a = src[k] * crime_blend_factor((func >> 4) & 15,
                k, src, dst, constant, true);
            int64_t b = dst[k] * crime_blend_factor(func & 15,
                k, src, dst, constant, false);

            switch (operation) {
            case 0:
                n = a + b;
                break;
            case 1:
                n = MIN(src[k], dst[k]) * CRIME_COLOR_ONE;
                break;
            case 2:
                n = MAX(src[k], dst[k]) * CRIME_COLOR_ONE;
                break;
            case 3:
                n = a - b;
                break;
            case 4:
                n = b - a;
                break;
            default:
                g_assert_not_reached();
            }
            n = CLAMP(n, 0, CRIME_COLOR_DEN);
        }
        if (o->format == 1 && k < 3) {
            int64_t scaled = 31 * n;

            q = scaled / CRIME_COLOR_DEN;
            if (draw & 0x100) {
                q += (scaled % CRIME_COLOR_DEN * 4080 +
                      (248 + 255 * matrix[y & 3][x & 3]) * CRIME_COLOR_DEN) /
                     (CRIME_COLOR_DEN * 4080);
            }
            packed |= MIN(q, 31) << (10 - 5 * k);
        } else if (o->format == 1) {
            packed |= MIN(1, 2 * n / CRIME_COLOR_DEN) << 15;
        } else {
            q = (255 * n + CRIME_COLOR_DEN / 2) / CRIME_COLOR_DEN;
            packed |= q << (24 - 8 * k);
        }
    }
    return packed << o->shift;
}

static uint32_t crime_triangle_pack(const CrimeTriangleOutput *o,
                                     const uint64_t *p, uint32_t source,
                                     uint32_t old, unsigned x, unsigned y)
{
    int64_t normalized[4];

    for (unsigned k = 0; k < 4; k++) {
        normalized[k] = ((source >> (24 - 8 * k)) & 255) * 31;
    }
    return crime_color_pack(o, p, normalized, old, x, y);
}

typedef struct CrimeGLTransferPixel {
    uint64_t source[4], destination[4];
    uint32_t mask;
    uint16_t x, y;
} CrimeGLTransferPixel;

static bool crime_gl_transfer_mode(uint32_t raw, CrimeTriangleOutput *o,
                                    bool source)
{
    unsigned bank = (raw >> 10) & 7;

    if (bank == 4 || bank == 5) {
        if (((raw >> 4) & 15) != 2 || ((raw >> 8) & 3) != 2 ||
            ((raw >> 2) & 3) != 2 || (raw & 2)) {
            return false;
        }
        *o = (CrimeTriangleOutput) {
            .bank = bank, .bytes = 4, .format = 2, .mask = UINT32_MAX,
        };
        return true;
    }
    return crime_triangle_output(raw, o) && (!source || o->format != 3);
}

static bool crime_gl_transfer_geometry(const uint64_t *p,
                                        CrimeRenderGeometry *g)
{
    uint32_t primitive = p[0x60 / 4];
    int *points[2][2] = { {&g->x0, &g->y0}, {&g->x1, &g->y1} };
    uint64_t samples;

    for (unsigned v = 0; v < 2; v++) {
        for (unsigned a = 0; a < 2; a++) {
            int64_t field;
            int16_t origin = p[0x58 / 4] >> (a ? 0 : 16);

            if (!crime_render_gl_field(p[(0x80 + 8 * v + 4 * a) / 4],
                                       &field) || (field & 63)) {
                return false;
            }
            *points[v][a] = field / 64 + origin;
        }
    }
    g->dx = primitive & 0x10000 ? -1 : 1;
    g->dy = primitive & 0x20000 ? 1 : -1;
    if ((g->x1 - g->x0) * g->dx < 0 ||
        (g->y1 - g->y0) * g->dy < 0) {
        return false;
    }
    g->width = abs(g->x1 - g->x0) + 1;
    samples = (uint64_t)g->width * (abs(g->y1 - g->y0) + 1);
    if (samples > 4194304) {
        return false;
    }
    g->samples = samples;
    return true;
}

static void crime_gl_transfer_sift(uint64_t *ids, unsigned root, unsigned count)
{
    uint64_t value = ids[root];

    while (root < count / 2) {
        unsigned child = 2 * root + 1;

        if (child + 1 < count && ids[child] < ids[child + 1]) {
            child++;
        }
        if (value >= ids[child]) {
            break;
        }
        ids[root] = ids[child];
        root = child;
    }
    ids[root] = value;
}

/* In-place heapsort keeps alias metadata inside the command's memory bound. */
static void crime_gl_transfer_sort(uint64_t *ids, unsigned count)
{
    for (unsigned root = count / 2; root > 0; root--) {
        crime_gl_transfer_sift(ids, root - 1, count);
    }
    for (unsigned end = count; end > 1; end--) {
        uint64_t value = ids[0];

        ids[0] = ids[end - 1];
        ids[end - 1] = value;
        crime_gl_transfer_sift(ids, 0, end - 1);
    }
}

static void crime_gl_transfer_read(CrimeEngine *s, const uint64_t *physical,
                                   unsigned bytes, uint8_t *data)
{
    for (unsigned b = 0; b < bytes; b++) {
        MemTxResult result = crime_ram_read(s, physical[b], &data[b], 1);

        /* Preflight and the BQL guarantee ordinary RAM at each byte. */
        g_assert(result == MEMTX_OK);
    }
}

static MemTxResult crime_render_gl_transfer(CrimeEngine *s, hwaddr offset,
                                             const uint64_t *p,
                                             unsigned index, unsigned words)
{
    CrimeTriangleOutput src, dst;
    CrimeRenderGeometry g = { 0 };
    CrimeRenderClip scissor = crime_render_clip(p[0x48 / 4]), screen = { 0 };
    uint32_t draw = p[0x18 / 4], clip = p[0x10 / 4];
    uint32_t primitive = p[0x60 / 4], ignored = primitive & 0x00f80000U;
    unsigned height, kx = 1, ky = 1, count = 0, identities = 0, operation;
    int sx = 0, sy = 0, hx = 1, hy = 1;
    int ox = (int16_t)(p[0x58 / 4] >> 16), oy = (int16_t)p[0x58 / 4];
    uint64_t source_pitch = 0, destination_pitch = 0, metadata;
    bool upload, download, has_screen = false, inside = clip & 31;
    g_autofree CrimeGLTransferPixel *pixels = NULL;
    g_autofree uint64_t *destination_ids = NULL;

    if (!crime_gl_transfer_mode(p[0], &src, true) ||
        !crime_gl_transfer_mode(p[8 / 4], &dst, false) ||
        (src.bank >= 4 && dst.bank >= 4) || (draw & ~0x7107f8U) ||
        !crime_gl_transfer_geometry(p, &g) || (clip & ~0x3ffU) ||
        ((clip & 31) & ~((clip >> 5) & 31)) ||
        ctpop32((clip >> 5) & 31) > 1) {
        return crime_transfer_fail(s, offset, "unsupported GL pixel transfer");
    }
    upload = src.bank >= 4;
    download = dst.bank >= 4;
    height = g.samples / g.width;
    if (words && ((index == 0x190 / 4 || index == 0x194 / 4) ||
        ((index == 0xb0 / 4 || index == 0xb4 / 4) && !download))) {
        return crime_transfer_fail(s, offset, "unsupported GL transfer START");
    }
    operation = draw & 0x200 ? p[0x1b0 / 4] : 3;
    if (operation > 15 || ((draw & 0x400) &&
        ((p[0x1a8 / 4] & ~0xfffULL) ||
         ((p[0x1a8 / 4] >> 8) & 15) > 4 ||
         ((p[0x1a8 / 4] >> 4) & 15) > 12 ||
         (p[0x1a8 / 4] & 15) > 11))) {
        return crime_transfer_fail(s, offset,
                                   "unsupported GL transfer color state");
    }
    for (unsigned n = 0; n < 5; n++) {
        if (clip & (1U << (5 + n))) {
            screen = crime_render_clip(p[(0x20 + 8 * n) / 4]);
            has_screen = true;
        }
    }
    if ((has_screen && (screen.xmin > screen.xmax ||
                        screen.ymin > screen.ymax)) ||
        ((draw & 0x100000) && (scissor.xmin > scissor.xmax ||
                              scissor.ymin > scissor.ymax))) {
        return crime_transfer_fail(s, offset, "invalid GL transfer clipping");
    }
    if (upload) {
        uint32_t xstep = p[0xa8 / 4], ystep = p[0xac / 4];
        unsigned columns, rows, advance = ystep & 0x1ffff;

        if ((xstep & 0x0ffe0000U) || (ystep & 0x0ffe0000U) ||
            (xstep & 0x1ffff) != 4 || advance < 4) {
            return crime_transfer_fail(s, offset,
                                       "unsupported GL upload steps");
        }
        kx = (xstep >> 28) + 1;
        ky = (ystep >> 28) + 1;
        columns = DIV_ROUND_UP(g.width, kx);
        rows = DIV_ROUND_UP(height, ky);
        source_pitch = (uint64_t)(columns - 1) * 4 + advance;
        if (!crime_color_envelope(p[0xa0 / 4], source_pitch,
                                  columns, rows, 4)) {
            return crime_transfer_fail(s, offset, "invalid GL upload envelope");
        }
    } else {
        int last_x, last_y;
        uint32_t xstep = p[0xa8 / 4], ystep = p[0xac / 4];

        if ((p[0xa0 / 4] & ~0x07ff07ffULL) ||
            (xstep != 1 && (download || xstep != 0x7ff)) ||
            (ystep != 1 && (download || ystep != 0x7ff))) {
            return crime_transfer_fail(s, offset,
                                       "unsupported GL tiled source");
        }
        hx = xstep == 1 ? 1 : -1;
        hy = ystep == 1 ? 1 : -1;
        sx = 4096 + (int)((p[0xa0 / 4] >> 16) & 0x7ff) +
             (int16_t)(p[0x50 / 4] >> 16);
        sy = 4096 + (int)(p[0xa0 / 4] & 0x7ff) + (int16_t)p[0x50 / 4];
        last_x = sx + g.dx * hx * (int)(g.width - 1);
        last_y = sy + g.dy * hy * (int)(height - 1);
        if (MIN(sx, last_x) < 0 || MAX(sx, last_x) >= 2048 ||
            MIN(sy, last_y) < 0 || MAX(sy, last_y) >= 2048) {
            return crime_transfer_fail(s, offset,
                                       "invalid GL source coordinates");
        }
    }
    if (download) {
        if (p[0xb4 / 4] < 4 || p[0xb4 / 4] > 0x1ffff) {
            return crime_transfer_fail(s, offset,
                                   "unsupported GL download stride");
        }
        destination_pitch = (uint64_t)(g.width - 1) * 4 + p[0xb4 / 4];
        if (!crime_color_envelope(p[0xb0 / 4], destination_pitch,
                                  g.width, height, 4)) {
            return crime_transfer_fail(s, offset,
                                       "invalid GL download envelope");
        }
    }
    if (ignored) {
        crime_note(s, CRIME_NOTE_GL_TRANSFER_RESERVED, primitive, ignored, 0);
    }
    metadata = (uint64_t)g.samples *
               (sizeof(*pixels) + dst.bytes * sizeof(*destination_ids));
    if (metadata > 512 * MiB) {
        return crime_transfer_fail(s, offset, "GL transfer plan exceeds limit");
    }
    pixels = g_try_new(CrimeGLTransferPixel, g.samples);
    destination_ids = g_try_new(uint64_t, (size_t)g.samples * dst.bytes);
    if (!pixels || !destination_ids) {
        return crime_transfer_fail(s, offset,
                                   "GL transfer plan allocation failed");
    }
    for (unsigned r = 0; r < height; r++) {
        int y = g.y0 + g.dy * (int)r;

        for (unsigned c = 0; c < g.width; c++) {
            int x = g.x0 + g.dx * (int)c;
            uint64_t source = p[0xa0 / 4] + (r / ky) * source_pitch +
                              (uint64_t)(c / kx) * 4;
            uint64_t destination = p[0xb0 / 4] + r * destination_pitch +
                                   (uint64_t)c * 4;
            uint32_t mask = dst.mask &
                (draw & 0x80 ? p[0x1b8 / 4] : UINT32_MAX);
            CrimeGLTransferPixel *pixel = &pixels[count];

            if (x < 0 || x >= 2048 || y < 0 || y >= 2048 ||
                (has_screen && crime_render_inside(&screen, x, y) != inside) ||
                ((draw & 0x100000) &&
                 !crime_render_inside(&scissor, x - ox, y - oy))) {
                continue;
            }
            for (unsigned b = 0; b < dst.bytes; b++) {
                unsigned lane = (download ? destination + b :
                                 (uint64_t)x * dst.bytes + b) & 3;

                if (!(draw & (1U << (6 - lane)))) {
                    mask &= ~(0xffU << (8 * (dst.bytes - 1 - b)));
                }
            }
            if (!mask) {
                continue;
            }
            pixel->mask = mask;
            pixel->x = x;
            pixel->y = y;
            for (unsigned endpoint = 0; endpoint < 2; endpoint++) {
                const CrimeTriangleOutput *o = endpoint ? &dst : &src;
                int tx = endpoint ? x : sx + g.dx * hx * (int)c;
                int ty = endpoint ? y : sy + g.dy * hy * (int)r;

                for (unsigned b = 0; b < o->bytes; b++) {
                    uint64_t identity, *physical = endpoint ?
                        &pixel->destination[b] : &pixel->source[b];
                    CrimeRenderTranslation mapped;

                    if (o->bank >= 4) {
                        mapped = crime_render_linear(s, o->bank,
                            (endpoint ? destination : source) + b,
                            physical, &identity);
                    } else {
                        mapped = crime_framebuffer_translate(s, o->bank,
                            (uint64_t)tx * o->bytes + b, ty, 1,
                            physical, &identity);
                    }
                    if (mapped != CRIME_RENDER_MAPPED ||
                        identity > UINT64_MAX / 2) {
                        return crime_transfer_fail(s, offset,
                                                   "invalid GL transfer mapping");
                    }
                    if (endpoint) {
                        bool enabled =
                            (mask >> (8 * (dst.bytes - 1 - b))) & 255;

                        destination_ids[identities++] = identity * 2 + enabled;
                    }
                }
            }
            count++;
        }
    }
    crime_gl_transfer_sort(destination_ids, identities);
    for (unsigned i = 1; i < identities; i++) {
        uint64_t a = destination_ids[i - 1], b = destination_ids[i];

        if (a / 2 == b / 2 && (a & b & 1)) {
            return crime_transfer_fail(s, offset,
                                   "GL transfer destination aliases");
        }
    }
    if (upload || download) {
        for (unsigned i = 0; i < count; i++) {
            for (unsigned b = 0; b < src.bytes; b++) {
                CrimeTransferSpan span;
                unsigned lo = 0, hi = identities;

                if (!crime_transfer_resolve(s, pixels[i].source[b], 1, &span)) {
                    return crime_transfer_fail(s, offset,
                                               "invalid GL transfer source RAM");
                }
                while (lo < hi) {
                    unsigned mid = lo + (hi - lo) / 2;

                    if (destination_ids[mid] / 2 < span.offset) {
                        lo = mid + 1;
                    } else {
                        hi = mid;
                    }
                }
                if (lo < identities && destination_ids[lo] / 2 == span.offset) {
                    return crime_transfer_fail(s, offset,
                                               "GL linear transfer overlaps");
                }
            }
        }
    }
    /* Stable RAM and bounded pure color arithmetic cannot fail here. */
    for (unsigned i = 0; i < count; i++) {
        CrimeGLTransferPixel *pixel = &pixels[i];
        uint8_t source_data[4], destination_data[4];
        int64_t normalized[4];
        uint32_t source, old, packed, result;

        crime_gl_transfer_read(s, pixel->source, src.bytes, source_data);
        crime_gl_transfer_read(s, pixel->destination, dst.bytes,
                               destination_data);
        source = crime_render_load_pixel(source_data, src.bytes) >> src.shift;
        old = crime_render_load_pixel(destination_data, dst.bytes);
        for (unsigned k = 0; k < 4; k++) {
            normalized[k] = src.format == 1 ?
                (k == 3 ? ((source >> 15) & 1) * CRIME_COLOR_ONE :
                          ((source >> (10 - 5 * k)) & 31) * 255) :
                ((source >> (24 - 8 * k)) & 255) * 31;
        }
        packed = crime_color_pack(&dst, p, normalized, old, pixel->x, pixel->y);
        result = (old & ~pixel->mask) |
                 (crime_render_rop(operation, packed, old) & pixel->mask);
        crime_render_store_pixel(destination_data, dst.bytes, result);
        for (unsigned b = 0; b < dst.bytes; b++) {
            if ((pixel->mask >> (8 * (dst.bytes - 1 - b))) & 255) {
                MemTxResult tx = crime_ram_write(s, pixel->destination[b],
                                                 &destination_data[b], 1);

                g_assert(tx == MEMTX_OK);
            }
        }
    }
    return MEMTX_OK;
}

#define CRIME_Z_LIMIT (INT64_C(1) << 36)
#define CRIME_Z_START 1
#define CRIME_Z_DX 2
#define CRIME_Z_DY 4

typedef struct CrimeRenderSZ {
    bool depth, stencil, write_depth, tag, extended;
    uint32_t control, mode, mask;
    int64_t start, dx, dy;
} CrimeRenderSZ;

static bool crime_render_compare(unsigned function, uint32_t a, uint32_t b)
{
    switch (function) {
    case 0:
        return false;
    case 1:
        return a < b;
    case 2:
        return a == b;
    case 3:
        return a <= b;
    case 4:
        return a > b;
    case 5:
        return a != b;
    case 6:
        return a >= b;
    case 7:
        return true;
    default:
        g_assert_not_reached();
    }
}

static bool crime_render_sz_state(const uint64_t *p, unsigned opcode,
                                    CrimeRenderSZ *sz)
{
    uint32_t draw = p[0x18 / 4];

    sz->depth = draw & 4;
    sz->stencil = draw & 1;
    sz->write_depth = sz->depth && (draw & 2);
    sz->control = p[0x1c0 / 4];
    sz->mode = p[0x1e0 / 4];
    sz->mask = p[0x1e8 / 4];
    sz->tag = (sz->depth || sz->stencil) && (sz->control & 0x1000000);
    if (!sz->depth && !sz->stencil) {
        return true;
    }
    if (opcode > 3 || (draw & 0x200000) ||
        !(draw & 0x400000)) {
        return false;
    }
    if (sz->depth && (sz->control & 0xf0000000U)) {
        return false;
    }
    if (sz->stencil && ((sz->mode & 0x8000) || (sz->mask & ~0xffU) ||
        ((sz->mode >> 8) & 15) > 5 || ((sz->mode >> 4) & 15) > 5 ||
        (sz->mode & 15) > 5)) {
        return false;
    }
    if (sz->tag) {
        unsigned comparison = (sz->mode >> 12) & 15;
        unsigned depth_fail = (sz->mode >> 4) & 15;

        if (!sz->depth || !sz->stencil ||
            (comparison != 5 && comparison != 7) ||
            ((sz->mode >> 16) & 255) != 255 ||
            ((sz->mode >> 8) & 15) != 0 ||
            (depth_fail != 0 && depth_fail != 2) ||
            (sz->mode & 15) != 2 ||
            sz->mask != (sz->write_depth ? 255 : 0)) {
            return false;
        }
    }
    return true;
}

static unsigned crime_render_sz_dependencies(int64_t nx, int64_t ny)
{
    return CRIME_Z_START | (nx ? CRIME_Z_DX : 0) | (ny ? CRIME_Z_DY : 0);
}

static bool crime_render_sz_plane(const uint64_t *p, unsigned required,
                                  CrimeRenderSZ *sz, bool affine)
{
    int64_t *coefficients[] = { &sz->start, &sz->dx, &sz->dy };

    sz->extended = false;
    if (!sz->depth) {
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(coefficients); i++) {
        int64_t value = 0;

        if (required & (1U << i)) {
            value = (int64_t)p[(0x1c8 + 8 * i) / 4];
            if (value < -CRIME_Z_LIMIT || value > CRIME_Z_LIMIT) {
                if (!affine) {
                    return false;
                }
                sz->extended = true;
            }
        }
        *coefficients[i] = value;
    }
    return true;
}

static bool crime_render_sz_coefficients(const uint64_t *p, unsigned opcode,
                                           CrimeRenderSZ *sz)
{
    return crime_render_sz_plane(p, CRIME_Z_START | CRIME_Z_DX | CRIME_Z_DY,
                                 sz, false) &&
           ((opcode != 0 && opcode != 3) || (!sz->dx && !sz->dy));
}

static Int128 crime_render_sz_floor(Int128 value, int64_t divisor)
{
    Int128 d = int128_makes64(divisor);
    Int128 quotient = int128_divs(value, d);

    if (int128_lt(int128_rems(value, d), int128_zero())) {
        quotient = int128_sub(quotient, int128_one());
    }
    return quotient;
}

static void crime_render_sz_clamp_depth(Int128 value, uint32_t *depth)
{
    Int128 z = crime_render_sz_floor(value, 4096);

    if (int128_le(z, int128_zero())) {
        *depth = 0;
    } else if (int128_ge(z, int128_makes64(0xffffff))) {
        *depth = 0xffffff;
    } else {
        *depth = int128_getlo(z);
    }
}

static bool crime_render_sz_depth(const CrimeRenderSZ *sz,
                                    const CrimeRenderGeometry *g,
                                    int x, int y, uint32_t *depth)
{
    int64_t z = sz->start;

    if (!sz->depth) {
        *depth = 0;
        return true;
    }
    if (sz->extended) {
        Int128 wide = int128_makes64(sz->start);

        if (g->opcode == 2) {
            int64_t nx = x - g->shade_anchor[0];
            int64_t ny = y - g->shade_anchor[1];

            if (nx) {
                wide = int128_add(wide, crime_line_product(sz->dx, nx));
            }
            if (ny) {
                wide = int128_add(wide, crime_line_product(sz->dy, ny));
            }
        }
        if (int128_lt(wide, int128_makes64(-CRIME_Z_LIMIT)) ||
            !int128_lt(wide, int128_makes64(CRIME_Z_LIMIT))) {
            return false;
        }
        crime_render_sz_clamp_depth(wide, depth);
        return true;
    }
    if (g->opcode == 2) {
        int64_t nx = x - g->shade_anchor[0];
        int64_t ny = y - g->shade_anchor[1];

        if (nx) {
            z += sz->dx * nx;
        }
        if (ny) {
            z += sz->dy * ny;
        }
    }
    if (z < -CRIME_Z_LIMIT || z > CRIME_Z_LIMIT) {
        return false;
    }
    z = z / 4096 - (z % 4096 < 0);
    *depth = CLAMP(z, 0, 0xffffff);
    return true;
}

static uint32_t crime_render_stencil(unsigned operation, unsigned old,
                                       unsigned reference)
{
    switch (operation) {
    case 0:
        return old;
    case 1:
        return 0;
    case 2:
        return reference;
    case 3:
        return MIN(old + 1, 255);
    case 4:
        return old ? old - 1 : 0;
    case 5:
        return old ^ 255;
    default:
        g_assert_not_reached();
    }
}

static bool crime_render_sz_sample(CrimeEngine *s, const CrimeRenderSZ *sz,
                                     unsigned x, unsigned y, uint32_t depth,
                                     CrimeRenderPixel *pixel, bool *color_pass)
{
    uint8_t data[4];
    uint32_t old, stencil, reference = sz->mode >> 24;
    uint32_t stored_depth, next_stencil, mask = 0;
    unsigned operation;
    bool stencil_pass, depth_pass;

    if (crime_render_translate(s, 2, x, y, 4, 4,
        &pixel->sz_address, &pixel->sz_identity) != CRIME_RENDER_MAPPED ||
        crime_ram_read(s, pixel->sz_address, data, 4) != MEMTX_OK) {
        return false;
    }
    old = ldl_be_p(data);
    stencil = old >> 24;
    stored_depth = old & 0xffffff;
    pixel->sz_mask = 0;
    pixel->sz_value = old;
    if (sz->tag) {
        bool predicate = ((sz->mode >> 12) & 7) == 7 || stencil != reference;
        bool materialize = ((sz->mode >> 4) & 15) == 2;
        uint32_t effective = predicate ? sz->control & 0xffffff : stored_depth;

        depth_pass = crime_render_compare((sz->control >> 25) & 7,
                                           depth, effective);
        *color_pass = depth_pass && (predicate || !materialize);
        if (sz->write_depth && (predicate || !materialize) &&
            (depth_pass || (predicate && materialize))) {
            pixel->sz_mask = UINT32_MAX;
            pixel->sz_value = reference << 24 |
                              (depth_pass ? depth : effective);
        }
        return true;
    }
    stencil_pass = !sz->stencil || crime_render_compare(
        (sz->mode >> 12) & 7, reference & (sz->mode >> 16),
        stencil & (sz->mode >> 16));
    depth_pass = !sz->depth || crime_render_compare(
        (sz->control >> 25) & 7, depth, stored_depth);
    *color_pass = stencil_pass && depth_pass;
    operation = !stencil_pass ? (sz->mode >> 8) & 15 :
                !depth_pass ? (sz->mode >> 4) & 15 : sz->mode & 15;
    next_stencil = stencil;
    if (sz->stencil && operation) {
        mask = sz->mask << 24;
        next_stencil = crime_render_stencil(operation, stencil, reference);
    }
    if (*color_pass && sz->write_depth) {
        mask |= 0xffffff;
    }
    pixel->sz_mask = mask;
    pixel->sz_value = (old & ~mask) |
        (((next_stencil << 24) | depth) & mask);
    return true;
}

static int crime_render_compare_sz(const void *a, const void *b, void *opaque)
{
    const CrimeRenderPixel *pixels = opaque;
    uint64_t x = pixels[*(const uint32_t *)a].sz_identity;
    uint64_t y = pixels[*(const uint32_t *)b].sz_identity;

    return (x > y) - (x < y);
}

static bool crime_render_sz_aliases(CrimeRenderPixel *pixels, unsigned count,
                                      unsigned bytes)
{
    g_autofree uint32_t *sz_order = NULL;
    g_autofree uint32_t *color_order = NULL;
    unsigned colors = 0, z = 0, c = 0;

    if (!count) {
        return true;
    }
    sz_order = g_try_new(uint32_t, count);
    color_order = g_try_new(uint32_t, count);
    if (!sz_order || !color_order) {
        return false;
    }
    for (unsigned i = 0; i < count; i++) {
        sz_order[i] = i;
        if (pixels[i].mask) {
            color_order[colors++] = i;
        }
    }
    g_qsort_with_data(sz_order, count, sizeof(*sz_order),
                      crime_render_compare_sz, pixels);
    g_qsort_with_data(color_order, colors, sizeof(*color_order),
                      crime_render_compare_destination, pixels);
    for (unsigned i = 1; i < count; i++) {
        CrimeRenderPixel *a = &pixels[sz_order[i - 1]];
        CrimeRenderPixel *b = &pixels[sz_order[i]];

        if (a->sz_identity + 4 > b->sz_identity && (a->sz_mask || b->sz_mask)) {
            return false;
        }
    }
    while (z < count && c < colors) {
        uint64_t sz = pixels[sz_order[z]].sz_identity;
        uint64_t color = pixels[color_order[c]].destination_id;

        if (sz + 4 <= color) {
            z++;
        } else if (color + bytes <= sz) {
            c++;
        } else {
            return false;
        }
    }
    return true;
}

static MemTxResult crime_render_execute_plan(CrimeEngine *s, hwaddr offset,
                                           CrimeRenderPixel *pixels,
                                           unsigned count, unsigned bytes,
                                           const CrimeTriangleOutput *o,
                                           const uint64_t *p,
                                           unsigned operation, bool sz)
{
    /* Read and stage every result before the first destination write. */
    for (unsigned i = 0; i < count; i++) {
        CrimeRenderPixel *pixel = &pixels[i];
        uint8_t data[4];
        uint32_t old, source, result;

        if (!pixel->mask) {
            continue;
        }
        if (crime_ram_read(s, pixel->destination, data, bytes) != MEMTX_OK) {
            return crime_transfer_fail(s, offset,
                                       "validated triangle read failed");
        }
        old = crime_render_load_pixel(data, bytes);
        source = o ? crime_triangle_pack(o, p, pixel->color, old,
                                          pixel->x, pixel->y) : pixel->color;
        result = crime_render_rop(operation, source, old);
        pixel->color = (old & ~pixel->mask) | (result & pixel->mask);
    }
    for (unsigned i = 0; i < count; i++) {
        uint8_t data[4];

        if (pixels[i].mask) {
            crime_render_store_pixel(data, bytes, pixels[i].color);
            if (crime_ram_write(s, pixels[i].destination, data,
                                bytes) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                           "validated color write failed");
            }
        }
        if (sz && pixels[i].sz_mask) {
            stl_be_p(data, pixels[i].sz_value);
            if (crime_ram_write(s, pixels[i].sz_address, data, 4) != MEMTX_OK) {
                return crime_transfer_fail(s, offset,
                                           "validated SZ write failed");
            }
        }
    }
    return MEMTX_OK;
}

/* Modular iteration and ideal signed clamp are functional policies. */
static bool crime_triangle_shade(const uint64_t *p,
                                  const CrimeRenderGeometry *g,
                                  int x, int y, uint32_t *color)
{
    static const unsigned dx[] = { 0xf0, 0xf4, 0x100, 0x104 };
    static const unsigned dy[] = { 0xf8, 0xfc, 0x108, 0x10c };

    *color = 0;
    for (unsigned k = 0; k < 4; k++) {
        int64_t start = sextract32(p[(0xe0 + 4 * k) / 4], 0, 21);
        int64_t a = sextract32(p[dx[k] / 4], 0, 21);
        int64_t b = sextract32(p[dy[k] / 4], 0, 21);
        int64_t value = start + a * (x - g->shade_anchor[0]) +
                        b * (y - g->shade_anchor[1]);
        int64_t component;

        value = sextract64((uint64_t)value, 0, 21);
        component = value / 4096 - (value % 4096 < 0);
        *color |= CLAMP(component, 0, 255) << (24 - 8 * k);
    }
    return true;
}

typedef struct CrimeLineFragment {
    int x, y;
    uint32_t color, depth;
} CrimeLineFragment;

typedef struct CrimeLineFragments {
    CrimeLineFragment *data;
    unsigned len, capacity;
} CrimeLineFragments;

static void crime_line_fragments_clear(CrimeLineFragments *fragments)
{
    g_free(fragments->data);
}

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(CrimeLineFragments, crime_line_fragments_clear)

static bool crime_gl_line_depth(const CrimeRenderSZ *sz,
                                const CrimeGLLine *line, int x, int y,
                                uint32_t *depth)
{
    int64_t n, z;

    *depth = 0;
    if (!sz->depth) {
        return true;
    }
    if (sz->extended) {
        Int128 wide_n = crime_line_product(sz->start, 64);
        Int128 wide_z;

        if (64 * x != line->vertex[0][0]) {
            wide_n = int128_add(wide_n, crime_line_product(
                sz->dx, 64 * x - line->vertex[0][0]));
        }
        if (64 * y != line->vertex[0][1]) {
            wide_n = int128_add(wide_n, crime_line_product(
                sz->dy, 64 * y - line->vertex[0][1]));
        }
        wide_z = crime_render_sz_floor(wide_n, 64);
        if (int128_lt(wide_z, int128_makes64(-CRIME_Z_LIMIT)) ||
            !int128_lt(wide_z, int128_makes64(CRIME_Z_LIMIT))) {
            return false;
        }
        crime_render_sz_clamp_depth(wide_z, depth);
        return true;
    }
    n = 64 * sz->start;
    if (64 * x != line->vertex[0][0]) {
        n += sz->dx * (64 * x - line->vertex[0][0]);
    }
    if (64 * y != line->vertex[0][1]) {
        n += sz->dy * (64 * y - line->vertex[0][1]);
    }
    z = crime_line_floor(n, 64);
    if (z < -CRIME_Z_LIMIT || z > CRIME_Z_LIMIT) {
        return false;
    }
    *depth = CLAMP(crime_line_floor(z, 4096), 0, 0xffffff);
    return true;
}

static bool crime_gl_line_sz_phase(const CrimeRenderSZ *sz,
                                   const CrimeGLLine *line)
{
    for (unsigned width = 37; width < 64; width++) {
        Int128 modulus = int128_lshift(int128_one(), width);
        int64_t dx = sextract64((uint64_t)sz->dx, 0, width);
        int64_t dy = sextract64((uint64_t)sz->dy, 0, width);
        Int128 qdx = int128_divs(int128_sub(int128_makes64(sz->dx),
                                            int128_makes64(dx)), modulus);
        Int128 qdy = int128_divs(int128_sub(int128_makes64(sz->dy),
                                            int128_makes64(dy)), modulus);
        uint64_t phase = int128_getlo(qdx) *
                         ((uint64_t)line->vertex[0][0] & 63) +
                         int128_getlo(qdy) *
                         ((uint64_t)line->vertex[0][1] & 63);

        if (phase & 63) {
            return false;
        }
    }
    /* At width 64 the projected derivatives are the source words. */
    return true;
}

static bool crime_gl_line_color(const uint64_t *p, const CrimeGLLine *line,
                                  int x, int y, unsigned coverage,
                                  uint32_t *color)
{
    static const unsigned dx[] = { 0xf0, 0xf4, 0x100, 0x104 };
    static const unsigned dy[] = { 0xf8, 0xfc, 0x108, 0x10c };

    if (x <= -(1 << 18) || x >= (1 << 18) ||
        y <= -(1 << 18) || y >= (1 << 18)) {
        return false;
    }
    *color = p[0xd0 / 4];
    if (p[0x18 / 4] & 0x10000) {
        *color = 0;
        for (unsigned k = 0; k < 4; k++) {
            int64_t start = sextract32(p[(0xe0 + 4 * k) / 4], 0, 21);
            int64_t a = sextract32(p[dx[k] / 4], 0, 21);
            int64_t b = sextract32(p[dy[k] / 4], 0, 21);
            int64_t n = 64 * start + a * (64 * x - line->vertex[0][0]) +
                        b * (64 * y - line->vertex[0][1]);
            int64_t value = crime_line_floor(n, 64);
            int64_t component;

            if (value < -(1 << 20) || value >= (1 << 20)) {
                return false;
            }
            component = CLAMP(crime_line_floor(value, 4096), 0, 255);
            *color |= component << (24 - 8 * k);
        }
    }
    if (line->aa) {
        *color = (*color & 0xffffff00U) | ((*color & 255) * coverage / 256);
    }
    return true;
}

static bool crime_gl_line_emit(const uint64_t *p, const CrimeGLLine *line,
                                 const CrimeRenderSZ *sz,
                                 CrimeLineFragments *fragments,
                                 unsigned *required,
                                 int x, int y, unsigned coverage, bool enabled)
{
    CrimeLineFragment fragment = { .x = x, .y = y };

    if (required) {
        *required |= crime_render_sz_dependencies(
            64 * x - line->vertex[0][0], 64 * y - line->vertex[0][1]);
        return true;
    }
    if (!crime_gl_line_color(p, line, x, y, coverage, &fragment.color) ||
        !crime_gl_line_depth(sz, line, x, y, &fragment.depth)) {
        return false;
    }
    if (enabled && x >= 0 && y >= 0 && x < 2048 && y < 2048) {
        if (fragments->len >= 2048 * 2048) {
            return false;
        }
        if (fragments->len == fragments->capacity) {
            unsigned capacity = fragments->capacity ?
                                fragments->capacity * 2 : 64;
            CrimeLineFragment *data = g_try_realloc_n(
                fragments->data, capacity, sizeof(*data));

            if (!data) {
                return false;
            }
            fragments->data = data;
            fragments->capacity = capacity;
        }
        fragments->data[fragments->len++] = fragment;
    }
    return true;
}

static bool crime_gl_line_band(const uint64_t *p, const CrimeGLLine *line,
                                 const CrimeRenderSZ *sz,
                                 CrimeLineFragments *fragments,
                                 unsigned *required,
                                 int major, int first, int last, bool enabled)
{
    int step = line->xmajor ? -1 : 1;

    for (int minor = line->xmajor ? last : first;
         minor >= first && minor <= last; minor += step) {
        int x = line->xmajor ? major : minor;
        int y = line->xmajor ? minor : major;

        if (!crime_gl_line_emit(p, line, sz, fragments, required,
                                 x, y, 255, enabled)) {
            return false;
        }
    }
    return true;
}

static bool crime_gl_line_generate(const uint64_t *p, const CrimeGLLine *line,
                                     const CrimeRenderSZ *sz,
                                     CrimeLineFragments *fragments,
                                     unsigned *required)
{
    unsigned major_axis = line->xmajor ? 0 : 1, minor_axis = 1 - major_axis;
    int first, last;
    float_status fs = { 0 };

    if (line->empty) {
        return true;
    }
    set_float_rounding_mode(float_round_nearest_even, &fs);
    if (line->aa) {
        first = crime_line_floor(MIN(line->p[major_axis], line->q[major_axis]),
                                  CRIME_LINE_SCALE) - 2;
        last = crime_line_floor(MAX(line->p[major_axis], line->q[major_axis]),
                                 CRIME_LINE_SCALE) + 2;
        for (int major = first; major <= last; major++) {
            int center = crime_line_floor(line->j14 +
                                           line->slope * (major - line->k0),
                                           16384);

            /* The normal band and pixel square fit this minor range. */
            for (int minor = center - 4; minor <= center + 4; minor++) {
                int x = line->xmajor ? major : minor;
                int y = line->xmajor ? minor : major;
                float64 area;
                unsigned coverage;

                if (!crime_gl_line_area(line, x, y, &area)) {
                    return false;
                }
                if (!float64_lt(float64_zero, area, &fs)) {
                    continue;
                }
                coverage = MIN(255, float64_to_uint32_round_to_zero(
                    float64_mul(area, int64_to_float64(256, &fs), &fs), &fs));
                if (!crime_gl_line_emit(p, line, sz, fragments, required,
                                         x, y, coverage, true)) {
                    return false;
                }
            }
        }
    } else {
        int64_t a = line->vertex[0][major_axis];
        int64_t b = line->vertex[1][major_axis];
        int64_t delta = b - a;
        int64_t minor_delta = line->vertex[1][minor_axis] -
                              line->vertex[0][minor_axis];
        int64_t minor_start = line->vertex[0][minor_axis] +
            (line->xmajor ? 32 : -32) * (int64_t)(line->width - 1);
        bool stipple = p[0x18 / 4] & 0x80000;
        unsigned mode = p[0xc0 / 4];
        unsigned start_bit = (mode >> 24) & 31, bit = start_bit;
        unsigned last_bit = (mode >> 16) & 31;
        unsigned repeat = (mode >> 8) & 255, max_repeat = mode & 255;
        int step = delta > 0 ? 1 : -1;

        first = crime_line_floor(MIN(a, b), 64) - 1;
        last = crime_line_floor(MAX(a, b), 64) + 1;
        for (int major = delta > 0 ? first : last;
             major >= first && major <= last; major += step) {
            int64_t numerator = minor_start * delta +
                                minor_delta * (64 * major - a);
            int64_t denominator = delta * 64;
            int center, lo = INT_MAX, hi = INT_MIN;
            bool enabled = !stipple || (p[0xc4 / 4] & (1U << (31 - bit)));

            if (denominator < 0) {
                numerator = -numerator;
                denominator = -denominator;
            }
            center = crime_line_floor(numerator, denominator);
            for (int minor = center - 2; minor <= center + 2; minor++) {
                int x = line->xmajor ? major : minor;
                int y = line->xmajor ? minor : major;
                int begin, end;

                if (!crime_gl_line_diamond(line, x, y)) {
                    continue;
                }
                begin = line->xmajor ? minor - (int)line->width + 1 : minor;
                end = line->xmajor ? minor : minor + (int)line->width - 1;
                if (lo != INT_MAX && begin > hi + 1) {
                    if (!crime_gl_line_band(p, line, sz, fragments, required,
                                            major, lo, hi, enabled)) {
                        return false;
                    }
                    lo = INT_MAX;
                }
                lo = MIN(lo, begin);
                hi = MAX(hi, end);
            }
            if (lo != INT_MAX &&
                !crime_gl_line_band(p, line, sz, fragments, required,
                                     major, lo, hi, enabled)) {
                return false;
            }
            if (lo != INT_MAX && stipple) {
                if (repeat < max_repeat) {
                    repeat++;
                } else {
                    repeat = 0;
                    bit = bit == last_bit ? start_bit : bit + 1;
                }
            }
        }
    }
    return !(get_float_exception_flags(&fs) &
             (float_flag_invalid | float_flag_divbyzero | float_flag_overflow));
}

bool frozen_crime_engine_line_coverage(const CrimeEngine *s, int x, int y,
                                       uint64_t *bits)
{
    CrimeGLLine line = { 0 };
    float64 area;

    if (!s->legacy_software || !s->functional ||
        !crime_gl_line_state(s->render.parameter, &line) || !line.aa ||
        !crime_gl_line_area(&line, x, y, &area)) {
        return false;
    }
    *bits = float64_val(area);
    return true;
}

static bool crime_texture_ram(void *opaque, uint64_t address, unsigned size,
                               uint64_t *identity, uint8_t *data)
{
    CrimeEngine *s = opaque;
    CrimeTransferSpan span;

    if (!crime_transfer_resolve(s, address, size, &span) ||
        crime_ram_read(s, address, data, size) != MEMTX_OK) {
        return false;
    }
    *identity = span.offset;
    return true;
}

static MemTxResult crime_render_de_commit(CrimeEngine *s, hwaddr offset,
                                           unsigned index, uint64_t value,
                                           unsigned words,
                                           unsigned access_size)
{
    uint64_t p[128], linear_first = 0, linear_pitch = 0, linear_last = 0;
    uint32_t draw, clip, plane, stipple_mode;
    unsigned destination_bank, source_bank = 0, bytes, stride;
    unsigned source_bytes, source_stride, screen_count = 0;
    unsigned count = 0, suppressed = 0, operation;
    unsigned bit = 0, repeat = 0, first = 0, last = 0, max_repeat = 0;
    int sx, sy, destination_x, destination_y;
    bool copy, stipple, overlap, inside, upload, download, transfer;
    bool alpha, alpha_pass, triangle, sz_active, gl_rectangle;
    bool native_gl, gl_line, gl_point, gl_span;
    bool textured_alpha_mode, textured_alpha_triangle;
    bool textured_alpha_split, textured_alpha_split_requested;
    CrimeRenderClip scissor, screen[5];
    CrimeRenderGeometry geometry = { 0 };
    CrimeTriangleOutput output = { 0 };
    CrimeRenderSZ sz = { 0 };
    CrimeGLLine line = { 0 };
    g_auto(CrimeLineFragments) line_fragments = { 0 };
    g_autoptr(CrimeTexture) texture = NULL;
    g_autofree CrimeRenderPixel *pixels = NULL;
    g_autoptr(GArray) bounded_pixels = NULL;
    MemTxResult result;

    memcpy(p, s->render.parameter, sizeof(p));
    if (words) {
        p[index] = words == 2 ? value >> 32 : value;
    }
    if (words == 2) {
        p[index + 1] = (uint32_t)value;
    }
    draw = p[0x18 / 4];
    clip = p[0x10 / 4];
    copy = draw & 0x200000;
    for (unsigned role = 0; role < 2; role++) {
        uint32_t raw = p[role ? 8 / 4 : 0];
        uint32_t ignored = raw & 0xffffe000U;

        if ((role || copy) && ignored &&
            !(s->render_mode_reported & (1U << role))) {
            crime_note(s, CRIME_NOTE_MODE_RESERVED, role, raw, ignored);
            s->render_mode_reported |= 1U << role;
        }
    }
    if (s->legacy_software && (p[0x60 / 4] >> 24) == 3 &&
        (draw & 0x600000) == 0x600000) {
        result = crime_render_gl_transfer(s, offset, p, index, words);
        if (result == MEMTX_OK) {
            for (unsigned i = 0; i < words; i++) {
                s->render.parameter[index + i] = p[index + i];
            }
        }
        return result;
    }
    triangle = (p[0x60 / 4] >> 24) == 2;
    sz_active = draw & 5;
    textured_alpha_mode = triangle &&
        (draw & 0x408800) == 0x408800 &&
        !(draw & (0x10000 | 0xe0000 | 0x200000 | 0x4000 | 0x1000 |
                  0x2000 | 0x400 | 5));
    textured_alpha_triangle = textured_alpha_mode &&
        (p[0x8 / 4] & 0x3ff) == 0x228;
    textured_alpha_split = textured_alpha_mode && !(draw & 2) &&
        (p[0x8 / 4] & 0x3fe) == 0x226;
    textured_alpha_split_requested = triangle &&
        (draw & 0x408800) == 0x408800 &&
        ((p[0x8 / 4] & 0x3fe) == 0x226);
    alpha = draw & 0x800;
    if (alpha && ((p[0x198 / 4] >> 8) & 15) > 7) {
        return crime_transfer_fail(s, offset, "unsupported alpha comparison");
    }
    gl_rectangle = (p[0x60 / 4] >> 24) == 3 && (draw & 0x400000);
    gl_line = (p[0x60 / 4] >> 24) == 1 && (draw & 0x400000);
    gl_point = !(p[0x60 / 4] >> 24) && (draw & 0x400000);
    native_gl = triangle || gl_rectangle || gl_line || gl_point;
    gl_span = gl_rectangle && (draw & 0x40000);
    if ((textured_alpha_split_requested && !textured_alpha_split) ||
        (draw & ~(gl_line ? (draw & 0x1000 ? 0x511ff8U : 0x590fffU) :
                 gl_rectangle ? 0x551fffU : gl_point ? 0x511fffU :
                    triangle ? (0x5b97ffU |
                                (sz_active || textured_alpha_triangle ||
                                 textured_alpha_split ?
                                 0x800U : 0)) :
                               0x3e0affU)) ||
        (native_gl ? (!(draw & 0x400000) ||
                      !crime_triangle_output(p[0x8 / 4], &output)) :
                    (p[0x50 / 4] ||
                     (copy ? p[0x58 / 4] != 0 :
                             (p[0x58 / 4] & 0x80008000U)))) ||
        !crime_render_geometry(p, &geometry)) {
        return crime_render_fail(s, offset, "unsupported primitive state", p,
                                 value, access_size);
    }
    if (draw & 0x8000) {
        if (!triangle || geometry.samples > CRIME_TEXTURE_MAX_FRAGMENTS) {
            return crime_transfer_fail(s, offset,
                                       "unsupported texture primitive");
        }
        texture = sgi_crime_texture_new(p, s->render.texture,
                                        geometry.shade_anchor[0],
                                        geometry.shade_anchor[1], false,
                                        crime_texture_ram, s);
        if (!texture) {
            return crime_transfer_fail(s, offset, "unsupported texture state");
        }
    }
    if (gl_line && (draw & 0x80007) && words &&
        (index == 0x190 / 4 || index == 0x194 / 4 ||
         crime_render_texture_start(index * 4))) {
        return crime_transfer_fail(s, offset,
                                   "unsupported composed GL line START");
    }
    if (words && (index == 0x190 / 4 || index == 0x194 / 4) && !gl_line) {
        return crime_transfer_fail(s, offset,
                                   "AA START requires native GL line");
    }
    if (((draw & 7) && (copy || !native_gl)) ||
        !crime_render_sz_state(p, geometry.opcode, &sz)) {
        return crime_render_fail(s, offset,
                                 "unsupported depth/stencil state: controls",
                                 p, value, access_size);
    }
    if (!triangle && !gl_line &&
        !crime_render_sz_coefficients(p, geometry.opcode, &sz)) {
        return crime_render_fail(s,
            offset, "unsupported depth/stencil state: coefficients", p,
            value, access_size);
    }
    if (native_gl && (draw & 0x400) &&
        ((p[0x1a8 / 4] & ~0xfffULL) ||
         ((p[0x1a8 / 4] >> 8) & 15) > 4 ||
         ((p[0x1a8 / 4] >> 4) & 15) > 12 ||
         (p[0x1a8 / 4] & 15) > 11)) {
        return crime_transfer_fail(s, offset, "unsupported blend function");
    }
    destination_x = native_gl ? (int16_t)(p[0x58 / 4] >> 16) :
                               (int)(p[0x58 / 4] >> 16);
    destination_y = native_gl ? (int16_t)p[0x58 / 4] :
                               (int)(p[0x58 / 4] & 0xffff);
    stipple = (geometry.opcode == 1 && (draw & 0x80000)) ||
              (geometry.opcode == 3 && (draw & 0x40000));
    if (alpha && (copy || (stipple && !gl_line && !gl_span) ||
                  (!gl_line && !gl_rectangle && !gl_point &&
                   (p[0x8 / 4] & 0x3ffU) != 0x228 &&
                   !textured_alpha_split))) {
        return crime_transfer_fail(s, offset, "unsupported alpha primitive");
    }
    if (copy && (geometry.opcode != 3 || stipple)) {
        return crime_transfer_fail(s, offset,
                                   "unsupported stipple or primitive copy");
    }
    if (stipple) {
        stipple_mode = p[0xc0 / 4];
        first = bit = (stipple_mode >> 24) & 31;
        last = (stipple_mode >> 16) & 31;
        repeat = (stipple_mode >> 8) & 255;
        max_repeat = stipple_mode & 255;
        if ((stipple_mode & 0xe0e00000U) || first > last ||
            repeat > max_repeat) {
            return crime_transfer_fail(s, offset, "invalid stipple mode");
        }
    }
    if (copy && ((p[0] | p[8 / 4]) & 0xf0) &&
        (((p[0] >> 10) & 7) >= 4 || ((p[8 / 4] >> 10) & 7) >= 4)) {
        if (words && (index == 0xb0 / 4 || index == 0xb4 / 4) &&
            ((p[8 / 4] >> 10) & 7) < 4) {
            return crime_transfer_fail(s, offset,
                                       "destination START requires download");
        }
        result = crime_render_color(s, offset, p, &geometry);
        if (result == MEMTX_OK) {
            for (unsigned i = 0; i < words; i++) {
                s->render.parameter[index + i] = p[index + i];
            }
        }
        return result;
    }
    if (native_gl) {
        destination_bank = output.bank;
        bytes = stride = output.bytes;
    } else if (!crime_render_mode(p[0x8 / 4], &destination_bank,
                                  &bytes, &stride)) {
        return crime_transfer_fail(s, offset, "unsupported destination mode");
    }
    if (copy &&
        !crime_render_mode(p[0], &source_bank, &source_bytes, &source_stride)) {
        return crime_transfer_fail(s, offset, "unsupported rectangle source");
    }
    upload = copy && source_bank >= 4 && destination_bank < 3;
    download = copy && source_bank < 3 && destination_bank >= 4;
    transfer = upload || download;
    if (transfer) {
        if (bytes != 1 || source_bytes != 1 || (draw & ~0x3002f8U)) {
            return crime_transfer_fail(s, offset,
                                       "unsupported indexed transfer");
        }
    } else if (destination_bank >= 4 || (copy && source_bank >= 4) ||
               (copy && (source_bytes != bytes || source_stride != stride ||
                         p[0xa8 / 4] != 1 || p[0xac / 4] != 1))) {
        return crime_transfer_fail(s, offset, "unsupported rectangle layout");
    }
    if (words && (index == 0xb0 / 4 || index == 0xb4 / 4) && !download) {
        return crime_transfer_fail(s, offset,
                                   "destination START requires download");
    }
    operation = draw & 0x200 ? p[0x1b0 / 4] : 3;
    if ((draw & 0x200) && p[0x1b0 / 4] > 15) {
        return crime_transfer_fail(s, offset, "unsupported raster operation");
    }
    inside = clip & 31;
    if ((clip & ~(native_gl ? 0x7ffU : 0x3ffU)) ||
        ((clip & 31) & ~((clip >> 5) & 31))) {
        return crime_render_fail(s, offset, "unsupported clip mode", p, value,
                                 access_size);
    }
    for (unsigned n = 0; n < 5; n++) {
        if (clip & (1U << (5 + n))) {
            CrimeRenderClip box = crime_render_clip(p[(0x20 + 8 * n) / 4]);

            if (box.xmin > box.xmax || box.ymin > box.ymax) {
                return crime_transfer_fail(s, offset, "invalid screen mask");
            }
            screen[screen_count++] = box;
        }
    }
    if (screen_count > 1 &&
        ((clip & 31) != ((clip >> 5) & 31) || transfer)) {
        return crime_transfer_fail(s, offset, "unsupported screen mask union");
    }
    scissor = crime_render_clip(p[0x48 / 4]);
    if ((draw & 0x100000) &&
        (scissor.xmin > scissor.xmax || scissor.ymin > scissor.ymax)) {
        return crime_transfer_fail(s, offset, "invalid scissor");
    }
    sx = p[0xa0 / 4] >> 16;
    sy = p[0xa0 / 4] & 0xffff;
    if (download) {
        if (sx >= 2048 || sy >= 2048 || sx + geometry.width > 2048 ||
            sy + geometry.samples / geometry.width > 2048 ||
            p[0xa8 / 4] != 1 || p[0xac / 4] != 1 || p[0xb4 / 4] != 1) {
            return crime_transfer_fail(s, offset, "invalid indexed download");
        }
        linear_first = p[0xb0 / 4];
        linear_pitch = geometry.width;
        linear_last = linear_first + geometry.samples - 1;
    } else if (upload) {
        if (p[0xa8 / 4] != 1 || !p[0xac / 4] || p[0xac / 4] >= 0x10000000) {
            return crime_transfer_fail(s, offset,
                                       "unsupported upload source step");
        }
        linear_first = p[0xa0 / 4];
        linear_pitch = geometry.width - 1 + p[0xac / 4];
        linear_last = linear_first +
            (geometry.samples / geometry.width - 1) * linear_pitch +
            geometry.width - 1;
    } else if (copy && (sx >= 2048 || sy >= 2048 ||
                        sx + geometry.x1 - geometry.x0 < 0 ||
                        sx + geometry.x1 - geometry.x0 >= 2048 ||
                        sy + geometry.y1 - geometry.y0 < 0 ||
                        sy + geometry.y1 - geometry.y0 >= 2048)) {
        return crime_transfer_fail(s, offset, "invalid source rectangle");
    }
    if (transfer && (linear_last > UINT32_MAX ||
        (linear_last >> 12) - (linear_first >> 12) >= 32)) {
        return crime_transfer_fail(s, offset,
                                   "invalid indexed linear envelope");
    }
    plane = draw & 0x80 ? p[0x1b8 / 4] : UINT32_MAX;
    plane &= native_gl ? output.mask : UINT32_MAX >> (32 - 8 * bytes);
    alpha_pass = !alpha || crime_render_alpha_pass(p[0xd0 / 4], p[0x198 / 4]);
    if (gl_line) {
        unsigned required = 0;

        if (!crime_gl_line_state(p, &line)) {
            return crime_transfer_fail(s, offset, "invalid GL line producer");
        }
        /* Include stipple-disabled, width-replicated and offscreen samples. */
        if (sz.depth &&
            !crime_gl_line_generate(p, &line, &sz, NULL, &required)) {
            return crime_render_fail(s, offset,
                                     "unsupported depth/stencil state: GL "
                                     "line geometry",
                                     p, value, access_size);
        }
        if (sz.depth && !crime_render_sz_plane(p, required, &sz, !line.aa)) {
            return crime_render_fail(s, offset,
                                     "unsupported depth/stencil state: GL "
                                     "line plane",
                                     p, value, access_size);
        }
        if (sz.extended && !crime_gl_line_sz_phase(&sz, &line)) {
            return crime_render_fail(s, offset,
                                     "unsupported depth/stencil state: GL "
                                     "line phase",
                                     p, value, access_size);
        }
        if (!crime_gl_line_generate(p, &line, &sz, &line_fragments, NULL)) {
            return crime_transfer_fail(s, offset, "invalid GL line producer");
        }
        geometry.samples = geometry.capacity = line_fragments.len;
    } else if (triangle && sz.depth) {
        unsigned required = 0;

        for (unsigned i = 0; i < geometry.samples; i++) {
            int x, y;

            crime_render_sample(&geometry, i, &x, &y);
            if (crime_render_triangle_inside(&geometry, x, y)) {
                required |= crime_render_sz_dependencies(
                    x - geometry.shade_anchor[0], y - geometry.shade_anchor[1]);
            }
        }
        if (!crime_render_sz_plane(p, required, &sz, true)) {
            return crime_render_fail(s, offset,
                                     "unsupported depth/stencil state: "
                                     "triangle plane",
                                     p, value, access_size);
        }
        if (sz.extended) {
            uint32_t depth;

            /* Integer weights preserve each common-width projection. */
            for (unsigned i = 0; i < geometry.samples; i++) {
                int x, y;

                crime_render_sample(&geometry, i, &x, &y);
                if (crime_render_triangle_inside(&geometry, x, y) &&
                    !crime_render_sz_depth(&sz, &geometry, x, y, &depth)) {
                    return crime_render_fail(s,
                        offset, "unsupported depth/stencil state: triangle "
                                "sample range",
                        p, value, access_size);
                }
            }
        }
    }
    if (geometry.opcode <= 1 && !native_gl) {
        bounded_pixels = g_array_new(false, false, sizeof(CrimeRenderPixel));
    } else {
        pixels = g_try_new(CrimeRenderPixel, geometry.capacity);
        if (geometry.capacity && !pixels) {
            return crime_transfer_fail(s, offset,
                                       "primitive allocation failed");
        }
    }
    for (unsigned i = 0; i < geometry.samples; i++) {
        int cx, cy;
        unsigned stripe_x = 1, stripe_y = 1, first_col = 0, first_row = 0;
        uint32_t color = p[0xd0 / 4], fragment_depth = 0;
        uint32_t linear = transfer ? linear_first +
            (i / geometry.width) * linear_pitch + i % geometry.width : 0;
        bool foreground = gl_line || !stipple ||
                          (p[0xc4 / 4] & (1U << (31 - bit)));

        if (stipple && !gl_line) {
            if (repeat < max_repeat) {
                repeat++;
            } else {
                repeat = 0;
                bit = bit == last ? first : bit + 1;
            }
        }
        if (!foreground) {
            if (!(draw & 0x20000)) {
                continue;
            }
            color = p[0xd8 / 4];
        }
        if (gl_line) {
            CrimeLineFragment *fragment = &line_fragments.data[i];

            cx = fragment->x;
            cy = fragment->y;
            color = fragment->color;
            fragment_depth = fragment->depth;
            alpha_pass = !alpha ||
                         crime_render_alpha_pass(color, p[0x198 / 4]);
        } else {
            crime_render_sample(&geometry, i, &cx, &cy);
        }
        if (triangle) {
            if (!crime_render_triangle_inside(&geometry, cx, cy)) {
                continue;
            }
            if ((draw & 0x10000) &&
                !crime_triangle_shade(p, &geometry, cx, cy, &color)) {
                return crime_transfer_fail(s, offset,
                                           "shade arithmetic overflow");
            }
            if (texture &&
                !sgi_crime_texture_sample(texture, cx, cy, &color)) {
                return crime_transfer_fail(s, offset, "invalid texture sample");
            }
            alpha_pass = !alpha ||
                         crime_render_alpha_pass(color, p[0x198 / 4]);
        }
        if (sz_active && !gl_line && !crime_render_sz_depth(&sz, &geometry,
                                                 cx, cy, &fragment_depth)) {
            return crime_transfer_fail(s, offset, "depth arithmetic overflow");
        }
        if (geometry.opcode == 1 && !gl_line) {
            if (!geometry.steps || !geometry.xmajor) {
                stripe_x = geometry.thickness;
                cx += geometry.lower;
            }
            if (!geometry.steps || geometry.xmajor) {
                stripe_y = geometry.thickness;
                cy += geometry.lower;
            }
        }
        if (geometry.opcode <= 1 && !native_gl) {
            int64_t left = (int64_t)cx + destination_x;
            int64_t top = (int64_t)cy + destination_y;

            if (left >= 2048 || top >= 2048 ||
                left + stripe_x <= 0 || top + stripe_y <= 0) {
                continue;
            }
            first_col = MAX(0LL, -left);
            first_row = MAX(0LL, -top);
            stripe_x = MIN((int64_t)stripe_x, 2048 - left);
            stripe_y = MIN((int64_t)stripe_y, 2048 - top);
        }
        for (unsigned row = first_row; row < stripe_y; row++) {
            int local_y = cy + (int)row;
            int y = local_y + (native_gl ? 0 : destination_y);

            for (unsigned col = first_col; col < stripe_x; col++) {
                int local_x = cx + (int)col;
                int x = local_x + (native_gl ? 0 : destination_x);
                uint32_t mask = plane;
                CrimeRenderPixel bounded_pixel = { 0 };
                CrimeRenderPixel *pixel;
                CrimeRenderTranslation translation;
                bool screen_pass = !screen_count;

                for (unsigned n = 0; n < screen_count; n++) {
                    screen_pass |= crime_render_inside(&screen[n], x, y) ==
                                   inside;
                }
                if (x < 0 || x >= 2048 || y < 0 || y >= 2048 ||
                    ((draw & 0x100000) &&
                     !crime_render_inside(&scissor,
                         native_gl ? x - destination_x : local_x,
                         native_gl ? y - destination_y : local_y)) ||
                    !screen_pass) {
                    continue;
                }
                for (unsigned b = 0; b < bytes; b++) {
                    unsigned lane = download ? (linear & 3) :
                        (x * stride + stride - bytes + b) & 3;

                    if (!(draw & (1U << (6 - lane)))) {
                        mask &= ~(0xffU << (8 * (bytes - 1 - b)));
                    }
                }
                if ((!mask && !sz_active) || !alpha_pass) {
                    continue;
                }
                pixel = bounded_pixels ? &bounded_pixel : &pixels[count];
                *pixel = (CrimeRenderPixel) { 0 };
                if (sz_active) {
                    bool color_pass;

                    if (!crime_render_sz_sample(s, &sz, x, y, fragment_depth,
                                                 pixel, &color_pass)) {
                        return crime_transfer_fail(s, offset,
                                                   "invalid SZ mapping");
                    }
                    if (!color_pass) {
                        mask = 0;
                    }
                }
                if (!mask) {
                    translation = CRIME_RENDER_MAPPED;
                } else if (download) {
                    translation = crime_render_linear(
                        s, destination_bank, linear, &pixel->destination,
                        &pixel->destination_id);
                } else {
                    translation = crime_render_translate(
                        s, destination_bank, x, y, bytes, stride,
                        &pixel->destination, &pixel->destination_id);
                }

                if (!copy && translation == CRIME_RENDER_INVALID_TILE) {
                    suppressed++;
                    if (!sz_active) {
                        continue;
                    }
                    mask = 0;
                    translation = CRIME_RENDER_MAPPED;
                }
                if (translation != CRIME_RENDER_MAPPED) {
                    return crime_transfer_fail(s, offset,
                                               "invalid primitive mapping");
                }
                if (copy) {
                    if (upload) {
                        translation = crime_render_linear(
                            s, source_bank, linear, &pixel->source,
                            &pixel->source_id);
                    } else {
                        int origin_x = download ?
                            MIN(geometry.x0, geometry.x1) : geometry.x0;
                        int origin_y = download ?
                            MIN(geometry.y0, geometry.y1) : geometry.y0;

                        translation = crime_render_translate(
                            s, source_bank, sx + x - origin_x,
                            sy + y - origin_y, source_bytes, source_stride,
                            &pixel->source, &pixel->source_id);
                    }
                }
                if (copy && translation != CRIME_RENDER_MAPPED) {
                    return crime_transfer_fail(s, offset,
                                               "invalid primitive mapping");
                }
                pixel->mask = mask;
                pixel->color = color;
                pixel->x = x;
                pixel->y = y;
                if (bounded_pixels) {
                    g_array_append_val(bounded_pixels, bounded_pixel);
                }
                count++;
            }
        }
    }
    if (bounded_pixels) {
        pixels = (CrimeRenderPixel *)g_array_free(
            g_steal_pointer(&bounded_pixels), false);
    }
    if (!crime_render_validate(pixels, count, bytes, transfer, &overlap) ||
        (transfer && overlap)) {
        return crime_transfer_fail(s, offset,
                                   "primitive memory validation failed");
    }
    if (sz_active && !crime_render_sz_aliases(pixels, count, bytes)) {
        return crime_transfer_fail(s, offset, "SZ memory validation failed");
    }
    /* MMIO holds the BQL, keeping prevalidated RAM mappings stable. */
    result = native_gl || sz_active ?
        crime_render_execute_plan(s, offset, pixels, count, bytes,
                                   native_gl ? &output : NULL, p,
                                   operation, sz_active) :
        crime_render_execute(s, offset, pixels, count, bytes, copy,
                              operation, true);
    if (result == MEMTX_OK) {
        for (unsigned i = 0; i < words; i++) {
            s->render.parameter[index + i] = p[index + i];
        }
        if (suppressed) {
            crime_note(s, CRIME_NOTE_FRAGMENTS_SUPPRESSED,
                       geometry.opcode == 0 ? 0 : geometry.opcode == 1 ? 1 :
                       triangle ? 2 : 3, suppressed, 0);
        }
    }
    return result;
}

static void crime_render_record_tile(uint64_t *bases, bool *seen,
                                      unsigned index, uint64_t identity,
                                      unsigned x, unsigned y, bool *unique)
{
    uint64_t base = identity - (y % 128) * 512 - x % 512;

    if (!seen[index]) {
        for (unsigned i = 0; i < 256; i++) {
            if (seen[i] && bases[i] == base) {
                *unique = false;
            }
        }
        seen[index] = true;
        bases[index] = base;
    } else if (bases[index] != base) {
        *unique = false;
    }
}

static MemTxResult crime_tiled_commit(CrimeEngine *s, hwaddr offset,
                                       const uint32_t *p)
{
    unsigned mode = p[0], source_bank = (mode >> 5) & 7;
    unsigned destination_bank = (mode >> 2) & 7;
    bool copy = mode & 0x800, stipple = mode & 0x400;
    bool overlap, unique = true;
    unsigned depth = (mode >> 8) & 3, pixel_bytes = 1U << depth;
    int dy = p[9] == 1 ? 1 : -1;
    int dx0 = p[6] >> 16, dx1 = p[7] >> 16;
    int dy0 = p[6] & 0xffff, dy1 = p[7] & 0xffff;
    int sx0 = p[4] >> 16, sx1 = p[5] >> 16;
    int sy0 = p[4] & 0xffff, sy1 = p[5] & 0xffff;
    unsigned width, height, count = 0, enabled = 0;
    uint64_t bases[256] = { 0 };
    bool seen[256] = { false };
    g_autofree CrimeRenderPixel *pixels = NULL;

    if ((mode & ~0xfffU) || depth == 3 || destination_bank >= 3 ||
        (copy && (source_bank >= 3 || depth || stipple)) ||
        (!copy && (depth != 2 || stipple) &&
         (dx0 % pixel_bytes || (dx1 + 1) % pixel_bytes)) ||
        (p[9] != 1 && (!copy || p[9] != UINT32_MAX)) ||
        (copy && p[8] != p[9]) ||
        dx0 >= 8192 || dx1 >= 8192 || dy0 >= 2048 || dy1 >= 2048 ||
        dx1 < dx0 || (dy1 - dy0) * dy < 0) {
        return crime_transfer_fail(s, offset, "unsupported tiled transfer");
    }
    width = dx1 - dx0 + 1;
    height = abs(dy1 - dy0) + 1;
    if (copy &&
        (sx0 >= 8192 || sx1 >= 8192 || sy0 >= 2048 || sy1 >= 2048 ||
         sx1 < sx0 || (sy1 - sy0) * dy < 0 ||
         sx1 - sx0 + 1 != width || abs(sy1 - sy0) + 1 != height)) {
        return crime_transfer_fail(s, offset, "invalid tiled source bounds");
    }
    pixels = g_new(CrimeRenderPixel, width * height);
    for (unsigned row = 0; row < height; row++) {
        unsigned y = dy0 + dy * (int)row;
        unsigned sy = sy0 + dy * (int)row;

        for (unsigned col = 0; col < width; col++) {
            unsigned x = dx0 + col, sx = sx0 + col;
            CrimeRenderPixel *pixel = &pixels[count++];

            pixel->mask = 0xff;
            pixel->color = (p[3] >> (8 * (3 - (x & 3)))) & 0xff;
            if (crime_framebuffer_translate(s, destination_bank, x, y, 1,
                                            &pixel->destination,
                                            &pixel->destination_id) !=
                CRIME_RENDER_MAPPED ||
                (copy &&
                 crime_framebuffer_translate(s, source_bank, sx, sy, 1,
                                             &pixel->source,
                                             &pixel->source_id) !=
                 CRIME_RENDER_MAPPED)) {
                return crime_transfer_fail(s, offset, "invalid tiled mapping");
            }
            if (copy && source_bank == destination_bank) {
                crime_render_record_tile(bases, seen, (y / 128) * 16 + x / 512,
                                           pixel->destination_id,
                                           x, y, &unique);
                crime_render_record_tile(bases, seen,
                                           (sy / 128) * 16 + sx / 512,
                                           pixel->source_id, sx, sy, &unique);
            }
        }
    }
    if (!crime_render_validate(pixels, count, 1, copy, &overlap) ||
        (overlap && (source_bank != destination_bank ||
                     sx0 != dx0 || sx1 != dx1 || !unique))) {
        return crime_transfer_fail(s, offset,
                                   "unsupported tiled alias or overlap");
    }
    if ((mode & 1) || (copy && (mode & 2))) {
        crime_healthy_memory_notice(s);
    }
    /* A disabled byte still participates in full-rectangle preflight. */
    for (unsigned i = 0; i < count; i++) {
        unsigned x = dx0 + i % width;

        unsigned bit = ((x - (dx0 & ~31U)) / pixel_bytes) & 31;

        if ((p[1] & (0x80000000U >> (x & 31))) &&
            (!stipple || (p[2] & (0x80000000U >> bit)))) {
            pixels[enabled++] = pixels[i];
        }
    }
    return crime_render_execute(s, offset, pixels, enabled, 1, copy, 3, false);
}

static uint64_t *crime_render_translation_word(CrimeEngine *s,
                                                 hwaddr offset)
{
    if (offset < 0x1001000 || offset >= 0x1001800) {
        return NULL;
    }
    if (offset < 0x1001600) {
        return &s->render.tlb[(offset - 0x1001000) / 8];
    }
    if (offset < 0x10016e0) {
        return &s->render.texture[(offset - 0x1001600) / 8];
    }
    if (offset < CRIME_LINEAR_TLB) {
        return &s->transfer.clip[(offset - CRIME_CLIP_TLB) / 8];
    }
    return &s->transfer.tlb[(offset - CRIME_LINEAR_TLB) / 8];
}

static MemTxResult crime_render_state_read(CrimeEngine *s, hwaddr offset,
                                            uint64_t *value, unsigned size)
{
    const CrimeRenderRegister *reg;
    uint64_t *word = crime_render_translation_word(s, offset);

    if (word && size == 8 && !(offset & 7)) {
        *value = *word;
        return MEMTX_OK;
    }
    reg = crime_render_register(offset - 0x1002000);
    if (reg && reg->readable && size == reg->size) {
        *value = s->render.parameter[reg->offset / 4];
        return MEMTX_OK;
    }
    return crime_transfer_fail(s, offset, "invalid renderer state read");
}

static MemTxResult crime_render_state_write(CrimeEngine *s, hwaddr offset,
                                             uint64_t value, unsigned size)
{
    const CrimeRenderRegister *reg;
    uint64_t *word = crime_render_translation_word(s, offset);

    if (word && size == 8 && !(offset & 7)) {
        *word = value;
        return MEMTX_OK;
    }
    reg = crime_render_register(offset - 0x1002000);
    if (reg && size == reg->size) {
        s->render.parameter[reg->offset / 4] = value;
        return MEMTX_OK;
    }
    if (reg && reg->size == 4 && size == 8 && !(offset & 7)) {
        unsigned index = reg->offset / 4;

        /* Selected big-endian transport policy, not silicon lane behavior. */
        switch (reg->offset) {
        case 0x000: case 0x008: case 0x010: case 0x018:
        case 0x050: case 0x058: case 0x060: case 0x078:
        case 0x0d0: case 0x0d8: case 0x1b0: case 0x1b8:
            s->render.parameter[index] = value >> 32;
            return MEMTX_OK;
        case 0x070:
        case 0x080: case 0x088: case 0x090:
        case 0x0e0: case 0x0e8: case 0x0f0: case 0x0f8:
        case 0x100: case 0x108: case 0x190:
        case 0x0a8:
        case 0x0c0: {
            const CrimeRenderRegister *second =
                crime_render_register(reg->offset + 4);

            if (!second || second->size != 4) {
                break;
            }
            /* Validate both members before publishing either logical word. */
            s->render.parameter[index] = value >> 32;
            s->render.parameter[second->offset / 4] = (uint32_t)value;
            return MEMTX_OK;
        }
        default:
            break;
        }
    }
    return crime_transfer_fail(s, offset, "invalid renderer state write");
}

static bool crime_renderer_must_stop(hwaddr offset, unsigned size, bool write)
{
    offset -= 0x1000000;
    /* Bad setup must stop before a later command can use stale state. */
    return crime_renderer_touches(offset, size, 0x16e0, 0x20) ||
           crime_renderer_touches(offset, size, 0x1ee0, 0x20) ||
           crime_renderer_touches(offset, size, 0x1700, 0x100) ||
           crime_renderer_touches(offset, size, 0x2800, 0x800) ||
           crime_renderer_touches(offset, size, 0x3000, 0x80) ||
           crime_renderer_touches(offset, size, 0x3800, 0x800) ||
           crime_renderer_touches(offset, size, 0x4000, 0x1000) ||
           (write &&
            (crime_renderer_touches(offset, size, 0x400, 4) ||
             crime_renderer_touches(offset, size, 0x21f0, 4) ||
             crime_renderer_touches(offset, size, 0x21f8, 4)));
}

static MemTxResult crime_renderer_unsupported(CrimeEngine *s, hwaddr offset,
                                              unsigned size, bool write,
                                              uint64_t value)
{
    if (s->legacy_software && s->functional &&
        offset >= 0x1000000 && offset + size <= 0x1005000 &&
        (!crime_renderer_must_stop(offset, size, write) ||
         (!write && offset == CRIME_TRANSFER + 0x70 && size == 4))) {
        if (write) {
            crime_note(s, CRIME_NOTE_RENDERER_WRITE_UNSUPPORTED, offset, size,
                       value);
        } else {
            crime_note(s, CRIME_NOTE_RENDERER_READ_UNSUPPORTED, offset, size,
                       0);
        }
        return MEMTX_ERROR;
    }
    if (write) {
        crime_note(s, CRIME_NOTE_RENDERER_WRITE_REJECTED, offset, size,
                   value);
    }
    return crime_transfer_fail(s, offset, write ?
                               "unsupported transfer register write" :
                               "unsupported transfer register read");
}

static MemTxResult crime_ifb_access(CrimeEngine *s, hwaddr offset,
                                    uint64_t *value, unsigned size, bool write)
{
    uint64_t *word;
    unsigned index;

    if ((size != 4 && size != 8) || (offset & (size - 1)) ||
        offset < 0x1000000 || offset + size > 0x1000400) {
        return crime_renderer_unsupported(s, offset, size, write,
                                           write ? *value : 0);
    }
    index = (offset - 0x1000000) / 8;
    word = index < 64 ? &s->render.ifb_data[index] :
                        &s->render.ifb_address[index - 64];
    if (write) {
        if (size == 8) {
            *word = *value;
        } else {
            unsigned shift = offset & 4 ? 0 : 32;
            uint64_t mask = (uint64_t)UINT32_MAX << shift;

            *word = (*word & ~mask) | ((uint64_t)(uint32_t)*value << shift);
        }
    } else {
        *value = size == 8 ? *word :
                 offset & 4 ? (uint32_t)*word : *word >> 32;
    }
    return MEMTX_OK;
}

static void crime_ifb_record(CrimeEngine *s, hwaddr offset,
                             uint64_t value, unsigned size)
{
    unsigned head = s->render.ifb_head;
    unsigned width = size == 8 ? 3 : offset & 4 ? 1 : 2;
    uint32_t header = ((offset & 0x7f8) >> 3) |
                      (((offset >> 12) & 7) << 8) | (width << 11) |
                      (!!(offset & 0x800) << 13);

    g_assert(size == 4 || size == 8);
    s->render.ifb_data[head] = size == 8 ? value :
        (uint64_t)(uint32_t)value << (offset & 4 ? 0 : 32);
    s->render.ifb_address[head] = (uint64_t)header << 32;
    s->render.ifb_head = (head + 1) & 63;
}

static MemTxResult crime_transfer_read(CrimeEngine *s, hwaddr offset,
                                       uint64_t *value, unsigned size)
{
    unsigned index;

    if (s->legacy_software &&
        crime_renderer_touches(offset, size, 0x1000000, 0x400)) {
        return crime_ifb_access(s, offset, value, size, false);
    }
    if (s->legacy_software && offset == 0x1000400 && size == 4) {
        crime_note(s, CRIME_NOTE_IFB_DIAGNOSTIC_READ, offset, size, 0);
        *value = 0;
        return MEMTX_OK;
    }
    if (s->legacy_software && crime_render_state_access(offset, size)) {
        return crime_render_state_read(s, offset, value, size);
    }
    if (offset >= CRIME_LINEAR_TLB && offset < CRIME_LINEAR_TLB + 256 &&
        size == 8 && !(offset & 7)) {
        *value = s->transfer.tlb[(offset - CRIME_LINEAR_TLB) / 8];
        return MEMTX_OK;
    }
    if (offset == CRIME_RENDER_STATUS && size == 4) {
        unsigned head = s->legacy_software ? s->render.ifb_head : 0;

        *value = CRIME_EMPTY_RENDER_STATUS | head | (head << 6) | (head << 12);
        return MEMTX_OK;
    }
    if (offset >= CRIME_TRANSFER && offset < CRIME_TRANSFER + 0x50 &&
        size == 4 &&
        crime_transfer_parameter(offset - CRIME_TRANSFER, &index) &&
        index != 6 && index != 7) {
        *value = s->transfer.parameter[index];
        return MEMTX_OK;
    }
    return crime_renderer_unsupported(s, offset, size, false, 0);
}

static MemTxResult crime_transfer_write(CrimeEngine *s, hwaddr offset,
                                        uint64_t value, unsigned size)
{
    unsigned index;

    if (s->legacy_software &&
        crime_renderer_touches(offset, size, 0x1000000, 0x400)) {
        return crime_ifb_access(s, offset, &value, size, true);
    }
    if (s->legacy_software) {
        const CrimeRenderRegister *reg =
            crime_render_register(offset - 0x1002800);

        if (offset == 0x1000400 && size == 4) {
            crime_note(s, CRIME_NOTE_IFB_CONTROL_WRITE, offset, size, value);
            return MEMTX_OK;
        }
        if (offset == 0x1000408 && size == 4 && !value) {
            /*
             * Guest software writes zero here first when it initializes
             * the renderer and when it recovers from an error. Its role, a
             * renderer and interface-buffer reset or enable, is inferred;
             * with nothing ever queued there is nothing to discard, so it
             * is accepted without effect.
             */
            crime_note(s, CRIME_NOTE_ZERO_WRITE_NOOP, offset, 0, 0);
            return MEMTX_OK;
        }
        if (offset == CRIME_TRANSFER + 0x10 && size == 4) {
            s->transfer.parameter[2] = value;
            return MEMTX_OK;
        }
        if (offset == CRIME_RENDER_STATUS + 8 && size == 4) {
            crime_note(s, CRIME_NOTE_STATUS_BANK_WRITE, offset, size, value);
            return MEMTX_OK;
        }
        if (crime_render_state_access(offset, size)) {
            return crime_render_state_write(s, offset, value, size);
        }
        if (reg && reg->offset >= 0x080 && reg->offset <= 0x094 &&
            (size == 4 || (size == 8 && !(offset & 7)))) {
            const uint64_t *p = s->render.parameter;
            unsigned opcode = p[0x60 / 4] >> 24;
            unsigned source_bank = (p[0] >> 10) & 7;
            bool point = !opcode && (p[0x18 / 4] & 0x400000);
            bool upload = opcode == 3 &&
                (p[0x18 / 4] & 0x600000) == 0x600000 &&
                (source_bank == 4 || source_bank == 5);

            if (point || upload) {
                return crime_render_de_commit(s, offset, reg->offset / 4,
                                               value, size / 4, size);
            }
        }
        if (reg && (!reg->native_only ||
                    (reg->offset >= 0xe0 && reg->offset <= 0x10c) ||
                    (reg->offset >= 0x1c0 && reg->offset <= 0x1e8) ||
                    reg->offset == 0x190 || reg->offset == 0x194 ||
                    crime_render_texture_start(reg->offset))) {
            bool paired = size == 8 &&
                (reg->offset == 0x070 || reg->offset == 0x0a8 ||
                 reg->offset == 0x0c0 || reg->offset == 0x190);

            if (size == reg->size || paired) {
                return crime_render_de_commit(s, offset, reg->offset / 4,
                                               value, paired ? 2 : 1, size);
            }
        }
        if (size == 4) {
            if (offset == 0x10021f0 || offset == CRIME_TRANSFER + 0x70 ||
                ((!value) && (offset == 0x10021f8 ||
                              offset == CRIME_TRANSFER + 0x78))) {
                return MEMTX_OK;
            }
            if (offset == 0x10029f0) {
                return crime_render_de_commit(s, offset, 0, value, 0, size);
            }
            if (offset == CRIME_TRANSFER + 0x870) {
                return crime_transfer_commit(s, offset,
                                               CRIME_TRANSFER_PARAMETERS, 0);
            }
            if (offset == CRIME_TRANSFER + 0x810) {
                uint32_t mode = s->transfer.parameter[0];

                if ((mode & 0x800) || ((mode >> 2) & 7) >= 3) {
                    return crime_transfer_fail(s, offset,
                                               "stipple START requires tiled clear");
                }
                return crime_transfer_commit(s, offset, 2, value);
            }
            if (offset >= CRIME_TRANSFER + 0x800 &&
                offset < CRIME_TRANSFER + 0x850 &&
                crime_transfer_parameter(offset - CRIME_TRANSFER - 0x800,
                                           &index)) {
                return crime_transfer_commit(s, offset, index, value);
            }
        }
    }
    if (offset >= CRIME_LINEAR_TLB && offset < CRIME_LINEAR_TLB + 256 &&
        size == 8 && !(offset & 7)) {
        s->transfer.tlb[(offset - CRIME_LINEAR_TLB) / 8] = value;
        return MEMTX_OK;
    }
    if ((offset == CRIME_TRANSFER + 0x800 ||
         offset == CRIME_TRANSFER + 0x838) && size == 4) {
        index = (offset - CRIME_TRANSFER - 0x800) / 8;
        return crime_transfer_commit(s, offset, index, value);
    }
    if (offset >= CRIME_TRANSFER && offset < CRIME_TRANSFER + 0x50 &&
        size == 4 &&
        crime_transfer_parameter(offset - CRIME_TRANSFER, &index)) {
        s->transfer.parameter[index] = value;
        return MEMTX_OK;
    }
    return crime_renderer_unsupported(s, offset, size, true, value);
}

static void crime_engine_enter(CrimeEngine *s, const CrimeEngineHost *host,
                               CrimeRefusal *refusal)
{
    refusal->reason = NULL;
    s->host = host;
    s->refusal = refusal;
}

static void crime_engine_leave(CrimeEngine *s)
{
    s->host = NULL;
    s->refusal = NULL;
}

MemTxResult frozen_crime_engine_read(CrimeEngine *s,
                                     const CrimeEngineHost *host,
                                     hwaddr offset, uint64_t *value,
                                     unsigned size, CrimeRefusal *refusal)
{
    MemTxResult result;

    crime_engine_enter(s, host, refusal);
    result = crime_transfer_read(s, offset, value, size);
    crime_engine_leave(s);
    return result;
}

MemTxResult frozen_crime_engine_write(CrimeEngine *s,
                                      const CrimeEngineHost *host,
                                      hwaddr offset, uint64_t value,
                                      unsigned size, CrimeRefusal *refusal)
{
    MemTxResult result;

    crime_engine_enter(s, host, refusal);
    result = crime_transfer_write(s, offset, value, size);
    if (result == MEMTX_OK && s->legacy_software &&
        offset >= 0x1001000 && offset < 0x1004000) {
        crime_ifb_record(s, offset - 0x1000000, value, size);
    }
    crime_engine_leave(s);
    return result;
}

void frozen_crime_engine_reset(CrimeEngine *s)
{
    memset(&s->transfer, 0, sizeof(s->transfer));
    memset(&s->render, 0, sizeof(s->render));
    s->healthy_memory_reported = false;
    s->render_mode_reported = 0;
}
