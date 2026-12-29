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

/*
 * A monitor on the VGA connector's DDC pad (and the primary DAC), on the DVI
 * connector's (and the second DAC), or on the first of a board's two DVI-I
 * connectors (the DVI pad and the primary DAC).
 */
#define ATI_R300_MONITOR_VGA 1
#define ATI_R300_MONITOR_DVI 2
#define ATI_R300_MONITOR_DVI_DAC1 4

/* The chip: an R350 (R3XX), an R420 or a plain R300. */
#define ATI_R300_CHIP_R3XX 0
#define ATI_R300_CHIP_R420 1
#define ATI_R300_CHIP_R300 2

/* The R300 configuration: the shared part, then the board's. */
typedef struct AtiR300Config {
    IrisEngineConfig common;
    uint64_t monitor;
    uint64_t chip;
    /* Whether the bus translates addr, without an access; NULL if unknown. */
    int (*bus_probe)(void *user, uint64_t addr);
    void *probe_user;
} AtiR300Config;

/*
 * Start an engine. Free it with iris_engine_free. The board memory must be
 * lent (common.lent_ptr and lent_len, 8-aligned whole words): the engine
 * draws in it and reports what it wrote through iris_engine_drain_dirty. A
 * GPU unit that was asked for and cannot be opened is an error, not the
 * CPU. NULL on bad arguments or that error (the reason goes to the log).
 */
IrisEngine *ati_r300_new(const AtiR300Config *cfg, const IrisEngineHost *host);

/* Make the next GPU engine fail to build a kernel. For qtests only. */
void ati_r300_test_break_kernels(void);

/* Why the last GPU engine was refused a kernel, cleared; 1 if @buf holds it. */
int ati_r300_take_kernel_error(char *buf, size_t len);

/* Bring the pixels of a box (corners included) current for a CPU reader. */
int ati_r300_observe(IrisEngine *h, int32_t x0, int32_t y0, int32_t x1,
                     int32_t y1);

/*
 * A CPU access to board memory through BAR 0: len bytes at aperture offset
 * off, read into buf or, when write is not 0, stored from it, laid out as the
 * surface registers say. ERROR if any of the range is outside the memory
 * (reads give zeros there, stores are dropped).
 */
int ati_r300_aperture(IrisEngine *h, uint64_t off, uint8_t *buf, size_t len,
                      int write);

/*
 * The ranges of BAR 0 that ati_r300_aperture must serve, one per surface
 * slot: out[2n] is the start and out[2n + 1] the end (exclusive), equal where
 * the slot has none. Everything outside them is plain board memory. Call it
 * after the surface registers may have changed. out holds 16 values.
 */
int ati_r300_aperture_spans(IrisEngine *h, uint64_t *out);

/*
 * Copy head 0 or 1's picture into buf (cap 32-bit words): 0x00RRGGBB a pixel (as sgi_odyssey_scanout),
 * row by row from the top. *w and *hgt are set to the frame's size: 0 by 0
 * while the head is off or its mode is refused (OK, nothing copied; the
 * reason is an event note), or the size needed when cap is too small (ERROR,
 * nothing copied). FAULT on a faulted engine.
 */
int ati_r300_scanout(IrisEngine *h, uint32_t head, uint32_t *buf, size_t cap,
                     uint32_t *w, uint32_t *hgt);

/* Head 0 or 1's pixel clock and clocks a frame; both 0 when unknown. */
int ati_r300_timing(IrisEngine *h, uint32_t head, uint32_t *clock_hz,
                    uint64_t *frame_clocks);

/*
 * Where head 0 or 1's hardware cursor image has its top-left corner, in
 * screen pixels from the top left (signed), in *x and *y, and in *on whether
 * the guest has the cursor enabled. ERROR for a NULL output or a head above 1.
 */
int ati_r300_cursor(IrisEngine *h, uint32_t head, int32_t *x, int32_t *y,
                    uint32_t *on);

/* Hold the stream at each doorbell until ati_r300_release; 0 turns it off. */
int ati_r300_set_collect_gate(IrisEngine *h, int on);

/* The register an access at off reaches: MM_DATA stands for MM_INDEX's. */
uint32_t ati_r300_reach(IrisEngine *h, uint32_t off);

/* Move device time for a read of a head timing register; runs nothing. */
int ati_r300_set_time(IrisEngine *h, uint64_t now_ns);

/* 1 if only the GPU is left to wait for; the notify hook announces it. */
int ati_r300_gpu_waiting(IrisEngine *h);

/* 1 if a doorbell has rung since the last call, else 0; clears the answer. */
int ati_r300_collect_wanted(IrisEngine *h);

/* The guest stored into board memory here; call before ati_r300_release. */
int ati_r300_guest_stores(IrisEngine *h, uint64_t off, uint64_t len);

/* BAR 0 range draws may have made stale, [out[0], out[1]), 0 0 when none: */
/* trap it and serve it with ati_r300_aperture. out holds 2 values. */
int ati_r300_owned_span(IrisEngine *h, uint64_t *out);

/* Run and parse nothing more until ati_r300_release. */
int ati_r300_hold(IrisEngine *h);

/* The shell has collected: end the hold, so the next pump parses the stream. */
int ati_r300_release(IrisEngine *h);

#ifdef __cplusplus
}
#endif

#endif
