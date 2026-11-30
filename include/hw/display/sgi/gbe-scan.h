/* SPDX-License-Identifier: BSD-3-Clause */
/* GBE scan-out state; the row resolver is Rust (sgi_crime). */
#ifndef HW_DISPLAY_SGI_GBE_SCAN_H
#define HW_DISPLAY_SGI_GBE_SCAN_H

#include "hw/display/sgi/gbe-regs.h"
#include "qemu/bitops.h"
#include "qemu/log.h"

#define GBE_LIST_ENTRIES 4096

typedef struct GBEScan {
    uint32_t vt[20], ovr[3], frm[4], did[2];
    uint32_t invalid_timing_reported;
    uint32_t wid[32], cmap[GBE_CMAP_COUNT], gmap[256], crs[5], glyph[64];
    uint8_t wid_written[32], cmap_written[GBE_CMAP_COUNT], gmap_written[256];
    uint8_t crs_written[3], glyph_written[64];
    uint16_t lists[2][GBE_LIST_ENTRIES];
    uint32_t list_count[2];
    bool plane_fault[2], did_fault;
    uint8_t did_cache[65536], did_valid[65536];
    uint32_t fetched_did;
} GBEScan;

/* The Rust resolver mirrors this layout; its gbe.rs asserts the same sizes. */
QEMU_BUILD_BUG_ON(sizeof(GBEScan) != 172416);
QEMU_BUILD_BUG_ON(offsetof(GBEScan, lists) != 24944);
QEMU_BUILD_BUG_ON(offsetof(GBEScan, did_valid) != 106875);

/* What a resolve call needs besides the state. */
typedef struct GBEScanHost {
    /* Read len bytes of guest RAM at a bus address; false if out of range. */
    bool (*dma_read)(void *opaque, uint64_t addr, void *buf, size_t len);
    /* Log "sgi-o2-gbe: unsupported <what>" at LOG_UNIMP. */
    void (*unsupported)(void *opaque, const char *what);
    void *opaque;
    unsigned width;
    /* False when the pixel clock is off: the row is blank. */
    bool clocked;
} GBEScanHost;

static inline unsigned gbe_lo(uint32_t value)
{
    return value & 4095;
}

static inline unsigned gbe_hi(uint32_t value)
{
    return (value >> 12) & 4095;
}

static inline void gbe_unsupported(const char *what)
{
    qemu_log_mask(LOG_UNIMP, "sgi-o2-gbe: unsupported %s\n", what);
}

/* Endpoints equal to the period alias zero; larger comparators never match. */
static inline void gbe_table_input(uint8_t *flags, const char *name)
{
    /* Bit zero records initialization; bit one suppresses repeated reports. */
    if (!(*flags & 3)) {
        gbe_unsupported(name);
        *flags |= 2;
    }
}

static inline unsigned gbe_interval(GBEScan *scan, unsigned index,
                                    unsigned start, unsigned end,
                                    unsigned period)
{
    if (!period || start > period || end > period) {
        if (!(scan->invalid_timing_reported & BIT(index))) {
            gbe_unsupported("timing interval");
            scan->invalid_timing_reported |= BIT(index);
        }
        return 0;
    }
    return (end % period + period - start % period) % period;
}

static inline unsigned gbe_distance(unsigned point, unsigned start,
                                    unsigned period)
{
    return (point + period - start % period) % period;
}

static inline bool gbe_plane_held(const GBEScan *scan, unsigned plane)
{
    return plane ? scan->ovr[0] & R_GBE_OVR_WIDTH_TILE_FIFO_RESET_MASK :
                   scan->frm[0] & R_GBE_FRM_SIZE_TILE_FIFO_RESET_MASK;
}

/* Rust, rust/hw/mips/sgi-crime/src/gbe.rs. */
bool sgi_crime_gbe_cursor_position(const GBEScan *scan, int *cx, int *cy);
void sgi_crime_gbe_resolve_row(GBEScan *scan, const GBEScanHost *host,
                               unsigned y, uint32_t *dst);

#endif
