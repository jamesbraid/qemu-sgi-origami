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

/* Most threads x-render-threads may name. */
#define IRIS_COBALT_MAX_RENDER_THREADS 8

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
    /* Threads that draw triangles tile by tile; 0 draws on one. */
    uint32_t render_threads;
    /* Non-zero: markers complete on submission; needs the GPU back end. */
    uint32_t lazy_writeback;
    /*
     * Optional: set the interrupt line from the thread that moved it, with the
     * host's user: nonzero when it did, zero to have the engine post an event
     * for the pump instead. Runs on the engine's thread, or on a caller inside
     * a write, and must not need the big lock. Pair it with
     * sgi_cobalt_irq_sync wherever the shell sets the line itself.
     */
    int (*irq_deliver)(void *user, int level);
} IrisCobaltConfig;

/*
 * What the GPU back end has done: primitives recorded, draws routed to the CPU
 * (cpu, always 0), batches and pool pages.
 */
typedef struct IrisCobaltGpuStats {
    uint64_t recorded;
    uint64_t cpu;
    uint64_t batches;
    uint64_t loaded;
    uint64_t reused;
    uint64_t written_back;
} IrisCobaltGpuStats;

/*
 * Start an engine. Free it with iris_engine_free. It reaches the guest
 * through host->bus_read and bus_write on the calling thread, and runs each
 * register write's work before the write returns. With common.mode 1 it runs
 * on a thread of its own instead: a write that starts a walk of the packet
 * queue, and the pump's look at a waiting node, return at once and the walk
 * runs there; every other access waits for it first. The guest is then
 * reached through ram_read and ram_write only (bus_read and bus_write are
 * not called) and the notify hook says when the walk is done. common.gpu asks
 * for the 3D triangle back end on a GPU device opened here: it needs mode 1,
 * and a library built without it refuses. NULL on bad
 * arguments, a trace file that cannot be created or a GPU back end that cannot
 * be started (the reason goes to the log).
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

/*
 * Call set(user, level) with the line as the engine's interrupt word gives it,
 * in order with irq_deliver's sets: whichever of them ran last read the word
 * last. For the shell's pump and reset, which hold the big lock.
 */
int sgi_cobalt_irq_sync(IrisEngine *h, void (*set)(void *user, int level),
                        void *user);

/* The doorbell, the register page, the processor's counters, the tiles. */
int sgi_cobalt_doorbell(IrisEngine *h, uint64_t off);
int sgi_cobalt_pool_tiles(IrisEngine *h, uint64_t *gen, uint32_t *bytes,
                          uint64_t *bases, size_t n);
int sgi_cobalt_pool_locate(IrisEngine *h, uint64_t off, uint64_t *addr,
                           uint64_t *run);
int sgi_cobalt_fifo_stats(IrisEngine *h, uint64_t *out);
int sgi_cobalt_page(IrisEngine *h, uint32_t *page, int poll);

/*
 * The process-wide draw, drain and aperture counters: the first n words go
 * to out, the number of counters is returned; sgi_cobalt_prof_name gives each
 * its name, NULL past the last.
 */
size_t sgi_cobalt_prof_stats(uint64_t *out, size_t n);
const char *sgi_cobalt_prof_name(size_t i);

/*
 * The GPU back end's counters, after the engine's thread has finished what is
 * queued. ERROR where the engine has no GPU back end.
 */
int sgi_cobalt_gpu_stats(IrisEngine *h, IrisCobaltGpuStats *out);

/*
 * Where the GPU back end's time went, 20 words: nanoseconds the render side
 * spent in all, recording, running batches, then reading pages from guest RAM,
 * hashing, uploading, submitting, waiting for the GPU, reading pages back,
 * diffing and writing them to guest RAM; bytes uploaded and written back;
 * pages asked for; batches closed by a hazard, a buffer change, a full batch,
 * the engine, an empty FIFO and a table rewrite. ERROR where there is no GPU
 * back end.
 */
int sgi_cobalt_gpu_phases(IrisEngine *h, uint64_t *out);

/*
 * Tell the engine the plane Arsenic's registers describe now (n words, plane
 * in the Arsenic crate), or, with NULL, that there is none: head 0's
 * compose_into draws it. ERROR on a short plane.
 */
int sgi_cobalt_set_plane(IrisEngine *h, const uint32_t *words, size_t n);

/*
 * Before the CPU composes the plane from guest RAM: wait until the pages
 * queued draws store to are drawn.
 */
int sgi_cobalt_settle_stale(IrisEngine *h);

/*
 * Frames the GPU back end has composed for a display so far. ERROR where
 * there is no GPU back end.
 */
int sgi_cobalt_gpu_composed(IrisEngine *h, uint64_t *out);

/*
 * Test hook: fail the next GPU batch (1 submission, 2 wait, 3 lost device), or
 * with 4 lose the device now. ERROR without a GPU back end or for another kind.
 */
int sgi_cobalt_test_gpu_fault(IrisEngine *h, uint32_t kind);

#ifdef __cplusplus
}
#endif

#endif
