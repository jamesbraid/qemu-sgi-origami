/*
 * Scan-out compose on the SGI GPU back end: C interface to
 * rust/sgi-gpu/src/scanout.rs (VPro) and scanout_mgras.rs.
 * Each board's compose takes a snapshot of the board state its CPU resolve
 * reads besides the GPU planes, and composes a whole frame.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef HW_DISPLAY_SGI_GPU_SCANOUT_H
#define HW_DISPLAY_SGI_GPU_SCANOUT_H

#include "qemu/compiler.h"
#include "hw/display/sgi-gpu.h"

typedef struct SgiGpuVproScanout SgiGpuVproScanout;

/* The board state odyssey_resolve_row() reads besides the planes. */
typedef struct SgiGpuVproTables {
    uint32_t width, height;     /* visible pixels and lines */
    uint32_t displayed_buffer;
    uint32_t lut[0x2000];
    uint32_t dispmode[32];
    uint32_t overlay_mode[8];
    uint32_t cursor[0x100];
} SgiGpuVproTables;

/* For colour and id planes of width x height pixels; NULL on failure. */
SgiGpuVproScanout *sgi_gpu_vpro_scanout_new(SgiGpu *gpu, uint32_t width,
                                            uint32_t height);
/* Waits for every queued compose. */
void sgi_gpu_vpro_scanout_free(SgiGpuVproScanout *sc);
/* Returns when every compose queued so far has called its done. */
void sgi_gpu_vpro_scanout_quiesce(SgiGpuVproScanout *sc);

/*
 * Compose the two colour planes into frame on a worker thread, waiting for
 * the GPU before done(opaque, ok) runs there. The tables and the id rows
 * (row_count rows of the plane width from row_y, did and overlay pointing
 * at the first) are copied before this returns; the planes and the frame
 * must stay until done. False: nothing was queued.
 */
bool sgi_gpu_vpro_scanout_compose(SgiGpuVproScanout *sc,
                                  const SgiGpuVproTables *tables,
                                  uint32_t row_y, uint32_t row_count,
                                  const uint8_t *did, const uint8_t *overlay,
                                  SgiGpuPlane *buf0, SgiGpuPlane *buf1,
                                  SgiGpuFrame *frame,
                                  void (*done)(void *opaque, bool ok),
                                  void *opaque);

/* MGRAS */

typedef struct SgiGpuMgrasScanout SgiGpuMgrasScanout;

/* The board state sgi_mgras_display_resolve_row() reads besides the banks. */
typedef struct SgiGpuMgrasTables {
    uint32_t width, height;
    uint32_t enabled;
    uint32_t cursor_on;
    int32_t cursor_x, cursor_y;     /* the glyph's top-left pixel */
    uint32_t cursor_ink;            /* after the gamma table, 0x00RRGGBB */
    uint32_t main_entry, overlay_entry; /* VC3 registers 4 and 5 */
    uint32_t buf_select;
    uint32_t mode[32];
    uint32_t overlay_mode[32];
    uint32_t cmap[8192];
    uint32_t cursor_mask[32];       /* the glyph's rows, bit 31 leftmost */
    uint32_t cursor_select[32];
    uint16_t sram[0x8000];          /* VC3 SRAM */
    uint8_t lut[3][256];            /* gamma with the pixel mask folded in */
} SgiGpuMgrasTables;

QEMU_BUILD_BUG_ON(sizeof(SgiGpuMgrasTables) != 99624);

/* For banks of width x height pixels, the width a multiple of four. */
SgiGpuMgrasScanout *sgi_gpu_mgras_scanout_new(SgiGpu *gpu, uint32_t width,
                                              uint32_t height);
void sgi_gpu_mgras_scanout_free(SgiGpuMgrasScanout *sc);
void sgi_gpu_mgras_scanout_quiesce(SgiGpuMgrasScanout *sc);
/*
 * As sgi_gpu_vpro_scanout_compose(): planes holds the front colour, front
 * format, back colour, back format and slot planes; overlay points at
 * row_count rows of the overlay plane from row_y.
 */
bool sgi_gpu_mgras_scanout_compose(SgiGpuMgrasScanout *sc,
                                   const SgiGpuMgrasTables *tables,
                                   uint32_t row_y, uint32_t row_count,
                                   const uint8_t *overlay,
                                   SgiGpuPlane *const *planes,
                                   SgiGpuFrame *frame,
                                   void (*done)(void *opaque, bool ok),
                                   void *opaque);

#endif
