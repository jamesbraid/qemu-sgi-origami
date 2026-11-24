/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * C interface of the Cobalt rendering engine (SGI Visual Workstation): its
 * constructor and the aperture entry. Everything else (write, read, pump,
 * events, state) is iris_engine.h, whose call contract applies. Kept in step
 * with src/ffi.rs by tools/check-header.
 */

#ifndef COBALT_ENGINE_PENDING_H
#define COBALT_ENGINE_PENDING_H

#include <stddef.h>
#include <stdint.h>

#include "iris_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The Cobalt configuration: the shared part, then the board's. */
typedef struct CobaltEnginePendingConfig {
    IrisEngineConfig common;
    /* A file that gets every guest write, node and stop; NULL for none. */
    const char *trace_path;
    /* How many writes of each CPU window run the trace shows the value of. */
    uint32_t aperture_values;
} CobaltEnginePendingConfig;

/*
 * Start an engine. Free it with iris_engine_free. It reaches the guest
 * through host->bus_read and bus_write on the calling thread, and runs each
 * register write's work before the write returns. NULL on bad arguments or
 * a trace file that cannot be created (the reason goes to the log).
 */
IrisEngine *cobalt_engine_pending_new(const CobaltEnginePendingConfig *cfg,
                                      const IrisEngineHost *host);

/*
 * A CPU access to buffer id through its aperture window: len bytes at window
 * offset off, read into buf or, when write is not 0, stored from it. ERROR
 * where the buffer does not back the access (reads give zeros there, stores
 * are dropped).
 */
int cobalt_engine_pending_aperture(IrisEngine *h, uint32_t id, uint64_t off,
                                   uint8_t *buf, size_t len, int write);

#ifdef __cplusplus
}
#endif

#endif
