/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What a QEMU shell around a shared board engine (sgi-engine) needs
 * besides its own registers: the engine's guest-memory callbacks, its log,
 * the quiesce and wait loops the engine's call contract leaves to the shell,
 * and its state as a migration blob. The contract is in iris_engine.h.
 */
#ifndef HW_DISPLAY_SGI_ENGINE_HOST_H
#define HW_DISPLAY_SGI_ENGINE_HOST_H

#include "system/memory.h"
#include "iris_engine.h"

typedef struct SGIEngineCpuLog SGIEngineCpuLog;

typedef struct SGIEngineHostCtx {
    /* The bus address space the board's DMA reaches. */
    AddressSpace *as;
    /* The engine's notify hook: only schedules a bottom half. */
    void (*notify)(void *opaque);
    /*
     * Optional: the engine's reads and writes through the bus the board
     * masters, which may reach MMIO. Called on the calling thread, inside
     * an engine call, with the big lock held. 0 on success. A board whose
     * engine runs on its own thread leaves them NULL, and the RAM callbacks
     * serve.
     */
    int (*bus_read)(void *opaque, uint64_t addr, uint8_t *buf, size_t len);
    int (*bus_write)(void *opaque, uint64_t addr, const uint8_t *buf,
                     size_t len);
    /* Optional: a run of guest bytes the engine read, for a trace. */
    void (*dma_read)(void *opaque, uint64_t addr, const uint8_t *buf,
                     size_t len);
    /* Optional: the log sgi_engine_host_cpu_wrote reads. */
    SGIEngineCpuLog *cpu_log;
    void *opaque;
} SGIEngineHostCtx;

/*
 * Fill host for iris_*_new. Its RAM callbacks reach guest RAM only, without
 * the big lock, and refuse MMIO and unmapped space.
 */
void sgi_engine_host_init(IrisEngineHost *host, SGIEngineHostCtx *ctx);

/*
 * A board whose engine copies a lot of guest RAM can lend it as host memory
 * instead of one bus access per copy: set the board configuration's
 * ram_map, ram_dirty and ram_unmap to these, with the host's user as their
 * user. A borrow is made, written and ended on the thread that runs the
 * engine call, inside it, and needs no lock but RCU. map lends up to *len
 * bytes of writable RAM at a bus address and sets *len to what it lent; the
 * engine reports the byte ranges it stored to with dirty before it ends the
 * borrow with unmap.
 */
uint8_t *sgi_engine_host_ram_map(void *user, uint64_t addr, size_t *len,
                                 void **token);
void sgi_engine_host_ram_dirty(void *user, void *token, size_t off,
                               size_t len);
void sgi_engine_host_ram_unmap(void *user, void *token);

/*
 * For a board whose engine runs a thread of its own that calls the RAM
 * callbacks above: set the board configuration's thread_enter and
 * thread_leave to these, so the thread is registered with RCU while it runs.
 */
void sgi_engine_host_thread_enter(void *user);
void sgi_engine_host_thread_leave(void *user);

/*
 * The CPU's stores to the guest RAM that starts at bus address 0 of as, for an
 * engine that keeps copies of RAM pages (a GPU's) and must learn which went
 * stale. It is QEMU's VGA dirty client, the one a device may use, so nothing
 * else may read that client for this RAM. QEMU does not tell the CPU's stores
 * from the devices' and the engine's own: an engine that wrote a page sees it
 * in the next report. The first report is all of RAM, which the engine does
 * not know yet.
 *
 * QEMU's dirty log is for the big lock's thread, so collect moves its bits
 * into the log there, and take hands them to the engine's thread, which has
 * no big lock. A shell collects before it queues work that reads RAM the CPU
 * may have written.
 */
SGIEngineCpuLog *sgi_engine_cpu_log_new(AddressSpace *as, Error **errp);
void sgi_engine_cpu_log_free(SGIEngineCpuLog *log);
/* Big lock held: take QEMU's dirty bits of the RAM into the log. */
void sgi_engine_cpu_log_collect(SGIEngineCpuLog *log);
/* RAM changed under the log (a migration load): report all of it. */
void sgi_engine_cpu_log_reset(SGIEngineCpuLog *log);
/*
 * Any thread: move up to cap runs of pages collected since the last call into
 * out, ascending bus addresses, page aligned, whole maximal runs. What does
 * not fit stays for the next call; a count below cap says there is no more.
 */
size_t sgi_engine_cpu_log_take(SGIEngineCpuLog *log, IrisEngineRun *out,
                               size_t cap);
/* take and collect through a board configuration's cpu_wrote and cpu_sync. */
size_t sgi_engine_host_cpu_wrote(void *user, IrisEngineRun *out, size_t cap);
void sgi_engine_host_cpu_sync(void *user);

/* Send the engine's log to QEMU's. Once a process, however many boards. */
void sgi_engine_log_init(void);

/*
 * Run the engine's wait loop: wait for its CPU work, giving it the frames
 * and time it stalls on, for at most budget_ns of host time. False if it
 * is still busy then or has faulted.
 */
bool sgi_engine_wait_idle(IrisEngine *e, int64_t budget_ns);

/*
 * Quiesce before a snapshot, a reset or a VM stop: wait up to budget_ns of
 * host time for the engine to finish and park its workers. False, with
 * errp set, if it did not or has faulted.
 */
bool sgi_engine_quiesce(IrisEngine *e, int64_t budget_ns, Error **errp);

/*
 * Tell QEMU's dirty tracking which blocks of the memory lent to the engine
 * it wrote since the last call. runs is scratch for the engine's answer,
 * big enough for every block of mr.
 */
void sgi_engine_sync_dirty(IrisEngine *e, MemoryRegion *mr,
                           IrisEngineRun *runs, size_t cap);

/* The engine's state, as a blob the shell stores in its VMState. */
bool sgi_engine_save(IrisEngine *e, GByteArray *out, Error **errp);
/* Load a blob sgi_engine_save made. After a failure, reset the engine. */
bool sgi_engine_load(IrisEngine *e, const uint8_t *data, size_t len,
                     Error **errp);

#endif
