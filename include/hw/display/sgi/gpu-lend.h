/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Lending a board's GPU-composed picture to display-shm: the frames, the
 * slots they fill, the check against the CPU resolve. The board supplies
 * what is specific to it, how to queue one compose
 * (hw/misc/sgi-*-scanout-gpu.c).
 */
#ifndef HW_DISPLAY_SGI_GPU_LEND_H
#define HW_DISPLAY_SGI_GPU_LEND_H

#include "hw/display/sgi-gpu.h"
#include "hw/display/sgi/scanout.h"

typedef struct SgiGpuLend SgiGpuLend;

typedef struct SgiGpuLendBoard {
    /* Whether a compose can be queued now. Main loop. */
    bool (*usable)(void *opaque);
    /*
     * Queue a compose of the board's picture into frame and call
     * done(done_opaque, ok) once the GPU has finished, from any thread. The
     * board must keep what the compose reads until then. RESIZING and FAILED
     * queue nothing and never call done: the first is a mode change in
     * progress, the second a board or GPU failure the board has reported.
     * Main loop.
     */
    DShmCompose (*compose)(void *opaque, SgiGpuFrame *frame,
                           void (*done)(void *done_opaque, bool ok),
                           void *done_opaque);
    /* No compose is running or will call done after this returns. */
    void (*quiesce)(void *opaque);
    /* Optional: as SGIScanoutGpuOps.pre_sample. */
    void (*pre_sample)(void *opaque, bool cpu, bool gpu);
} SgiGpuLendBoard;

/*
 * Compose so's picture on gpu for viewers that import GPU images. who names
 * the board in messages. With SGI_GPU_SCANOUT_VERIFY set, every composed frame
 * is compared with the scanout's CPU resolve of the same moment and the
 * differing words are counted and reported when the glue is freed.
 */
SgiGpuLend *sgi_gpu_lend_new(SGIScanout *so, SgiGpu *gpu, const char *who,
                             const SgiGpuLendBoard *board, void *opaque);
/* After the scanout's cleanup, which waits for any compose still running. */
void sgi_gpu_lend_free(SgiGpuLend *g);

#endif
