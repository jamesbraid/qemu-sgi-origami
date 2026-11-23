/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Imported from syunnPC/qemu-system-ia64; see target/ia64/README.rst.
 * The ALAT store log: each CPU logs its recent stores, the others replay them.
 */
#ifndef IA64_ALAT_LOG_H
#define IA64_ALAT_LOG_H

/* Completed stores a CPU remembers for others; more behind means clear all. */
#define IA64_ALAT_STORE_LOG 1024

#define IA64_ALAT_LOG_ANY 0            /* size 0: range unknown */
#define IA64_ALAT_LOG_NONE UINT64_MAX  /* pa: the scope changed no memory */

typedef struct IA64AlatLog {
    /*
     * Single-writer store sequence, kept across CPU resets and not migrated.
     * Odd denotes an in-progress store; even denotes a completed/canceled one.
     */
    uint64_t sequence;
    /* Physical range of each recent store, indexed by sequence / 2. */
    struct {
        uint64_t pa;
        uint32_t size;
    } slot[IA64_ALAT_STORE_LOG];
} IA64AlatLog;

/* A reader's ALAT: drop what a store of [pa, pa + size) hits. */
typedef struct IA64AlatSink {
    void *opaque;
    bool (*store)(void *opaque, uint64_t pa, uint64_t size);
} IA64AlatSink;

/*
 * Open a store of @size bytes. @peers is false for a lone CPU, @probed whether
 * the nonfaulting probe mapped the page, @pa what it hit.
 */
void ia64_alat_log_begin(IA64AlatLog *log, bool peers, bool probed,
                         uint64_t pa, uint32_t size);
/* Close it; @changed is false if the store wrote nothing. */
void ia64_alat_log_end(IA64AlatLog *log, bool changed);
/*
 * Replay what @log holds beyond *@seen into @sink and advance *@seen; true if
 * the reader must drop its whole table. *@lost is set if an entry was lost.
 */
bool ia64_alat_log_replay(const IA64AlatLog *log, uint64_t *seen,
                          const IA64AlatSink *sink, bool *lost);

#endif
