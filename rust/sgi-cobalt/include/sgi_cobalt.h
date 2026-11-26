/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * C interface of the Cobalt rendering engine (SGI Visual Workstation): its
 * constructor and the aperture entry. Everything else (write, read, pump,
 * events, state) is iris_engine.h, whose call contract applies. Kept in step
 * with src/ffi.rs by tools/check-header.
 */

#ifndef SGI_COBALT_H
#define SGI_COBALT_H

#include <stddef.h>
#include <stdint.h>

#include "iris_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The Cobalt configuration: the shared part, then the board's. */
typedef struct IrisCobaltConfig {
    IrisEngineConfig common;
    /* A file that gets every guest write, node and stop; NULL for none. */
    const char *trace_path;
    /* How many writes of each CPU window run the trace shows the value of. */
    uint32_t aperture_values;
    /*
     * Optional: lend guest RAM to the engine for one call at a time. All three
     * or none; they run on the thread that runs the call (the engine's own, in
     * threaded mode), must not need the big lock, and get the host's user.
     * ram_map lends up to *len bytes of writable
     * RAM at a bus address, sets *len to what it lent and *token to the borrow,
     * and returns NULL for anything but RAM. The engine reports the byte ranges
     * it stored with ram_dirty, then ends the borrow with ram_unmap.
     */
    uint8_t *(*ram_map)(void *user, uint64_t addr, size_t *len, void **token);
    void (*ram_dirty)(void *user, void *token, size_t off, size_t len);
    void (*ram_unmap)(void *user, void *token);
    /*
     * Optional: run on the engine's own thread as it starts and before it
     * ends, with the host's user, for a shell whose callbacks need the thread
     * registered.
     */
    void (*thread_enter)(void *user);
    void (*thread_leave)(void *user);
    /*
     * Optional: for the GPU back end, which keeps copies of RAM pages. Moves up
     * to cap runs of guest RAM the CPU wrote since the last call into out
     * (offset is a bus address, runs are whole pages, ascending) and returns
     * how many; a count below cap says no more. The runs include pages the
     * engine itself stored to. The first call reports all of RAM. Called on the
     * engine's thread, with the host's user.
     */
    size_t (*cpu_wrote)(void *user, IrisEngineRun *out, size_t cap);
    /*
     * Optional, with cpu_wrote: called on the calling thread, with the big
     * lock, before the engine queues work that may read RAM the CPU wrote, so
     * the log is current when the engine's thread asks.
     */
    void (*cpu_sync)(void *user);
} IrisCobaltConfig;

/*
 * Start an engine. Free it with iris_engine_free. It reaches the guest
 * through host->bus_read and bus_write on the calling thread, and runs each
 * register write's work before the write returns. With common.mode 1 it runs
 * on a thread of its own instead: a write that starts a walk of the packet
 * queue, and the pump's look at a waiting node, return at once and the walk
 * runs there; every other access waits for it first. The guest is then
 * reached through ram_read and ram_write only (bus_read and bus_write are
 * not called) and the notify hook says when the walk is done. NULL on bad
 * arguments or a trace file that cannot be created (the reason goes to the
 * log).
 */
IrisEngine *sgi_cobalt_new(const IrisCobaltConfig *cfg,
                            const IrisEngineHost *host);

/*
 * A CPU access to buffer id through its aperture window: len bytes at window
 * offset off, read into buf or, when write is not 0, stored from it. ERROR
 * where the buffer does not back the access (reads give zeros there, stores
 * are dropped).
 */
int sgi_cobalt_aperture(IrisEngine *h, uint32_t id, uint64_t off,
                        uint8_t *buf, size_t len, int write);

#ifdef __cplusplus
}
#endif

#endif
