/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI GBE 1.1 architectural display model. The functional-display option
 * selects the model's functional policy.
 * Pipeline phase, byte placement, FIFO reset and PLL validity are model
 * approximations.
 * The revision property selects only the CTRLSTAT revision field and the
 * color-map FIFO count encoding; revision 2's added registers and its
 * clock reference remain unsupported.
 */
#include "qemu/osdep.h"
#include "hw/core/resettable.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/irq.h"
#include "hw/display/sgi/gbe-regs.h"
#include "hw/display/sgi/gbe-scan.h"
#include "hw/display/sgi/scanout.h"
#include "hw/i2c/bitbang_i2c.h"
#include "hw/mips/sgi/crime.h"
#include "migration/blocker.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/bitops.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qom/object.h"
#include "system/dma.h"
#include "exec/target_page.h"
#include "qemu/bitmap.h"

#define TYPE_SGI_O2_GBE "sgi-o2-gbe"
OBJECT_DECLARE_SIMPLE_TYPE(SGIO2GBEState, SGI_O2_GBE)
enum { GBE_DMA_CRIME_15, GBE_DMA_LEGACY };

static const QEnumLookup dma_view_lookup = {
    .array = (const char *const[]) { "crime-1.5", "legacy-software" },
    .size = 2,
};

/*
 * QAPI enum names cannot contain the dot in the legacy "crime-1.5" value.
 * Advertise its string wire type while retaining the original enum lookup.
 */
static const QAPITypeInfo dma_view_type_info = {
    .name = "GBEDMAView",
    .masked_name = "str",
    .lookup = &dma_view_lookup,
};

#define FREEZE R_GBE_VT_XY_FREEZE_MASK
/* VC_0 to VC_8; the five VC_TILES words end at VC_8, which is write-only. */
#define VC_LAST \
    (A_GBE_VC_TILES + (GBE_VC_TILES_COUNT - 1) * GBE_VC_TILES_STRIDE)
#define VC_INDEX(a) (((a) - A_GBE_VC_0) / 4)
#define VC_WORDS (VC_INDEX(VC_LAST) + 1)
#define VC_2_MASK (R_GBE_VC_2_CS_BYPASS_MASK | R_GBE_VC_2_FULL_SCREEN_MASK | \
                   R_GBE_VC_2_AUTO_FIELD_MASK | \
                   R_GBE_VC_2_FLICKER_FILTER_MASK | \
                   R_GBE_VC_2_DMA_ENABLE_MASK)
#define VC_3_WRITE (R_GBE_VC_3_DESCR_PTR_MASK | R_GBE_VC_3_END_OF_FIELD_MASK | \
                    R_GBE_VC_3_FIELD_CORRUPT_MASK | \
                    R_GBE_VC_3_DESCR_DMA_ENABLE_MASK | \
                    R_GBE_VC_3_FIELD_SELECT_MASK)
/* Two 12-bit fields: every timing and video-capture pair register. */
#define FIELDS (R_GBE_VT_XY_Y_MASK | R_GBE_VT_XY_X_MASK)
#define GBE_RGB_MASK \
    (R_GBE_CMAP_R_MASK | R_GBE_CMAP_G_MASK | R_GBE_CMAP_B_MASK)
/* Also applied to the INHWCTRL words, whose undefined bits the model keeps. */
#define POINTER 0xffffffe1u
#define DID_MASK \
    (R_GBE_DID_CONTROL_DMA_ENABLE_MASK | R_GBE_DID_CONTROL_DID_BASE_MASK)
#define WID_MASK \
    (R_GBE_WID_BUF_MASK | R_GBE_WID_TYP_MASK | R_GBE_WID_CM_MASK | \
     R_GBE_WID_GM_MASK | R_GBE_WID_AUX_MASK)
#define VT_FLAGS_MASK \
    (R_GBE_VT_FLAGS_VERTICAL_INVERT_MASK | \
     R_GBE_VT_FLAGS_VERTICAL_FORCED_LOW_MASK | \
     R_GBE_VT_FLAGS_HORIZONTAL_INVERT_MASK | \
     R_GBE_VT_FLAGS_HORIZONTAL_FORCED_LOW_MASK | \
     R_GBE_VT_FLAGS_COMPOSITE_SYNC_HIGH_MASK | \
     R_GBE_VT_FLAGS_SYNC_LOW_MASK | R_GBE_VT_FLAGS_STEREO_FORCED_HIGH_MASK)
#define I2C_LINES (R_GBE_I2C_SDC_MASK | R_GBE_I2C_SDA_MASK)
#define CRS_CTL_MASK (R_GBE_CRS_CTL_ENABLE_MASK | R_GBE_CRS_CTL_CROSSHAIR_MASK)
#define PLL_STATUS \
    (R_GBE_DOTCLOCK_OUT_OF_LOCK_MASK | R_GBE_DOTCLOCK_OUT_OF_RANGE_MASK)
#define DOTCLOCK_WRITE \
    (R_GBE_DOTCLOCK_RUN_MASK | R_GBE_DOTCLOCK_P_MASK | \
     R_GBE_DOTCLOCK_N_MINUS_1_MASK | R_GBE_DOTCLOCK_M_MINUS_1_MASK)
#define SYSCLK_CONTROLS \
    (R_GBE_SYSCLK_TM_MASK | R_GBE_SYSCLK_VOLTAGE_GAIN_MASK | \
     R_GBE_SYSCLK_CURRENT_GAIN_MASK | R_GBE_SYSCLK_DIVIDER_MASK)
/* Aux pin i is the i-th data and output-enable pair, ten pairs in all. */
#define AUX_PINS MAKE_64BIT_MASK(R_GBE_CTRLSTAT_IO0_DATA_SHIFT, 20)
#define AUX_DATA(i) BIT(R_GBE_CTRLSTAT_IO0_DATA_SHIFT + 2 * (i))
#define AUX_OE_N(i) BIT(R_GBE_CTRLSTAT_IO0_OE_N_SHIFT + 2 * (i))
#define CTRLSTAT_WRITE \
    (R_GBE_CTRLSTAT_PCLK_SELECT_MASK | R_GBE_CTRLSTAT_CSYNC_POLARITY_MASK | \
     R_GBE_CTRLSTAT_HALF_PHASE_MASK | AUX_PINS)
/* One past the last word of each register block the model dispatches. */
#define VT_END (A_GBE_VC_START_XY + 4)
#define OVR_END (A_GBE_OVR_CONTROL + 4)
#define FRM_END (A_GBE_FRM_CONTROL + 4)
#define DID_END (A_GBE_DID_CONTROL + 4)
#define WID_END (A_GBE_WID + GBE_WID_COUNT * GBE_WID_STRIDE)
#define CMAP_END (A_GBE_CMAP + GBE_CMAP_COUNT * GBE_CMAP_STRIDE)
#define GMAP_END (A_GBE_GMAP + GBE_GMAP_COUNT * GBE_GMAP_STRIDE)
#define CRS_END (A_GBE_CRS_CM + GBE_CRS_CM_COUNT * GBE_CRS_CM_STRIDE)
#define GLY_END (A_GBE_CRS_GLY + GBE_CRS_GLY_COUNT * GBE_CRS_GLY_STRIDE)
#define TIMING_COUNT 10

/* SysBus IRQs 0..3 are one-shot CRIME cause events, not held levels. */
struct SGIO2GBEState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    MemoryRegion *ram;
    AddressSpace dma_as;
    SGIScanout scanout;
    SGICrimeState *crime;   /* found at the first blank; NULL if none */
    bool crime_resolved;
    bool functional;
    int dma_view;
    uint8_t revision;
    uint8_t model_config;
    uint64_t reference_hz, ttl_hz, differential_hz;
    uint32_t ctrl, dot, sysclk;
    uint32_t vc[VC_WORDS];
    bool field_loaded;      /* VC_3 written since the last captured field */
    /* What this frame started with, once software has rewritten any of it. */
    uint32_t latched_tiles[GBE_VC_TILES_COUNT];
    bool latched, latched_loaded, latched_select;
    bool cut_reported;      /* a cut field has been logged */
    uint32_t palette_pending;
    GBEScan scan;
    uint64_t frames, timer_ticks, rows_resolved, snapshots;
    int64_t last_ns;
    uint64_t fraction;
    QEMUTimer *timer;
    QEMUTimer *cursor_hide;   /* a disabled cursor tells a viewer at a frame */
    qemu_irq events[4], timing[TIMING_COUNT], aux_out[20];
    uint32_t aux_in;
    bool sense, frame_lock, frame_lock_pending, stereo;
    I2CBus *buses[2];
    bitbang_i2c_interface i2c[2];
    uint8_t i2c_latch[2];
    Error *i2c_blocker;
    /* False until a damage pass has run since reset, load or a RAM remap. */
    bool damage_valid;
    unsigned damage_gen;    /* counts invalidations, to catch one mid-pass */
    uint32_t test_intervene;    /* qtest: act as a vCPU access in a pass */
    GPtrArray *logged;      /* RAM regions with dirty logging on */
    MemoryListener topology;
};

static bool in_signal(SGIO2GBEState *s, unsigned index, unsigned p,
                      unsigned period)
{
    uint32_t reg = s->scan.vt[index];
    unsigned n = gbe_interval(&s->scan, index, gbe_hi(reg), gbe_lo(reg),
                              period);
    return n && gbe_distance(p, gbe_hi(reg), period) < n;
}

/* The offset in the linked RAM of a bus range, if it lies wholly inside. */
static bool dma_offset(SGIO2GBEState *s, uint64_t addr, uint64_t len,
                       uint64_t *offset)
{
    /* IRIX lists one tile as 0x1005, 0x5005 or 0xd005; legacy takes all. */
    uint64_t base = s->dma_view == GBE_DMA_LEGACY ? addr & 0xc0000000 :
                                                    0x40000000;
    uint64_t limit = base + 0x40000000;
    uint64_t size = s->ram ? memory_region_size(s->ram) : 0;

    if (!len || addr > UINT32_MAX || len > (1ULL << 32) - addr ||
        addr < base || addr + len > limit) {
        return false;
    }
    *offset = addr - base;
    return *offset <= size && len <= size - *offset;
}

static bool dma_read(void *opaque, uint64_t addr, void *buf, size_t len)
{
    SGIO2GBEState *s = opaque;
    uint64_t offset;

    if (!dma_offset(s, addr, len, &offset) ||
        dma_memory_read(&s->dma_as, offset, buf, len,
                        MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
        goto invalid;
    }
    return true;

invalid:
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-o2-gbe: DMA outside linked RAM at 0x%" PRIx64
                  " (%zu bytes)\n", addr, len);
    return false;
}

/* Fetch a plane's tile list; true if it differs from the one it replaces. */
static bool fetch_list(SGIO2GBEState *s, unsigned plane)
{
    uint32_t shape = plane ? s->scan.ovr[0] : s->scan.frm[0];
    uint32_t control = plane ? s->scan.ovr[1] : s->scan.frm[2];
    unsigned rhs = shape & 31, whole = (shape >> 5) & 255;
    unsigned height = s->scan.frm[1] >> 16;
    uint32_t addr = control & ~31u;
    unsigned count = (whole + !!rhs) * DIV_ROUND_UP(height, 128);
    uint8_t bytes[GBE_LIST_ENTRIES * 2];
    unsigned old = s->scan.list_count[plane];
    bool changed = old != 0;

    s->scan.list_count[plane] = 0;
    s->scan.plane_fault[plane] = false;
    if (gbe_plane_held(&s->scan, plane) || !(control & 1)) {
        return changed;
    }
    if (rhs > 15 || !(whole || rhs) || !height ||
        (!plane && ((shape >> 13) & 3) == 3) ||
        count > GBE_LIST_ENTRIES || (addr & 8191) + count * 2 > 8192) {
        gbe_unsupported("plane geometry or descriptor extent");
        s->scan.plane_fault[plane] = true;
        return changed;
    }
    if (!dma_read(s, addr, bytes, count * 2)) {
        s->scan.plane_fault[plane] = true;
        return changed;
    }
    changed = old != count;
    for (unsigned i = 0; i < count; i++) {
        uint16_t entry = lduw_be_p(bytes + i * 2);

        changed |= s->scan.lists[plane][i] != entry;
        s->scan.lists[plane][i] = entry;
    }
    s->scan.list_count[plane] = count;
    return changed;
}

#define GBE_TILE 0x10000u

/* The part of one RAM region that holds tiles, and its snapshot. */
typedef struct GBESpan {
    MemoryRegion *mr;
    hwaddr lo, hi;
    DirtyBitmapSnapshot *snap;
} GBESpan;

typedef struct GBETile {
    int span;               /* -1 for an empty list entry */
    hwaddr at;
} GBETile;

typedef struct GBEDirty {
    GArray *spans;
    bool fresh;     /* logging was switched on, so earlier writes are unknown */
} GBEDirty;

static void log_unsupported(void *opaque, const char *what)
{
    gbe_unsupported(what);
}

static void damage_invalidate(SGIO2GBEState *s)
{
    s->damage_valid = false;
    s->damage_gen++;
}

/* A bank register can move RAM under the tiles with no write to it. */
static void topology_commit(MemoryListener *l)
{
    damage_invalidate(container_of(l, SGIO2GBEState, topology));
}

static void vertical_blank(SGIO2GBEState *s);
static uint64_t clock_rate(SGIO2GBEState *s, uint64_t *den);
static void write_reg(void *opaque, hwaddr addr, uint64_t value, unsigned size);

/* qtest: what a vCPU access does while a snapshot waits without the BQL. */
static void pass_intervene(SGIO2GBEState *s)
{
    uint32_t mode = s->test_intervene;

    s->test_intervene = 0;
    if (mode == 1) {
        topology_commit(&s->topology);
    } else if (mode == 2) {
        /* A longer list, fetched by the real blank a register access runs. */
        s->scan.frm[0] = (s->scan.frm[0] & ~(255u << 5)) | 200u << 5;
        vertical_blank(s);
    } else if (mode == 3) {
        /* Timing rewritten to a zero line count, as a mode change does. */
        write_reg(s, A_GBE_VT_XY + 14 * 4, 0, 4);
        write_reg(s, A_GBE_VT_XY + 4, gbe_lo(s->scan.vt[1]), 4);
    }
}

/* Find the 64 KiB at bus address addr; false unless it is all RAM. */
static bool tile_find(SGIO2GBEState *s, GBEDirty *g, uint64_t addr,
                      GBETile *tile)
{
    MemoryRegionSection sec;
    uint64_t off;
    bool ok = false;

    if (!dma_offset(s, addr, GBE_TILE, &off)) {
        return false;
    }
    sec = memory_region_find(s->ram, off, GBE_TILE);
    if (sec.mr && memory_region_is_ram(sec.mr) &&
        int128_get64(sec.size) == GBE_TILE) {
        GBESpan *span = NULL;
        unsigned i;

        for (i = 0; i < g->spans->len && !span; i++) {
            GBESpan *each = &g_array_index(g->spans, GBESpan, i);

            span = each->mr == sec.mr ? each : NULL;
        }
        if (!span) {
            GBESpan new = { .mr = sec.mr, .lo = sec.offset_within_region };

            memory_region_ref(sec.mr);
            g_array_append_val(g->spans, new);
            span = &g_array_index(g->spans, GBESpan, i++);
        }
        if (!g_ptr_array_find(s->logged, sec.mr, NULL)) {
            memory_region_ref(sec.mr);
            memory_region_set_log(sec.mr, true, DIRTY_MEMORY_VGA);
            g_ptr_array_add(s->logged, sec.mr);
            g->fresh = true;
        }
        tile->span = i - 1;
        tile->at = sec.offset_within_region;
        span->lo = MIN(span->lo, tile->at);
        span->hi = MAX(span->hi, tile->at + GBE_TILE);
        ok = true;
    }
    if (sec.mr) {
        memory_region_unref(sec.mr);
    }
    return ok;
}

/*
 * One snapshot a region, since each can wait for the vCPU. Whole bitmap words,
 * so no bit is cleared without its TLB reset.
 */
static void snapshot_spans(SGIO2GBEState *s, GBEDirty *g)
{
    uint64_t word = qemu_target_page_size() * BITS_PER_LONG;

    for (unsigned i = 0; i < g->spans->len; i++) {
        GBESpan *span = &g_array_index(g->spans, GBESpan, i);
        ram_addr_t base = memory_region_get_ram_addr(span->mr);
        ram_addr_t lo = QEMU_ALIGN_DOWN(base + span->lo, word);
        ram_addr_t hi = QEMU_ALIGN_UP(base + span->hi, word);

        lo = MAX(lo, base);
        hi = MIN(hi, base + memory_region_size(span->mr));
        span->snap = memory_region_snapshot_and_clear_dirty(
            span->mr, lo - base, hi - lo, DIRTY_MEMORY_VGA);
        s->snapshots++;
    }
}

/* The 4 KiB pages of a tile written since the last pass. */
static uint16_t tile_pages(GBEDirty *g, const GBETile *tile)
{
    uint16_t pages = 0;

    if (tile->span >= 0) {
        GBESpan *span = &g_array_index(g->spans, GBESpan, tile->span);

        for (unsigned pg = 0; pg < GBE_TILE / 4096; pg++) {
            if (memory_region_snapshot_get_dirty(
                    span->mr, span->snap, tile->at + pg * 4096, 4096)) {
                pages |= 1u << pg;
            }
        }
    }
    return pages;
}

/*
 * Mark the rows that read a written page; false if a plane's shape is one the
 * resolver rejects.
 */
static bool damage_rows(GBEScan *sc, unsigned h, uint16_t *const pages[2],
                        const unsigned count[2], unsigned long *rows)
{
    unsigned xp = gbe_lo(sc->vt[1]), yp = gbe_hi(sc->vt[1]);
    unsigned producer, ph;

    if (gbe_hi(sc->vt[13]) > xp || gbe_lo(sc->vt[13]) > xp ||
        gbe_hi(sc->vt[14]) > yp || gbe_lo(sc->vt[14]) > yp) {
        return false;
    }
    producer = gbe_interval(sc, 13, gbe_hi(sc->vt[13]), gbe_lo(sc->vt[13]), xp);
    ph = gbe_interval(sc, 14, gbe_hi(sc->vt[14]), gbe_lo(sc->vt[14]), yp);
    producer = producer && producer + 2 <= xp ? producer + 2 : 0;
    for (unsigned p = 0; p < 2 && producer >= 3; p++) {
        uint32_t shape = p ? sc->ovr[0] : sc->frm[0];
        unsigned depth = p ? 0 : (shape >> 13) & 3;
        uint64_t width = (((shape >> 5) & 255) * 512 + (shape & 31) * 32) >>
                         depth;
        uint64_t tiles = ((shape >> 5) & 255) + !!(shape & 31);
        uint64_t height = sc->frm[1] >> 16;

        if (gbe_plane_held(sc, p) || !((p ? sc->ovr[1] : sc->frm[2]) & 1) ||
            !count[p]) {
            continue;
        }
        if (!width || depth == 3) {
            return false;
        }
        for (unsigned y = 0; y < h; y++) {
            unsigned py = gbe_distance((gbe_lo(sc->vt[16]) + y) % yp,
                                       gbe_hi(sc->vt[14]), yp);
            uint64_t first = (uint64_t)py * producer;
            uint64_t last = first + producer - 1;

            for (uint64_t l = first / width;
                 py < ph && l <= last / width; l++) {
                uint64_t x0 = l == first / width ? first % width : 0;
                uint64_t x1 = l == last / width ? last % width : width - 1;

                if (l >= height) {
                    return false;
                }
                for (uint64_t c = x0 >> (9 - depth); c <= x1 >> (9 - depth);
                     c++) {
                    uint64_t idx = l / 128 * tiles + c;

                    if (idx >= count[p]) {
                        return false;
                    }
                    if ((pages[p][idx] >> (l % 128 / 8)) & 1) {
                        set_bit(y, rows);
                    }
                }
            }
        }
    }
    return true;
}

/*
 * Mark only the rows whose RAM changed since the last pass, or all when that
 * cannot be told; nothing to do while every row is still marked.
 */
static void damage_pass(SGIO2GBEState *s, bool full)
{
    SGIScanout *so = &s->scanout;
    GBEScan *sc = &s->scan;
    unsigned count[2] = { sc->list_count[0], sc->list_count[1] };
    unsigned h = so->mode.height, n = count[0] + count[1];
    unsigned gen = s->damage_gen;
    unsigned xp = gbe_lo(sc->vt[1]), yp = gbe_hi(sc->vt[1]);
    GBEDirty g = { .spans = NULL };
    GBETile did = { .span = -1 };
    g_autofree GBETile *tiles = NULL;
    g_autofree uint16_t *pages = NULL;
    g_autofree unsigned long *rows = NULL;
    uint16_t *list[2];
    unsigned long y, end;

    if (!so->frame || !h || bitmap_full(so->dirty, h)) {
        return;
    }
    g.spans = g_array_new(false, true, sizeof(GBESpan));
    tiles = g_new0(GBETile, n + 1);
    pages = g_new0(uint16_t, n + 1);
    for (unsigned i = 0; i < n; i++) {
        tiles[i].span = -1;
    }
    list[0] = pages;
    list[1] = pages + count[0];
    full |= !s->damage_valid || !xp || !yp ||
            sc->plane_fault[0] || sc->plane_fault[1] || sc->did_fault;
    for (unsigned p = 0; p < 2; p++) {
        if (gbe_plane_held(sc, p) || !((p ? sc->ovr[1] : sc->frm[2]) & 1)) {
            continue;
        }
        for (unsigned i = 0; i < count[p]; i++) {
            if (sc->lists[p][i] &&
                !tile_find(s, &g, (uint64_t)sc->lists[p][i] << 16,
                           &tiles[p * count[0] + i])) {
                full = true;
            }
        }
    }
    if (sc->fetched_did & R_GBE_DID_CONTROL_DMA_ENABLE_MASK) {
        uint64_t base = sc->fetched_did & R_GBE_DID_CONTROL_DID_BASE_MASK;

        full |= !tile_find(s, &g, base << 16, &did);
    }
    if (s->test_intervene) {
        pass_intervene(s);
    }
    snapshot_spans(s, &g);
    for (unsigned i = 0; i < n; i++) {
        pages[i] = tile_pages(&g, &tiles[i]);
    }
    full |= tile_pages(&g, &did) != 0;
    /* An invalidation while the snapshots waited leaves this pass stale. */
    if (s->damage_gen == gen) {
        s->damage_valid = true;
    } else {
        full = true;
    }
    full |= g.fresh;
    if (!full) {
        rows = bitmap_new(h);
        full = !damage_rows(sc, h, list, count, rows);
    }
    for (unsigned i = 0; i < g.spans->len; i++) {
        GBESpan *span = &g_array_index(g.spans, GBESpan, i);

        g_free(span->snap);
        memory_region_unref(span->mr);
    }
    g_array_free(g.spans, true);
    if (full) {
        sgi_scanout_invalidate_all(so);
        return;
    }
    for (y = find_first_bit(rows, h); y < h; y = find_next_bit(rows, h, end)) {
        end = find_next_zero_bit(rows, h, y);
        sgi_scanout_invalidate(so, y, end - y);
    }
}

/*
 * Move VC_3 to the field being captured: the one last written, and with
 * automatic advance the other one for each field after it.
 */
static unsigned capture_sequence(SGIO2GBEState *s, uint64_t fields,
                                 bool loaded, bool select)
{
    uint32_t *status = &s->vc[VC_INDEX(A_GBE_VC_3)];
    bool advance = s->vc[VC_INDEX(A_GBE_VC_2)] & R_GBE_VC_2_AUTO_FIELD_MASK;
    unsigned field = !!(*status & R_GBE_VC_3_CURRENT_FIELD_MASK);

    if (loaded || !advance) {
        field = select;
        fields--;
    }
    field ^= advance && (fields & 1);
    *status = (*status & ~R_GBE_VC_3_CURRENT_FIELD_MASK) |
              (field ? R_GBE_VC_3_CURRENT_FIELD_MASK : 0);
    return field;
}

/* The capture filters' taps, centred; past the screen's edge it repeats. */
typedef struct {
    unsigned n;
    uint8_t w[5];
} CaptureTaps;

static const CaptureTaps capture_point = { 1, { 1 } };
static const CaptureTaps capture_half = { 3, { 1, 2, 1 } };
/* The reduction and the flicker filter together, down a field. */
static const CaptureTaps capture_wide = { 5, { 1, 2, 2, 2, 1 } };

static unsigned capture_tap(int centre, const CaptureTaps *t, unsigned i,
                            unsigned limit)
{
    return MIN(MAX(centre + (int)i - (int)t->n / 2, 0), (int)limit - 1);
}

/* Add one screen row, filtered to every step-th column, to the field line. */
static void capture_sum(uint32_t (*sum)[3], unsigned columns,
                        const uint32_t *row, unsigned width, unsigned left,
                        unsigned step, const CaptureTaps *h, unsigned weight)
{
    for (unsigned x = 0; x < columns; x++) {
        for (unsigned i = 0; i < h->n; i++) {
            uint32_t rgb = row[capture_tap(left + step * x, h, i, width)];

            for (unsigned c = 0; c < 3; c++) {
                sum[x][c] += weight * h->w[i] * extract32(rgb, 16 - 8 * c, 8);
            }
        }
    }
}

static unsigned capture_weight(const CaptureTaps *t)
{
    unsigned total = 0;

    for (unsigned i = 0; i < t->n; i++) {
        total += t->w[i];
    }
    return total;
}

/* Whether the beam has passed the first captured line of this frame. */
static bool capture_started(SGIO2GBEState *s)
{
    unsigned yp = gbe_hi(s->scan.vt[1]), blank, first;

    if (!yp) {
        return false;
    }
    blank = gbe_hi(s->scan.vt[4]) % yp;
    first = gbe_lo(s->scan.vt[16]) + gbe_lo(s->vc[VC_INDEX(A_GBE_VC_1)]);
    return (gbe_hi(s->scan.vt[0]) + yp - blank) % yp >=
           (first + yp - blank) % yp;
}

/* Hold the field bit and tile words that a write is about to replace. */
static void capture_latch(SGIO2GBEState *s)
{
    if (s->latched ||
        !(s->vc[VC_INDEX(A_GBE_VC_2)] & R_GBE_VC_2_DMA_ENABLE_MASK) ||
        !capture_started(s)) {
        return;
    }
    memcpy(s->latched_tiles, &s->vc[VC_INDEX(A_GBE_VC_TILES)],
           sizeof(s->latched_tiles));
    s->latched_loaded = s->field_loaded;
    s->latched_select = s->vc[VC_INDEX(A_GBE_VC_3)] &
                        R_GBE_VC_3_FIELD_SELECT_MASK;
    s->field_loaded = false;
    s->latched = true;
}

/* The latched field will not be written; a load it held is still due. */
static void capture_unlatch(SGIO2GBEState *s)
{
    if (s->latched) {
        s->field_loaded |= s->latched_loaded;
        s->latched = false;
    }
}

/* VC_4 to VC_8 name the field's ten tiles, two to a word, earlier one high. */
static bool capture_write(SGIO2GBEState *s, const uint32_t *tiles,
                          const uint8_t *buf, size_t len, size_t at)
{
    size_t room = 2 * GBE_VC_TILES_COUNT * GBE_TILE;

    /* What hardware does past the tenth tile is unknown: write no more. */
    if (at + len > room) {
        if (!s->cut_reported) {
            qemu_log_mask(LOG_UNIMP, "sgi-o2-gbe: capture field cut at ten "
                          "tiles\n");
            s->cut_reported = true;
        }
        len = at < room ? room - at : 0;
    }
    while (len) {
        unsigned n = at / GBE_TILE;
        size_t part = MIN(len, GBE_TILE - at % GBE_TILE);
        uint64_t addr, offset;

        addr = (uint64_t)extract32(tiles[n / 2], n & 1 ? 0 : 16, 16) << 16;
        /* A zero entry is no tile, not the start of memory. */
        if (!addr || !dma_offset(s, addr, GBE_TILE, &offset) ||
            dma_memory_write(&s->dma_as, offset + at % GBE_TILE, buf, part,
                             MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-o2-gbe: capture tile %u "
                          "outside linked RAM at 0x%" PRIx64 "\n", n + 1, addr);
            return false;
        }
        buf += part;
        at += part;
        len -= part;
    }
    return true;
}

/*
 * One line as captured: 1:5:5:5 with the colour conversion bypassed, else
 * bytes V, Y, U, A, full-range Rec 601. Returns the bytes written.
 */
static size_t capture_line(const uint32_t *rgb, unsigned width, bool bypass,
                           uint8_t *out)
{
    for (unsigned x = 0; x < width; x++) {
        int r = extract32(rgb[x], 16, 8);
        int g = extract32(rgb[x], 8, 8);
        int b = extract32(rgb[x], 0, 8);

        if (bypass) {
            stw_be_p(out + x * 2, r >> 3 << 10 | g >> 3 << 5 | b >> 3);
        } else {
            /* 16.16 fixed point; 128.0 rounds the chroma centre, 127.5. */
            out[x * 4] = (32768 * r - 27439 * g - 5329 * b +
                          (128 << 16)) >> 16;
            out[x * 4 + 1] = (19595 * r + 38470 * g + 7471 * b + 32768) >> 16;
            out[x * 4 + 2] = (-11058 * r - 21710 * g + 32768 * b +
                              (128 << 16)) >> 16;
            out[x * 4 + 3] = 0;
        }
    }
    return width * (bypass ? 2 : 4);
}

/*
 * Write the field of the frame that has just been scanned out. The video
 * driver polls VC_3 from the retrace interrupt, so there is no other one.
 */
static void capture_field(SGIO2GBEState *s)
{
    uint32_t control = s->vc[VC_INDEX(A_GBE_VC_2)];
    uint32_t *status = &s->vc[VC_INDEX(A_GBE_VC_3)];
    unsigned left = gbe_lo(s->vc[VC_INDEX(A_GBE_VC_0)]);
    unsigned right = gbe_hi(s->vc[VC_INDEX(A_GBE_VC_0)]);
    unsigned top = gbe_lo(s->vc[VC_INDEX(A_GBE_VC_1)]);
    unsigned bottom = gbe_hi(s->vc[VC_INDEX(A_GBE_VC_1)]);
    unsigned width = s->scanout.mode.width, columns, lines, field;
    const uint32_t *tiles = &s->vc[VC_INDEX(A_GBE_VC_TILES)];
    bool loaded = s->field_loaded;
    bool select = *status & R_GBE_VC_3_FIELD_SELECT_MASK;
    g_autofree uint32_t *row = NULL;
    g_autofree uint32_t *filtered = NULL;
    g_autofree uint32_t (*sum)[3] = NULL;
    g_autofree uint8_t *out = NULL;
    unsigned step = control & R_GBE_VC_2_FULL_SCREEN_MASK ? 2 : 1;
    const CaptureTaps *h = step == 2 ? &capture_half : &capture_point;
    const CaptureTaps *v = !(control & R_GBE_VC_2_FLICKER_FILTER_MASK) ? h :
        step == 2 ? &capture_wide : &capture_half;
    unsigned divisor, shift;
    bool unfiltered = h->n == 1 && v->n == 1;
    bool bypass = control & R_GBE_VC_2_CS_BYPASS_MASK;
    size_t at = 0, bytes;
    uint64_t den;
    GBEScanHost host = {
        .dma_read = dma_read,
        .unsupported = log_unsupported,
        .opaque = s,
        .width = width,
    };

    if (!(control & R_GBE_VC_2_DMA_ENABLE_MASK)) {
        return;
    }
    if (s->latched) {
        tiles = s->latched_tiles;
        loaded = s->latched_loaded;
        select = s->latched_select;
        s->latched = false;
    } else {
        s->field_loaded = false;
    }
    field = capture_sequence(s, 1, loaded, select);
    /* The driver leaves DMA on, first tile zero, while it has no buffer. */
    if (!extract32(tiles[0], 16, 16)) {
        return;
    }
    /* What is not modelled was logged when software asked. */
    if (*status & R_GBE_VC_3_DESCR_DMA_ENABLE_MASK) {
        return;
    }
    /* Inclusive edges, two columns and a line more than IRIX's buffer. */
    lines = bottom > top ? (bottom - top) / 2 : 0;
    columns = right > left + 1 ? (right - left - 1) / step : 0;
    /* The reduction reads twice the lines the region names. */
    if (!columns || !lines || left + step * columns > width ||
        top + 2 * step * lines > s->scanout.mode.height) {
        gbe_unsupported("video capture region");
        return;
    }
    host.clocked = clock_rate(s, &den) != 0;
    row = g_new(uint32_t, width);
    filtered = g_new(uint32_t, columns);
    sum = g_malloc_n(columns, sizeof(*sum));
    out = g_malloc(columns * 4);
    divisor = capture_weight(h) * capture_weight(v);
    /* Every tap set sums to a power of two, so the product does too. */
    shift = ctz32(divisor);
    for (unsigned i = 0; i < lines; i++) {
        int centre = top + step * (2 * i + field) + step - 1;
        const uint32_t *line = filtered;

        if (unfiltered) {
            unsigned y = capture_tap(centre, v, 0, s->scanout.mode.height);

            /* One tap means step 1, and capture_line ignores bits 31:24. */
            sgi_crime_gbe_resolve_row(&s->scan, &host, y, row);
            line = row + left;
        } else {
            memset(sum, 0, columns * sizeof(*sum));
            for (unsigned t = 0; t < v->n; t++) {
                unsigned y = capture_tap(centre, v, t, s->scanout.mode.height);

                sgi_crime_gbe_resolve_row(&s->scan, &host, y, row);
                capture_sum(sum, columns, row, host.width, left, step, h,
                            v->w[t]);
            }
            for (unsigned x = 0; x < columns; x++) {
                filtered[x] = 0;
                for (unsigned c = 0; c < 3; c++) {
                    filtered[x] = filtered[x] << 8 |
                                  ((sum[x][c] + divisor / 2) >> shift);
                }
            }
        }
        bytes = capture_line(line, columns, bypass, out);
        if (!capture_write(s, tiles, out, bytes, at)) {
            *status |= R_GBE_VC_3_FIELD_CORRUPT_MASK;
            return;
        }
        at += bytes;
    }
    *status |= R_GBE_VC_3_END_OF_FIELD_MASK;
}

static void vertical_blank(SGIO2GBEState *s)
{
    bool faulted, moved;

    /* Drawing queued in CRIME must land before this blank reads any RAM. */
    if (!s->crime_resolved) {
        s->crime = sgi_crime_find();
        s->crime_resolved = true;
    }
    sgi_crime_drain_scan_out(s->crime);
    /* Before the fetch below replaces what the frame was drawn from. */
    capture_field(s);
    /* The fetch below clears the faults, and the rows they blanked repaint. */
    faulted = s->scan.plane_fault[0] || s->scan.plane_fault[1] ||
              s->scan.did_fault;
    /* What the rows were last drawn from changes at this blank. */
    moved = s->scan.ovr[1] != s->scan.ovr[2] ||
            s->scan.frm[2] != s->scan.frm[3] ||
            s->scan.fetched_did != s->scan.did[1];
    s->scan.ovr[1] = s->scan.ovr[2];
    s->scan.frm[2] = s->scan.frm[3];
    s->scan.did[0] = s->scan.did[1];
    moved |= fetch_list(s, 0);
    moved |= fetch_list(s, 1);
    s->scan.fetched_did = s->scan.did[0];
    s->scan.did_fault = false;
    memset(s->scan.did_valid, 0, sizeof(s->scan.did_valid));
    s->frames++;
    if (faulted) {
        sgi_scanout_invalidate_all(&s->scanout);
    }
    damage_pass(s, moved);
}

/* Rational clocks retain sub-dot phase without accumulating rounded periods. */
static uint64_t clock_rate(SGIO2GBEState *s, uint64_t *den)
{
    unsigned source = FIELD_EX32(s->ctrl, GBE_CTRLSTAT, PCLK_SELECT);
    uint64_t num;

    *den = 1;
    if (source != 3) {
        return source == 0 ? s->ttl_hz : source == 1 ?
               s->differential_hz : 0;
    }
    *den = (FIELD_EX32(s->dot, GBE_DOTCLOCK, N_MINUS_1) + 1)
           << FIELD_EX32(s->dot, GBE_DOTCLOCK, P);
    num = s->reference_hz * (FIELD_EX32(s->dot, GBE_DOTCLOCK, M_MINUS_1) + 1);
    if (!(s->dot & R_GBE_DOTCLOCK_RUN_MASK) || (s->dot & PLL_STATUS)) {
        *den = 1;
        return 0;
    }
    /* Equal frequencies share a phase denominator despite PLL encodings. */
    uint64_t a = num, b = *den;
    while (b) {
        uint64_t remainder = a % b;
        a = b;
        b = remainder;
    }
    *den /= a;
    return num / a;
}

static void pll_status(SGIO2GBEState *s)
{
    uint64_t num = s->reference_hz *
                   (FIELD_EX32(s->dot, GBE_DOTCLOCK, M_MINUS_1) + 1);
    unsigned den = FIELD_EX32(s->dot, GBE_DOTCLOCK, N_MINUS_1) + 1;

    s->dot &= ~PLL_STATUS;
    if (num < 80000000ull * den || num > 220000000ull * den) {
        s->dot |= PLL_STATUS;
    } else if (!(s->dot & R_GBE_DOTCLOCK_RUN_MASK)) {
        s->dot |= R_GBE_DOTCLOCK_OUT_OF_LOCK_MASK;
    }
}

static void outputs(SGIO2GBEState *s)
{
    unsigned x = gbe_lo(s->scan.vt[0]), y = gbe_hi(s->scan.vt[0]);
    unsigned xp = gbe_lo(s->scan.vt[1]), yp = gbe_hi(s->scan.vt[1]);
    unsigned control = s->scan.vt[6];
    bool levels[TIMING_COUNT] = { 0 };

    if (xp && yp) {
        levels[0] = in_signal(s, 2, y, yp);
        levels[1] = in_signal(s, 3, x, xp);
        levels[2] = in_signal(s, 4, y, yp);
        levels[3] = in_signal(s, 5, x, xp);
        levels[4] = in_signal(s, 10, x, xp);
        levels[5] = in_signal(s, 11, y, yp);
        levels[6] = in_signal(s, 12, x, xp);
    }
    levels[0] = !(control & R_GBE_VT_FLAGS_VERTICAL_FORCED_LOW_MASK) &&
                (levels[0] ^ !!(control & R_GBE_VT_FLAGS_VERTICAL_INVERT_MASK));
    levels[1] = !(control & R_GBE_VT_FLAGS_HORIZONTAL_FORCED_LOW_MASK) &&
                (levels[1] ^
                 !!(control & R_GBE_VT_FLAGS_HORIZONTAL_INVERT_MASK));
    levels[7] = s->stereo || (control & R_GBE_VT_FLAGS_STEREO_FORCED_HIGH_MASK);
    levels[8] = !!(s->ctrl & R_GBE_CTRLSTAT_HALF_PHASE_MASK);
    /* Composite sync uses its independently programmed force controls. */
    levels[9] = (control & R_GBE_VT_FLAGS_COMPOSITE_SYNC_HIGH_MASK) ||
                (!(control & R_GBE_VT_FLAGS_SYNC_LOW_MASK) &&
                 (levels[0] ^ levels[1]));
    for (unsigned i = 0; i < TIMING_COUNT; i++) {
        qemu_set_irq(s->timing[i], levels[i]);
    }
}

/* Lines that act at their start: vertical blank, stereo toggle, four events. */
enum { LINE_VBLANK, LINE_STEREO, LINE_EVENT0, LINE_TARGETS = LINE_EVENT0 + 4 };

static void line_targets(SGIO2GBEState *s, unsigned *t)
{
    t[LINE_VBLANK] = gbe_hi(s->scan.vt[4]);
    t[LINE_STEREO] = gbe_lo(s->scan.vt[7]);
    t[LINE_EVENT0] = gbe_hi(s->scan.vt[8]);
    t[LINE_EVENT0 + 1] = gbe_lo(s->scan.vt[8]);
    t[LINE_EVENT0 + 2] = gbe_hi(s->scan.vt[9]);
    t[LINE_EVENT0 + 3] = gbe_lo(s->scan.vt[9]);
}

static void line_start(SGIO2GBEState *s)
{
    unsigned y = gbe_hi(s->scan.vt[0]), yp = gbe_hi(s->scan.vt[1]);
    unsigned t[LINE_TARGETS];

    line_targets(s, t);
    if (t[LINE_VBLANK] <= yp && y == t[LINE_VBLANK] % yp) {
        vertical_blank(s);
    }
    if (t[LINE_STEREO] <= yp && y == t[LINE_STEREO] % yp) {
        s->stereo = !s->stereo;
    }
    for (unsigned i = LINE_EVENT0; i < LINE_TARGETS; i++) {
        if (t[i] <= yp && y == t[i] % yp) {
            qemu_irq_pulse(s->events[i - LINE_EVENT0]);
        }
    }
}

/* Lines to the next line_start() that acts, 0 if none; stereo is state only. */
static unsigned lines_to_event(SGIO2GBEState *s, unsigned y, bool stereo)
{
    unsigned yp = gbe_hi(s->scan.vt[1]), best = 0;
    unsigned t[LINE_TARGETS];

    /* A blank that dropped the BQL can return to zeroed timing. */
    if (!yp) {
        return 0;
    }
    line_targets(s, t);
    for (unsigned i = 0; i < LINE_TARGETS; i++) {
        if (t[i] <= yp && (stereo || i != LINE_STEREO)) {
            unsigned d = (t[i] % yp + yp - y) % yp ?: yp;
            best = best ? MIN(best, d) : d;
        }
    }
    return best;
}

/*
 * Drop the frames a late pass missed whole, bar the last: running every blank
 * can take longer than the frames did, and the pass would never catch up.
 */
static uint64_t skip_frames(SGIO2GBEState *s, uint64_t ticks)
{
    unsigned yp = gbe_hi(s->scan.vt[1]);
    uint64_t frame = (uint64_t)gbe_lo(s->scan.vt[1]) * yp;
    uint64_t missed = ticks / frame;
    unsigned t[LINE_TARGETS];

    if (missed < 2 || s->frame_lock_pending) {
        return ticks;
    }
    missed--;
    line_targets(s, t);
    if (t[LINE_VBLANK] <= yp) {
        s->frames += missed;
        /* Missed fields are not written, but the sequence moves on. */
        capture_unlatch(s);
        if (s->vc[VC_INDEX(A_GBE_VC_2)] & R_GBE_VC_2_DMA_ENABLE_MASK) {
            capture_sequence(s, missed, s->field_loaded,
                             s->vc[VC_INDEX(A_GBE_VC_3)] &
                             R_GBE_VC_3_FIELD_SELECT_MASK);
            s->field_loaded = false;
        }
    }
    if (t[LINE_STEREO] <= yp) {
        s->stereo ^= missed & 1;
    }
    return ticks - missed * frame;
}

static void sync_clock(SGIO2GBEState *s, bool publish_outputs)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t den, num = clock_rate(s, &den);
    uint64_t elapsed = MAX(now - s->last_ns, 0);
    unsigned xp = gbe_lo(s->scan.vt[1]), yp = gbe_hi(s->scan.vt[1]);
    uint64_t ticks;
    __uint128_t scaled;

    s->last_ns = now;
    if (!s->functional || !num || !xp || !yp || (s->scan.vt[0] & FREEZE)) {
        return;
    }
    den *= NANOSECONDS_PER_SECOND;
    scaled = (__uint128_t)elapsed * num + s->fraction;
    ticks = scaled / den;
    s->fraction = scaled % den;
    ticks = skip_frames(s, ticks);
    while (ticks) {
        unsigned x = gbe_lo(s->scan.vt[0]) % xp, y = gbe_hi(s->scan.vt[0]) % yp;
        unsigned step = MIN(ticks, xp - x);
        x += step;
        ticks -= step;
        if (x == xp) {
            x = 0;
            y = (y + 1) % yp;
            if (s->frame_lock_pending) {
                y = gbe_hi(s->scan.vt[7]) % yp;
                s->frame_lock_pending = false;
            }
            s->scan.vt[0] = y << 12;
            line_start(s);
            if (ticks >= xp) {
                /* Whole lines before the next acting line need no visit. */
                unsigned next = lines_to_event(s, y, true);
                uint64_t skip = MIN(ticks / xp, next ? next - 1 : UINT64_MAX);

                y = (y + skip) % yp;
                ticks -= skip * xp;
                s->scan.vt[0] = y << 12;
            }
        } else {
            s->scan.vt[0] = y << 12 | x;
        }
    }
    if (publish_outputs) {
        outputs(s);
    }
}

static void arm(SGIO2GBEState *s)
{
    uint64_t den, num = clock_rate(s, &den);
    unsigned xp = gbe_lo(s->scan.vt[1]), yp = gbe_hi(s->scan.vt[1]);
    unsigned x = gbe_lo(s->scan.vt[0]), next;
    static const unsigned horizontal[] = { 3, 5, 10, 12, 13, 15, 17, 18 };
    __uint128_t delta;
    bool connected = false;

    timer_del(s->timer);
    if (!s->functional || !num || !xp || !yp || (s->scan.vt[0] & FREEZE)) {
        return;
    }
    next = xp - x;
    for (unsigned i = 0; i < TIMING_COUNT; i++) {
        connected |= s->timing[i] != NULL;
    }
    if (!connected && !s->frame_lock_pending) {
        /* Nothing sees the line edges, so wake only for a line that acts. */
        unsigned lines = lines_to_event(s, gbe_hi(s->scan.vt[0]) % yp, false);

        if (!lines) {
            return;
        }
        next += (lines - 1) * xp;
    }
    if (connected) {
        for (unsigned i = 0; i < ARRAY_SIZE(horizontal); i++) {
            unsigned r = s->scan.vt[horizontal[i]];
            unsigned a = gbe_lo(r), b = gbe_hi(r);
            if (a > x && a < xp) {
                next = MIN(next, a - x);
            }
            if (b > x && b < xp) {
                next = MIN(next, b - x);
            }
        }
    }
    delta = (__uint128_t)next * den * NANOSECONDS_PER_SECOND;
    delta -= MIN(delta, s->fraction);
    timer_mod(s->timer, s->last_ns + MAX((delta + num - 1) / num, 1));
}

static ObjectPropertyAccessor *timing_link_set;

/* Re-arm after a timing link changes; the link property has no notifier. */
static void timing_link_changed(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    ERRP_GUARD();
    SGIO2GBEState *s = SGI_O2_GBE(obj);

    timing_link_set(obj, v, name, opaque, errp);
    if (!*errp) {
        sync_clock(s, false);
        arm(s);
    }
}

static void timer_tick(void *opaque)
{
    SGIO2GBEState *s = opaque;
    s->timer_ticks++;
    sync_clock(s, true);
    arm(s);
}

static void geometry(SGIO2GBEState *s)
{
    if (!s->functional) {
        return;
    }
    SGIScanoutMode mode = {
        .width = gbe_interval(&s->scan, 15, gbe_lo(s->scan.vt[15]),
                              gbe_hi(s->scan.vt[15]),
                              gbe_lo(s->scan.vt[1])),
        .height = gbe_interval(&s->scan, 16, gbe_lo(s->scan.vt[16]),
                               gbe_hi(s->scan.vt[16]),
                               gbe_hi(s->scan.vt[1])),
        /* The GBE counter timer owns retrace and descriptor fetch ordering. */
        .clock_hz = 0,
    };
    if (mode.width != s->scanout.mode.width ||
        mode.height != s->scanout.mode.height) {
        sgi_scanout_set_mode(&s->scanout, &mode);
    }
    sgi_scanout_invalidate_all(&s->scanout);
}

/* One frame, from the line period and the dot clock; 60 Hz without them. */
static int64_t frame_ns(SGIO2GBEState *s)
{
    uint64_t den, num = clock_rate(s, &den);
    unsigned xp = gbe_lo(s->scan.vt[1]), yp = gbe_hi(s->scan.vt[1]);

    if (!num || !xp || !yp) {
        return NANOSECONDS_PER_SECOND / 60;
    }
    return (int64_t)MAX((__uint128_t)xp * yp * den * NANOSECONDS_PER_SECOND /
                        num, (__uint128_t)1);
}

static void cursor_hide_tick(void *opaque)
{
    SGIO2GBEState *s = opaque;

    if (!(s->scan.crs[1] & 1)) {
        sgi_scanout_cursor_hide(&s->scanout);
    }
}

static bool cursor_hide_pending(Object *obj, Error **errp)
{
    return timer_pending(SGI_O2_GBE(obj)->cursor_hide);
}

/* Tell the shared-memory display where the guest has put its cursor. */
static void cursor_report(SGIO2GBEState *s)
{
    int cx, cy;

    if (!(s->scan.crs[1] & 1)) {
        /* IRIX moves it with CRS_CTL clear, so only a frame of it is gone. */
        if (!timer_pending(s->cursor_hide)) {
            timer_mod(s->cursor_hide,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + frame_ns(s));
        }
    } else if (sgi_crime_gbe_cursor_position(&s->scan, &cx, &cy)) {
        timer_del(s->cursor_hide);
        sgi_scanout_cursor_report(&s->scanout, cx, cy);
    } else {
        timer_del(s->cursor_hide);
        sgi_scanout_cursor_hide(&s->scanout);
    }
}

static void resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    SGIO2GBEState *s = opaque;
    uint64_t den;
    GBEScanHost host = {
        .dma_read = dma_read,
        .unsupported = log_unsupported,
        .opaque = s,
        .width = s->scanout.mode.width,
        .clocked = clock_rate(s, &den) != 0,
    };

    s->rows_resolved++;
    sgi_crime_gbe_resolve_row(&s->scan, &host, y, dst);
}

static const SGIHeadOps scanout_ops = { .resolve_row = resolve_row };

static void i2c_migration(SGIO2GBEState *s)
{
    bool busy = s->i2c[0].state != STOPPED || s->i2c[1].state != STOPPED ||
                s->i2c[0].current_addr >= 0 || s->i2c[1].current_addr >= 0;
    if (busy && !s->i2c_blocker) {
        Error *err = NULL;

        error_setg(&s->i2c_blocker, "GBE I2C transfer is active");
        if (migrate_add_blocker_internal(&s->i2c_blocker, &err) < 0) {
            /* pre_save rejects a transfer started while migration is busy. */
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-o2-gbe: %s\n",
                          error_get_pretty(err));
            error_free(err);
        }
    } else if (!busy && s->i2c_blocker) {
        migrate_del_blocker(&s->i2c_blocker);
    }
}

static void i2c_write(SGIO2GBEState *s, unsigned bus, uint8_t value)
{
    bitbang_i2c_interface *b = &s->i2c[bus];
    unsigned lines = ~value & I2C_LINES;
    if (!(lines & R_GBE_I2C_SDC_MASK)) {
        bitbang_i2c_set(b, BITBANG_I2C_SCL, 0);
    }
    bitbang_i2c_set(b, BITBANG_I2C_SDA, lines & R_GBE_I2C_SDA_MASK);
    if (lines & R_GBE_I2C_SDC_MASK) {
        bitbang_i2c_set(b, BITBANG_I2C_SCL, 1);
    }
    s->i2c_latch[bus] = value & I2C_LINES;
    i2c_migration(s);
}

static void aux_outputs(SGIO2GBEState *s)
{
    for (unsigned i = 0; i < 10; i++) {
        qemu_set_irq(s->aux_out[i * 2], !!(s->ctrl & AUX_DATA(i)));
        qemu_set_irq(s->aux_out[i * 2 + 1], !(s->ctrl & AUX_OE_N(i)));
    }
}

static bool accepts(void *opaque, hwaddr addr, unsigned size,
                      bool write, MemTxAttrs attrs)
{
    if (size == 4 && !(addr & 3)) {
        return true;
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-o2-gbe: unsupported access %s at 0x%06" HWADDR_PRIx
                  " (%u bytes)\n", write ? "write" : "read", addr, size);
    return false;
}

static uint64_t read_reg(void *opaque, hwaddr addr, unsigned size)
{
    SGIO2GBEState *s = opaque;
    unsigned index;

    sync_clock(s, true);
    arm(s);
    if (addr >= A_GBE_VC_0 && addr <= VC_LAST) {
        if (addr == VC_LAST) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-o2-gbe: read of write-only VC_8\n");
            return 0;
        }
        return s->vc[VC_INDEX(addr)];
    }
    if (addr >= A_GBE_VT_XY && addr < VT_END) {
        return s->scan.vt[(addr - A_GBE_VT_XY) / 4];
    }
    if (addr >= A_GBE_OVR_WIDTH_TILE && addr < OVR_END) {
        return s->scan.ovr[(addr - A_GBE_OVR_WIDTH_TILE) / 4];
    }
    if (addr >= A_GBE_FRM_SIZE_TILE && addr < FRM_END) {
        return s->scan.frm[(addr - A_GBE_FRM_SIZE_TILE) / 4];
    }
    if (addr >= A_GBE_DID_INHWCTRL && addr < DID_END) {
        return s->scan.did[(addr - A_GBE_DID_INHWCTRL) / 4];
    }
    if (addr >= A_GBE_WID && addr < WID_END) {
        index = (addr - A_GBE_WID) / 4;
        gbe_table_input(&s->scan.wid_written[index], "uninitialized WID");
        return s->scan.wid[index];
    }
    if (addr >= A_GBE_CMAP && addr < CMAP_END) {
        index = (addr - A_GBE_CMAP) / 4;
        gbe_table_input(&s->scan.cmap_written[index],
                        "uninitialized color-map entry");
        return s->scan.cmap[index];
    }
    if (addr >= A_GBE_GMAP && addr < GMAP_END) {
        index = (addr - A_GBE_GMAP) / 4;
        gbe_table_input(&s->scan.gmap_written[index],
                        "uninitialized gamma entry");
        return s->scan.gmap[index];
    }
    if (addr >= A_GBE_CRS_POS && addr < CRS_END) {
        return s->scan.crs[(addr - A_GBE_CRS_POS) / 4];
    }
    if (addr >= A_GBE_CRS_GLY && addr < GLY_END) {
        return s->scan.glyph[(addr - A_GBE_CRS_GLY) / 4];
    }
    switch (addr) {
    case A_GBE_CTRLSTAT: {
        uint32_t result = s->ctrl |
                          (s->sense ? R_GBE_CTRLSTAT_MONITOR_SENSE_MASK : 0);
        for (unsigned i = 0; i < 10; i++) {
            if (s->ctrl & AUX_OE_N(i)) {
                result &= ~AUX_DATA(i);
                result |= !!(s->aux_in & BIT(i)) <<
                          (R_GBE_CTRLSTAT_IO0_DATA_SHIFT + 2 * i);
            }
        }
        return result;
    }
    case A_GBE_DOTCLOCK: return s->dot;
    case A_GBE_I2C:
    case A_GBE_I2CFP: {
        unsigned bus = addr == A_GBE_I2C ? 0 : 1;
        bitbang_i2c_interface *b = &s->i2c[bus];
        return (~((b->last_clock << R_GBE_I2C_SDC_SHIFT) |
                  (b->last_data & b->device_out))) & I2C_LINES;
    }
    case A_GBE_SYSCLK: return s->sysclk;
    case A_GBE_DEVICE_ID: return GBE_DEVICE_ID_VALUE;
    case A_GBE_CMAP_FIFO:
        /*
         * Both revisions count free entries of the 64-entry FIFO, as the
         * GBE specification describes. They differ only when it is empty:
         * the six-bit field wraps 64 to 0 at revision 1 and saturates at
         * 63 from revision 2. The GBE 1.1 specification (p. 45) gives a
         * free-entry count, a 64-deep FIFO and a reset value of 000000,
         * which is consistent with revision 1 wrapping 64 to 0. The
         * revision 2 value of 63 is the IRIX diagnostics' empty count
         * (see docs/system/mips/sgi/hardware/gbe.rst).
         *
         * Approximation: writes drain synchronously, so the queue is empty
         * at every MMIO completion and the count only ever reads its empty
         * value, 0 or 63. No drain rate is documented, so blanking-only
         * draining, a partly full queue and overflow are not modeled.
         */
        return s->revision < 2 ?
               (GBE_CMAP_FIFO_DEPTH_REV1 - s->palette_pending) &
               R_GBE_CMAP_FIFO_FREE_MASK :
               MIN(GBE_CMAP_FIFO_DEPTH_REV1 - s->palette_pending, 63);
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-o2-gbe: unsupported access read at 0x%06"
                      HWADDR_PRIx "\n", addr);
        return UINT32_MAX;
    }
}

static void write_shape(SGIO2GBEState *s, unsigned plane, uint32_t value)
{
    uint32_t *shape = plane ? &s->scan.ovr[0] : &s->scan.frm[0];
    uint32_t bit = plane ? R_GBE_OVR_WIDTH_TILE_FIFO_RESET_MASK :
                           R_GBE_FRM_SIZE_TILE_FIFO_RESET_MASK;

    if ((value & bit) && !s->functional) {
        gbe_unsupported(plane ? "overlay diagnostic reset" :
                            "frame diagnostic reset");
        return;
    }
    if ((value & bit) && !(*shape & bit)) {
        s->scan.list_count[plane] = 0;
        s->scan.plane_fault[plane] = false;
        memset(s->scan.lists[plane], 0, sizeof(s->scan.lists[plane]));
    }
    *shape = value & ((bit - 1) | (s->functional ? bit : 0));
}

/* Store v and mark the entry written; true if a pixel could change. */
static bool table_store(uint32_t *slot, uint8_t *written, uint32_t v)
{
    bool changed = *slot != v || !(*written & 1);

    *slot = v;
    *written = 1;
    return changed;
}

static void write_reg(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    SGIO2GBEState *s = opaque;
    uint32_t v = value;
    unsigned index;
    /* Cleared by a stored field that keeps its value. */
    bool changed = true;
    uint64_t old_den, old_num = clock_rate(s, &old_den);
    if (addr >= A_GBE_VC_0 && addr <= VC_LAST) {
        /* A field that ended before this write was taken without it. */
        sync_clock(s, true);
        if (addr >= A_GBE_VC_3) {
            capture_latch(s);
        }
        switch (addr) {
        case A_GBE_VC_0:
        case A_GBE_VC_1:
            v &= FIELDS;
            break;
        case A_GBE_VC_2:
            v &= VC_2_MASK;
            if (!(v & R_GBE_VC_2_DMA_ENABLE_MASK)) {
                capture_unlatch(s);
            }
            break;
        case A_GBE_VC_3:
            /* Any write restarts the sequence at bit 0: an approximation. */
            s->field_loaded = true;
            /* Software clears the status bits; the field type is read-only. */
            v = (v & VC_3_WRITE) |
                (s->vc[VC_INDEX(addr)] & R_GBE_VC_3_CURRENT_FIELD_MASK);
            if (v & R_GBE_VC_3_DESCR_DMA_ENABLE_MASK) {
                gbe_unsupported("video capture descriptor list DMA");
            }
            break;
        }
        s->vc[VC_INDEX(addr)] = v;
        arm(s);
        return;
    }
    sync_clock(s, true);
    if (addr >= A_GBE_VT_XY && addr < VT_END) {
        index = (addr - A_GBE_VT_XY) / 4;
        v &= index == 0 ? FREEZE | FIELDS : index == 6 ? VT_FLAGS_MASK : FIELDS;
        changed = s->scan.vt[index] != v;
        if (changed) {
            /* Repeated evaluation of unchanged invalid timing is noisy. */
            s->scan.invalid_timing_reported &= ~BIT(index);
            if (index == 1) {
                if (gbe_lo(s->scan.vt[1]) != gbe_lo(v)) {
                    s->scan.invalid_timing_reported &= ~(BIT(3) | BIT(5) |
                        BIT(10) | BIT(12) | BIT(13) | BIT(15));
                }
                if (gbe_hi(s->scan.vt[1]) != gbe_hi(v)) {
                    s->scan.invalid_timing_reported &= ~(BIT(2) | BIT(4) |
                        BIT(11) | BIT(14) | BIT(16));
                }
            }
        }
        s->scan.vt[index] = v;
        /* A damage pass waiting without the BQL must not use the old timing. */
        if (changed && index) {
            damage_invalidate(s);
        }
        if (index <= 1 && !(s->scan.vt[0] & FREEZE) &&
            gbe_lo(s->scan.vt[1]) && gbe_hi(s->scan.vt[1])) {
            s->scan.vt[0] = (gbe_lo(s->scan.vt[0]) % gbe_lo(s->scan.vt[1])) |
                       (gbe_hi(s->scan.vt[0]) % gbe_hi(s->scan.vt[1])) << 12;
        }
        if (index == 1 || index == 13) {
            unsigned xp = gbe_lo(s->scan.vt[1]);
            unsigned raw = gbe_interval(&s->scan, 13, gbe_hi(s->scan.vt[13]),
                                        gbe_lo(s->scan.vt[13]), xp);
            if (raw && raw + 2 > xp) {
                gbe_unsupported("horizontal producer length");
            }
        }
        if (changed && (index == 1 || index == 15 || index == 16)) {
            geometry(s);
        }
        if (!(s->scan.vt[0] & FREEZE) &&
            (!gbe_lo(s->scan.vt[1]) || !gbe_hi(s->scan.vt[1]))) {
            gbe_unsupported("zero raster period");
        }
        goto done;
    }
    if (addr >= A_GBE_OVR_WIDTH_TILE && addr < OVR_END) {
        index = (addr - A_GBE_OVR_WIDTH_TILE) / 4;
        uint32_t held = s->scan.ovr[index];

        if (!index) {
            write_shape(s, 1, v);
        } else {
            s->scan.ovr[index] = v & POINTER;
        }
        changed = s->scan.ovr[index] != held;
        goto done;
    }
    if (addr >= A_GBE_FRM_SIZE_TILE && addr < FRM_END) {
        index = (addr - A_GBE_FRM_SIZE_TILE) / 4;
        uint32_t held = s->scan.frm[index];

        if (!index) {
            write_shape(s, 0, v);
        } else {
            s->scan.frm[index] = v & (index >= 2 ? POINTER :
                                           R_GBE_FRM_SIZE_PIXEL_HEIGHT_MASK);
        }
        changed = s->scan.frm[index] != held;
        goto done;
    }
    if (addr >= A_GBE_DID_INHWCTRL && addr < DID_END) {
        index = (addr - A_GBE_DID_INHWCTRL) / 4;
        changed = s->scan.did[index] != (v & DID_MASK);
        s->scan.did[index] = v & DID_MASK;
        goto done;
    }
    if (addr >= A_GBE_WID && addr < WID_END) {
        index = (addr - A_GBE_WID) / 4;
        changed = table_store(&s->scan.wid[index], &s->scan.wid_written[index],
                              v & WID_MASK);
        goto done;
    }
    if (addr >= A_GBE_CMAP && addr < CMAP_END) {
        index = (addr - A_GBE_CMAP) / 4;
        s->palette_pending++;
        changed = table_store(&s->scan.cmap[index],
                              &s->scan.cmap_written[index], v & GBE_RGB_MASK);
        s->palette_pending--;
        goto done;
    }
    if (addr >= A_GBE_GMAP && addr < GMAP_END) {
        index = (addr - A_GBE_GMAP) / 4;
        changed = table_store(&s->scan.gmap[index],
                              &s->scan.gmap_written[index], v & GBE_RGB_MASK);
        goto done;
    }
    if (addr >= A_GBE_CRS_POS && addr < CRS_END) {
        index = (addr - A_GBE_CRS_POS) / 4;
        uint32_t crs = v & (!index ? UINT32_MAX :
                            index == 1 ? CRS_CTL_MASK : GBE_RGB_MASK);

        changed = s->scan.crs[index] != crs ||
                  (index >= 2 && !(s->scan.crs_written[index - 2] & 1));
        s->scan.crs[index] = crs;
        if (index >= 2) {
            s->scan.crs_written[index - 2] = 1;
        }
        if (index <= 1) {
            cursor_report(s);
        }
        goto done;
    }
    if (addr >= A_GBE_CRS_GLY && addr < GLY_END) {
        index = (addr - A_GBE_CRS_GLY) / 4;
        changed = table_store(&s->scan.glyph[index],
                              &s->scan.glyph_written[index], v);
        goto done;
    }
    switch (addr) {
    case A_GBE_CTRLSTAT:
        if (FIELD_EX32(v, GBE_CTRLSTAT, PCLK_SELECT) == 2) {
            gbe_unsupported("clock source 2");
        }
        s->ctrl = (v & CTRLSTAT_WRITE) | s->revision;
        aux_outputs(s);
        break;
    case A_GBE_DOTCLOCK:
        if (v & R_GBE_DOTCLOCK_TEST_MASK) {
            gbe_unsupported("PLL test controls");
            break;
        }
        s->dot = v & DOTCLOCK_WRITE;
        pll_status(s);
        break;
    case A_GBE_I2C:
        i2c_write(s, 0, v);
        break;
    case A_GBE_I2CFP:
        i2c_write(s, 1, v);
        break;
    case A_GBE_SYSCLK:
        if ((v & SYSCLK_CONTROLS) != 8) {
            gbe_unsupported("system-clock test or analog controls");
        }
        break;
    case A_GBE_DEVICE_ID:
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-o2-gbe: unsupported access write at 0x%06"
                      HWADDR_PRIx "\n", addr);
        break;
    }
done:
    if (addr == A_GBE_CTRLSTAT || addr == A_GBE_DOTCLOCK) {
        uint64_t new_den, new_num = clock_rate(s, &new_den);
        if (new_num != old_num || new_den != old_den) {
            s->fraction = 0;
        }
    }
    if (s->functional && changed) {
        sgi_scanout_invalidate_all(&s->scanout);
    }
    outputs(s);
    arm(s);
}

static const MemoryRegionOps gbe_ops = {
    .read = read_reg,
    .write = write_reg,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 8,
               .unaligned = true, .accepts = accepts },
    .impl = { .min_access_size = 4, .max_access_size = 8, .unaligned = true },
};

static void input(void *opaque, int n, int level)
{
    SGIO2GBEState *s = opaque;
    sync_clock(s, true);
    if (n < 10) {
        s->aux_in = deposit32(s->aux_in, n, 1, !!level);
    } else if (n == 10) {
        s->sense = !!level;
    } else {
        if (level && !s->frame_lock) {
            unsigned yp = gbe_hi(s->scan.vt[1]);
            if (yp && gbe_hi(s->scan.vt[7]) <= yp) {
                s->frame_lock_pending = true;
            } else {
                gbe_unsupported("frame-lock preset");
            }
        }
        s->frame_lock = !!level;
    }
    arm(s);
}

static void reset_enter(Object *obj, ResetType type)
{
    SGIO2GBEState *s = SGI_O2_GBE(obj);
    timer_del(s->timer);
    timer_del(s->cursor_hide);
    sgi_scanout_cursor_hide(&s->scanout);
    s->ctrl = 0x03ffffc0 | s->revision;
    s->dot = 0;
    pll_status(s);
    s->sysclk = 8;
    s->scan.invalid_timing_reported = 0;
    memset(s->scan.vt, 0, sizeof(s->scan.vt));
    s->scan.vt[0] = FREEZE;
    memset(s->scan.ovr, 0, sizeof(s->scan.ovr));
    memset(s->scan.frm, 0, sizeof(s->scan.frm));
    memset(s->scan.did, 0, sizeof(s->scan.did));
    memset(s->vc, 0, sizeof(s->vc));
    s->field_loaded = false;
    s->latched = s->cut_reported = false;
    s->vc[VC_INDEX(A_GBE_VC_2)] = R_GBE_VC_2_FLICKER_FILTER_MASK |
                                  R_GBE_VC_2_AUTO_FIELD_MASK;
    s->vc[VC_INDEX(A_GBE_VC_3)] = R_GBE_VC_3_CURRENT_FIELD_MASK;
    memset(s->scan.wid, 0, sizeof(s->scan.wid));
    memset(s->scan.cmap, 0, sizeof(s->scan.cmap));
    memset(s->scan.gmap, 0, sizeof(s->scan.gmap));
    memset(s->scan.crs, 0, sizeof(s->scan.crs));
    memset(s->scan.glyph, 0, sizeof(s->scan.glyph));
    memset(s->scan.wid_written, 0, sizeof(s->scan.wid_written));
    memset(s->scan.cmap_written, 0, sizeof(s->scan.cmap_written));
    memset(s->scan.gmap_written, 0, sizeof(s->scan.gmap_written));
    memset(s->scan.crs_written, 0, sizeof(s->scan.crs_written));
    memset(s->scan.glyph_written, 0, sizeof(s->scan.glyph_written));
    memset(s->scan.lists, 0, sizeof(s->scan.lists));
    memset(s->scan.list_count, 0, sizeof(s->scan.list_count));
    memset(s->scan.plane_fault, 0, sizeof(s->scan.plane_fault));
    memset(s->scan.did_cache, 0, sizeof(s->scan.did_cache));
    memset(s->scan.did_valid, 0, sizeof(s->scan.did_valid));
    s->scan.fetched_did = s->frames = s->fraction = s->palette_pending = 0;
    s->scan.did_fault = s->frame_lock_pending = s->stereo = false;
    damage_invalidate(s);
    s->last_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (unsigned i = 0; i < 2; i++) {
        bitbang_i2c_interface *b = &s->i2c[i];
        if (i2c_bus_busy(b->bus)) {
            i2c_end_transfer(b->bus);
        }
        b->state = STOPPED;
        b->buffer = 0;
        b->current_addr = -1;
        bitbang_i2c_init(b, s->buses[i]);
        i2c_write(s, i, 3);
    }
    i2c_migration(s);
    aux_outputs(s);
    outputs(s);
    if (s->functional) {
        geometry(s);
    }
}

static int pre_load(void *opaque)
{
    SGIO2GBEState *s = opaque;

    /* An absent capture subsection means nothing was pending. */
    s->field_loaded = s->latched = false;
    return 0;
}

static int pre_save(void *opaque)
{
    SGIO2GBEState *s = opaque;

    /* RAM has been sent: a blank due now is the destination's to capture. */
    if (!(s->vc[VC_INDEX(A_GBE_VC_2)] & R_GBE_VC_2_DMA_ENABLE_MASK)) {
        sync_clock(s, true);
    }
    return (s->i2c[0].state != STOPPED || s->i2c[1].state != STOPPED ||
            s->i2c[0].current_addr >= 0 || s->i2c[1].current_addr >= 0) ?
            -EBUSY : 0;
}

static int post_load(void *opaque, int version)
{
    SGIO2GBEState *s = opaque;
    s->scan.invalid_timing_reported = 0;
    damage_invalidate(s);
    if (s->scan.list_count[0] > GBE_LIST_ENTRIES ||
        s->scan.list_count[1] > GBE_LIST_ENTRIES ||
        (gbe_plane_held(&s->scan, 0) && s->scan.list_count[0]) ||
        (gbe_plane_held(&s->scan, 1) && s->scan.list_count[1])) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < 2; i++) {
        bitbang_i2c_interface *b = &s->i2c[i];
        b->state = STOPPED;
        b->buffer = 0;
        b->current_addr = -1;
        b->last_data = ~s->i2c_latch[i] & 1;
        b->last_clock = (~s->i2c_latch[i] >> 1) & 1;
        b->device_out = 1;
    }
    if (s->functional) {
        geometry(s);
    }
    outputs(s);
    aux_outputs(s);
    arm(s);
    /* A hide pending at the snapshot is not saved, so work it out again. */
    cursor_report(s);
    return 0;
}

static bool capture_needed(void *opaque)
{
    SGIO2GBEState *s = opaque;

    return s->field_loaded || s->latched;
}

static const VMStateDescription vmstate_gbe_capture = {
    .name = TYPE_SGI_O2_GBE "/capture",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = capture_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(field_loaded, SGIO2GBEState),
        VMSTATE_UINT32_ARRAY(latched_tiles, SGIO2GBEState,
                             GBE_VC_TILES_COUNT),
        VMSTATE_BOOL(latched, SGIO2GBEState),
        VMSTATE_BOOL(latched_loaded, SGIO2GBEState),
        VMSTATE_BOOL(latched_select, SGIO2GBEState),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_gbe = {
    .name = TYPE_SGI_O2_GBE,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = pre_load,
    .pre_save = pre_save,
    .post_load = post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(model_config, SGIO2GBEState),
        VMSTATE_UINT64_EQUAL(reference_hz, SGIO2GBEState),
        VMSTATE_UINT64_EQUAL(ttl_hz, SGIO2GBEState),
        VMSTATE_UINT64_EQUAL(differential_hz, SGIO2GBEState),
        VMSTATE_UINT32(ctrl, SGIO2GBEState),
        VMSTATE_UINT32(dot, SGIO2GBEState),
        VMSTATE_UINT32(sysclk, SGIO2GBEState),
        VMSTATE_UINT32_ARRAY(scan.vt, SGIO2GBEState, 20),
        VMSTATE_UINT32_ARRAY(scan.ovr, SGIO2GBEState, 3),
        VMSTATE_UINT32_ARRAY(scan.frm, SGIO2GBEState, 4),
        VMSTATE_UINT32_ARRAY(scan.did, SGIO2GBEState, 2),
        VMSTATE_UINT32_ARRAY(vc, SGIO2GBEState, VC_WORDS),
        VMSTATE_UINT32_ARRAY(scan.wid, SGIO2GBEState, 32),
        VMSTATE_UINT32_ARRAY(scan.cmap, SGIO2GBEState, GBE_CMAP_COUNT),
        VMSTATE_UINT32_ARRAY(scan.gmap, SGIO2GBEState, 256),
        VMSTATE_UINT32_ARRAY(scan.crs, SGIO2GBEState, 5),
        VMSTATE_UINT32_ARRAY(scan.glyph, SGIO2GBEState, 64),
        VMSTATE_UINT8_ARRAY(scan.wid_written, SGIO2GBEState, 32),
        VMSTATE_UINT8_ARRAY(scan.cmap_written, SGIO2GBEState, GBE_CMAP_COUNT),
        VMSTATE_UINT8_ARRAY(scan.gmap_written, SGIO2GBEState, 256),
        VMSTATE_UINT8_ARRAY(scan.crs_written, SGIO2GBEState, 3),
        VMSTATE_UINT8_ARRAY(scan.glyph_written, SGIO2GBEState, 64),
        VMSTATE_UINT16_2DARRAY(scan.lists, SGIO2GBEState, 2, GBE_LIST_ENTRIES),
        VMSTATE_UINT32_ARRAY(scan.list_count, SGIO2GBEState, 2),
        VMSTATE_BOOL_ARRAY(scan.plane_fault, SGIO2GBEState, 2),
        VMSTATE_BOOL(scan.did_fault, SGIO2GBEState),
        VMSTATE_UINT8_ARRAY(scan.did_cache, SGIO2GBEState, 65536),
        VMSTATE_UINT8_ARRAY(scan.did_valid, SGIO2GBEState, 65536),
        VMSTATE_UINT32(scan.fetched_did, SGIO2GBEState),
        VMSTATE_UINT64(frames, SGIO2GBEState),
        VMSTATE_INT64(last_ns, SGIO2GBEState),
        VMSTATE_UINT64(fraction, SGIO2GBEState),
        VMSTATE_UINT32(aux_in, SGIO2GBEState),
        VMSTATE_BOOL(sense, SGIO2GBEState),
        VMSTATE_BOOL(frame_lock, SGIO2GBEState),
        VMSTATE_BOOL(frame_lock_pending, SGIO2GBEState),
        VMSTATE_BOOL(stereo, SGIO2GBEState),
        VMSTATE_UINT8_ARRAY(i2c_latch, SGIO2GBEState, 2),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_gbe_capture,
        NULL
    },
};

static void realize(DeviceState *dev, Error **errp)
{
    SGIO2GBEState *s = SGI_O2_GBE(dev);
    if (s->revision < 1 || s->revision > 2) {
        error_setg(errp, "GBE revision must be 1 or 2");
        return;
    }
    s->model_config = s->functional | s->dma_view << 1 |
                      (s->revision - 1) << 2;
    if (s->reference_hz > 1000000000 || !s->reference_hz ||
        s->ttl_hz > 1000000000 || s->differential_hz > 1000000000) {
        error_setg(errp, "GBE clock inputs must be at most 1 GHz, with a "
                         "nonzero reference");
        return;
    }
    if (!s->functional) {
        return;
    }
    if (!s->ram || !memory_region_size(s->ram) ||
        memory_region_size(s->ram) > 3 * GiB) {
        error_setg(errp, "GBE functional-display requires populated DMA RAM");
        return;
    }
    address_space_init(&s->dma_as, s->ram, "sgi-o2-gbe.dma");
    s->topology = (MemoryListener) {
        .name = "sgi-o2-gbe.damage",
        .commit = topology_commit,
        .priority = MEMORY_LISTENER_PRIORITY_DEV_BACKEND,
    };
    memory_listener_register(&s->topology, &s->dma_as);
    sgi_scanout_init(&s->scanout, dev, &scanout_ops, s);
}

static void unrealize(DeviceState *dev)
{
    SGIO2GBEState *s = SGI_O2_GBE(dev);
    timer_del(s->timer);
    s->crime = NULL;
    s->crime_resolved = false;
    migrate_del_blocker(&s->i2c_blocker);
    if (s->functional) {
        sgi_scanout_cleanup(&s->scanout);
        memory_listener_unregister(&s->topology);
        address_space_destroy(&s->dma_as);
    }
    while (s->logged->len) {
        MemoryRegion *mr = g_ptr_array_steal_index(s->logged, 0);

        memory_region_set_log(mr, false, DIRTY_MEMORY_VGA);
        memory_region_unref(mr);
    }
}

static void dma_view_property(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    SGIO2GBEState *s = SGI_O2_GBE(obj);

    visit_type_enum(v, name, &s->dma_view, &dma_view_lookup, errp);
}

static const PropertyInfo prop_dma_view = {
    .type = "GBEDMAView",
    .description = "GBE read-DMA address domain",
    .qapi_type = &dma_view_type_info,
    .get = dma_view_property,
    .set = dma_view_property,
};

static const Property properties[] = {
    DEFINE_PROP("dma-view", SGIO2GBEState, dma_view, prop_dma_view, int),
    DEFINE_PROP_BOOL("functional-display", SGIO2GBEState, functional, false),
    DEFINE_PROP_UINT8("revision", SGIO2GBEState, revision, 1),
    DEFINE_PROP_UINT64("reference-hz", SGIO2GBEState, reference_hz, 20000000),
    DEFINE_PROP_UINT64("external-ttl-hz", SGIO2GBEState, ttl_hz, 0),
    DEFINE_PROP_UINT64("external-differential-hz", SGIO2GBEState,
                       differential_hz, 0),
    DEFINE_PROP_LINK("ram", SGIO2GBEState, ram, TYPE_MEMORY_REGION,
                     MemoryRegion *),
};

static void init(Object *obj)
{
    SGIO2GBEState *s = SGI_O2_GBE(obj);
    DeviceState *dev = DEVICE(obj);
    memory_region_init_io(&s->mmio, obj, &gbe_ops, s, TYPE_SGI_O2_GBE,
                          16 * MiB);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    for (unsigned i = 0; i < 4; i++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->events[i]);
    }
    qdev_init_gpio_in(dev, input, 12);
    qdev_init_gpio_out_named(dev, s->timing, "timing", TIMING_COUNT);
    for (unsigned i = 0; i < TIMING_COUNT; i++) {
        g_autofree char *link = g_strdup_printf("timing[%u]", i);
        ObjectProperty *prop = object_property_find(obj, link);

        timing_link_set = prop->set;
        prop->set = timing_link_changed;
    }
    qdev_init_gpio_out_named(dev, s->aux_out, "auxiliary", 20);
    s->aux_in = 1023;
    s->sense = true;
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, timer_tick, s);
    s->cursor_hide = timer_new_ns(QEMU_CLOCK_VIRTUAL, cursor_hide_tick, s);
    s->logged = g_ptr_array_new();
    s->buses[0] = i2c_init_bus(dev, "i2c");
    s->buses[1] = i2c_init_bus(dev, "i2cfp");
    for (unsigned i = 0; i < 2; i++) {
        bitbang_i2c_init(&s->i2c[i], s->buses[i]);
        s->i2c[i].current_addr = -1;
    }
    /* Counters and a fault-injection hook for qtests, not device state. */
    object_property_add_uint64_ptr(obj, "x-test-frame-count", &s->frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-timer-ticks", &s->timer_ticks,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-rows-resolved",
                                   &s->rows_resolved, OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-snapshots", &s->snapshots,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-test-pass-intervene",
                                   &s->test_intervene, OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(obj, "x-test-last-ns",
                                   (uint64_t *)&s->last_ns,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_bool(obj, "x-test-cursor-hide-pending",
                             cursor_hide_pending, NULL);
}

static void finalize(Object *obj)
{
    timer_free(SGI_O2_GBE(obj)->timer);
    timer_free(SGI_O2_GBE(obj)->cursor_hide);
    g_ptr_array_free(SGI_O2_GBE(obj)->logged, true);
}

static void class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    dc->vmsd = &vmstate_gbe;
    dc->desc = "SGI GBE 1.1 architectural display";
    dc->user_creatable = true;
    dc->realize = realize;
    dc->unrealize = unrealize;
    device_class_set_props(dc, properties);
    rc->phases.enter = reset_enter;
}

static const TypeInfo info = {
    .name = TYPE_SGI_O2_GBE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIO2GBEState),
    .instance_init = init,
    .instance_finalize = finalize,
    .class_init = class_init,
};

static void register_types(void)
{
    type_register_static(&info);
}
type_init(register_types)
