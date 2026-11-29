/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * C interface of the R300 graphics engine: its constructor and the entries
 * that name its own types. Everything else (write, read, pump, events,
 * state, lent memory) is iris_engine.h, whose call contract applies. Kept in
 * step with src/ffi.rs by tools/check-header.
 */

#ifndef ATI_R300_H
#define ATI_R300_H

#include <stddef.h>
#include <stdint.h>

#include "iris_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The R300 configuration: the shared part, then the board's. */
typedef struct AtiR300Config {
    IrisEngineConfig common;
    uint64_t reserved[2];
} AtiR300Config;

/*
 * Start an engine. Free it with iris_engine_free. The board memory must be
 * lent (common.lent_ptr and lent_len, 8-aligned whole words): the engine
 * draws in it and reports what it wrote through iris_engine_drain_dirty. A
 * GPU unit that was asked for and cannot be opened is an error, not the
 * CPU. NULL on bad arguments or that error (the reason goes to the log).
 */
IrisEngine *ati_r300_new(const AtiR300Config *cfg, const IrisEngineHost *host);

/* Bring the pixels of a box (corners included) current for a CPU reader. */
int ati_r300_observe(IrisEngine *h, int32_t x0, int32_t y0, int32_t x1,
                     int32_t y1);

/*
 * Copy head 0 or 1's picture into buf (cap 32-bit words): 0x00RRGGBB a pixel (as sgi_odyssey_scanout),
 * row by row from the top. *w and *hgt are set to the frame's size: 0 by 0
 * while the head is off or its mode is refused (OK, nothing copied; the
 * reason is an event note), or the size needed when cap is too small (ERROR,
 * nothing copied). FAULT on a faulted engine.
 */
int ati_r300_scanout(IrisEngine *h, uint32_t head, uint32_t *buf, size_t cap,
                     uint32_t *w, uint32_t *hgt);

#ifdef __cplusplus
}
#endif

#endif
