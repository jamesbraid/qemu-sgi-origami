/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Imported from syunnPC/qemu-system-ia64; see target/ia64/README.rst.
 * The ALAT store log: each CPU logs its recent stores, the others replay them.
 */
#ifndef IA64_ALAT_LOG_H
#define IA64_ALAT_LOG_H

/* Stores a CPU remembers exactly; a reader further behind goes by granule. */
#define IA64_ALAT_STORE_LOG 1024
/* RAM granules (address modulo 64 GiB) whose last store a CPU remembers. */
#define IA64_ALAT_GRANULE_BITS 24
#define IA64_ALAT_GRANULES 4096

#define IA64_ALAT_LOG_ANY 0            /* size 0: range unknown */
#define IA64_ALAT_LOG_NONE UINT64_MAX  /* ram_addr: no RAM changed */

typedef struct IA64AlatLog {
    /*
     * Single-writer store sequence, kept across CPU resets and not migrated.
     * Odd denotes an in-progress store; even denotes a completed/canceled one.
     */
    uint64_t sequence;
    /* Backing RAM address of each recent store, indexed by sequence / 2. */
    struct {
        uint64_t ram_addr;
        uint32_t size;
    } slot[IA64_ALAT_STORE_LOG];
    /*
     * The odd sequence of the last store to each granule, and of the last one
     * whose range is unknown. They only grow, so a reader any distance behind
     * can tell whether a store it has not seen was to a granule.
     */
    uint64_t granule_last[IA64_ALAT_GRANULES];
    uint64_t any_last;
} IA64AlatLog;

/* A reader's ALAT: drop what a store of [ram, ram + size) hits. */
typedef struct IA64AlatSink {
    void *opaque;
    bool (*store)(void *opaque, uint64_t ram, uint64_t size);
    /* Drop the entries ia64_alat_log_touched() reports for @log and @seen. */
    bool (*lapped)(void *opaque, const IA64AlatLog *log, uint64_t seen);
} IA64AlatSink;

/*
 * Whether @log holds a store after @seen to a granule of [ram, ram + size);
 * true if the range is unknown (@ram is UINT64_MAX).
 */
bool ia64_alat_log_touched(const IA64AlatLog *log, uint64_t seen,
                           uint64_t ram, uint64_t size);

/*
 * Open a store: @peers is false for a lone CPU, @probed whether the probe
 * mapped the page, @ram what it hit. An unmapped page logs no change.
 */
void ia64_alat_log_begin(IA64AlatLog *log, bool peers, bool probed,
                         uint64_t ram, uint32_t size);
/* Close it; @changed is false if the store wrote nothing. */
void ia64_alat_log_end(IA64AlatLog *log, bool changed);
/*
 * Replay what @log holds beyond *@seen into @sink and advance *@seen; true if
 * the reader must drop its whole table. *@lost is set if an entry was lost.
 */
bool ia64_alat_log_replay(const IA64AlatLog *log, uint64_t *seen,
                          const IA64AlatSink *sink, bool *lost);

#endif
