/*
 * Video overlay windows over a lent frame: C interface to
 * rust/sgi-gpu/src/overlay.rs.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef HW_DISPLAY_SGI_GPU_OVERLAY_H
#define HW_DISPLAY_SGI_GPU_OVERLAY_H

#include "qemu/compiler.h"
#include "hw/display/sgi-gpu.h"

typedef struct SgiGpuOverlay SgiGpuOverlay;
typedef struct SgiGpuOverlayJob SgiGpuOverlayJob;

/* One window: SGIOverlayWindow's frame and the pixels it shows. */
typedef struct SgiGpuOverlayWindow {
    uint64_t generation;            /* changes when the pixels do */
    const void *data, *cb, *cr;     /* pixels or the Y plane; the chroma planes */
    /* For each display column and line, the frame pixel shown there, or -1. */
    const int32_t *xmap, *ymap;
    uint32_t format;                /* SGIOverlayFormat */
    uint32_t width, height, stride, depth;
    uint32_t left, right, top, bottom;  /* display pixels, right and bottom excluded */
} SgiGpuOverlayWindow;

/* rust/sgi-gpu/src/overlay.rs asserts the same: u64, 5 pointers, 9 u32. */
QEMU_BUILD_BUG_ON(sizeof(SgiGpuOverlayWindow) !=
                  QEMU_ALIGN_UP(8 + 5 * sizeof(void *) + 9 * 4, 8));

SgiGpuOverlay *sgi_gpu_overlay_new(SgiGpu *gpu);
/* Waits for every queued pass. */
void sgi_gpu_overlay_free(SgiGpuOverlay *ov);
/* Returns when every pass queued so far has called its done. */
void sgi_gpu_overlay_quiesce(SgiGpuOverlay *ov);

/*
 * Copy what a pass over count windows, last on top, reads: the frames' data
 * lasts only until the next get_windows(). Main loop. NULL: cannot be drawn.
 */
SgiGpuOverlayJob *sgi_gpu_overlay_prepare(SgiGpuOverlay *ov, uint32_t width,
                                          uint32_t height,
                                          const SgiGpuOverlayWindow *win,
                                          uint32_t count);
void sgi_gpu_overlay_job_free(SgiGpuOverlayJob *job);
/*
 * Draw job over frame on a worker thread, which runs done(opaque, ok) once
 * the GPU is done. Any thread; spends job. False: done will not be called.
 */
bool sgi_gpu_overlay_run(SgiGpuOverlay *ov, SgiGpuOverlayJob *job,
                         SgiGpuFrame *frame,
                         void (*done)(void *opaque, bool ok), void *opaque);

#endif
