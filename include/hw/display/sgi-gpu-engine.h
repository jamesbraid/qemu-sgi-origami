/*
 * A board engine on the SGI GPU device and its frame lent to display images.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef HW_DISPLAY_SGI_GPU_ENGINE_H
#define HW_DISPLAY_SGI_GPU_ENGINE_H

#include "sgi_cobalt.h"
#include "sgi_kona.h"
#include "sgi_mgras.h"
#include "sgi_odyssey.h"
#include "ati_r300.h"
#include "hw/display/sgi-gpu.h"
#include "ui/display-shm.h"

typedef struct SgiGpuEngineLend SgiGpuEngineLend;

/* sgi_odyssey_new() on gpu's device, waiting for it to open; NULL if not. */
IrisEngine *sgi_gpu_vpro_engine_new(const IrisVproConfig *cfg,
                                    const IrisEngineHost *host, SgiGpu *gpu);

/* As sgi_odyssey_new() for ati_r300_new(), so two pipes share one GPU. */
IrisEngine *sgi_gpu_ati_r300_engine_new(const AtiR300Config *cfg,
                                        const IrisEngineHost *host,
                                        SgiGpu *gpu);

/* As sgi_odyssey_new() for sgi_cobalt_new(), with the 3D triangle back end. */
IrisEngine *sgi_gpu_cobalt_engine_new(const IrisCobaltConfig *cfg,
                                      const IrisEngineHost *host, SgiGpu *gpu);

/* As sgi_odyssey_new() for sgi_kona_new(). */
IrisEngine *sgi_gpu_kona_engine_new(const IrisKonaConfig *cfg,
                                    const IrisEngineHost *host, SgiGpu *gpu);

/* As sgi_gpu_vpro_engine_new() for sgi_mgras_new(). */
IrisEngine *sgi_gpu_mgras_engine_new(const IrisMgrasConfig *cfg,
                                     const IrisEngineHost *host, SgiGpu *gpu);

/* Changes whenever the VPro engine's picture may have; 0 if not a VPro's. */
uint64_t sgi_gpu_vpro_frame_generation(IrisEngine *engine);

/* Before freeing engine: stop telling it of a device loss. */
void sgi_gpu_unwatch_engine(SgiGpu *gpu, IrisEngine *engine);
/* Lend engine's head 0; gpu is the device the engine was built on. */
SgiGpuEngineLend *sgi_gpu_vpro_lend_new(IrisEngine *engine, SgiGpu *gpu);
/* As sgi_gpu_vpro_lend_new for a KONA engine. */
SgiGpuEngineLend *sgi_gpu_kona_lend_new(IrisEngine *engine, SgiGpu *gpu);
/* As sgi_gpu_vpro_lend_new for an MGRAS engine. */
SgiGpuEngineLend *sgi_gpu_mgras_lend_new(IrisEngine *engine, SgiGpu *gpu);
/* As sgi_gpu_vpro_lend_new for a Cobalt engine (Arsenic's plane, head 0). */
SgiGpuEngineLend *sgi_gpu_cobalt_lend_new(IrisEngine *engine, SgiGpu *gpu);
/* Before freeing the engine: later updates find nothing to lend. */
void sgi_gpu_engine_lend_detach(SgiGpuEngineLend *l);
/* Waits for every queued compose. */
void sgi_gpu_engine_lend_free(SgiGpuEngineLend *l);
/* Returns when every compose queued so far has called its done. */
void sgi_gpu_engine_lend_quiesce(SgiGpuEngineLend *l);
/* Changes whenever the engine's picture may have; waits for nothing. */
uint64_t sgi_gpu_engine_lend_generation(const SgiGpuEngineLend *l);
/* The engine's picture size without composing; false with no video mode. */
bool sgi_gpu_engine_lend_size(const SgiGpuEngineLend *l, uint32_t *w,
                              uint32_t *h);
/*
 * The engine draws its picture into frame. RESIZING: none, or of another
 * size; FAILED: the engine or the GPU could not. Neither runs done.
 */
DShmCompose sgi_gpu_engine_lend_compose(SgiGpuEngineLend *l, SgiGpuFrame *frame,
                                        uint64_t *generation,
                                        void (*done)(void *opaque, bool ok),
                                        void *opaque);
/*
 * Read the engine's picture (0x00RRGGBB) into out, cap words, on the worker;
 * done runs there. False: *w, *h hold its size. One at a time, out kept.
 */
bool sgi_gpu_engine_lend_readback(SgiGpuEngineLend *l, uint32_t *out,
                                  size_t cap, uint32_t *w, uint32_t *h,
                                  void (*done)(void *opaque, bool ok),
                                  void *opaque);
/* Frames composed for display images so far. */
uint64_t sgi_gpu_engine_lend_frames(const SgiGpuEngineLend *l);

#endif
