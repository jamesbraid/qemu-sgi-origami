/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Imported from syunnPC/qemu-system-ia64; see target/ia64/README.rst.
 * The ALAT store log, split out of alat.c so tests can drive it directly.
 */

#include "qemu/osdep.h"
#include "qemu/atomic.h"
#include "alat-log.h"

uint64_t ia64_alat_granules(uint64_t ram, uint64_t size)
{
    if (ram == UINT64_MAX || size == 0) {
        return UINT64_MAX;
    }
    return UINT64_C(1) << ((ram >> 30) & 63) |
           UINT64_C(1) << (((ram + size - 1) >> 30) & 63);
}

/* Lapped: drop the entries in a granule written since @seen, or false. */
static bool ia64_alat_log_replay_chunks(const IA64AlatLog *log, uint64_t seen,
                                        const IA64AlatSink *sink, bool *lost)
{
    uint64_t first = seen / 2 / IA64_ALAT_STORE_LOG, last, c, mask = 0;

    last = (qatomic_load_acquire(&log->sequence) + 1) / 2 /
           IA64_ALAT_STORE_LOG;
    if (last - first >= IA64_ALAT_CHUNKS - 1) {
        return false;
    }
    for (c = first; c <= last; c++) {
        mask |= qatomic_read(&log->chunk_mask[c % IA64_ALAT_CHUNKS]);
    }
    smp_rmb();          /* the mask reads above, then the lap recheck */
    last = (qatomic_load_acquire(&log->sequence) + 1) / 2 /
           IA64_ALAT_STORE_LOG;
    if (last - first >= IA64_ALAT_CHUNKS - 1) {
        return false;
    }
    if (sink->granules(sink->opaque, mask)) {
        *lost = true;
    }
    return true;
}

/* Log the range before publishing the odd sequence, so others know it. */
void ia64_alat_log_begin(IA64AlatLog *log, bool peers, bool probed,
                         uint64_t ram, uint32_t size)
{
    uint64_t sequence = qatomic_read(&log->sequence);
    unsigned slot = (sequence / 2) % IA64_ALAT_STORE_LOG;

    g_assert(!(sequence & 1));
    if (!peers || !size) {
        ram = 0;
        size = IA64_ALAT_LOG_ANY;
    } else if (!probed) {
        /* A store whose page would fault writes nothing. */
        ram = IA64_ALAT_LOG_NONE;
    }
    if (peers) {
        uint64_t *mask = &log->chunk_mask[sequence / 2 / IA64_ALAT_STORE_LOG %
                                          IA64_ALAT_CHUNKS];
        uint64_t bits = ram == IA64_ALAT_LOG_NONE ? 0 :
                        ia64_alat_granules(ram, size);

        /* A chunk's first store restarts its mask; readers recheck laps. */
        qatomic_set(mask, ((sequence / 2) % IA64_ALAT_STORE_LOG ?
                           qatomic_read(mask) : 0) | bits);
    }
    qatomic_set(&log->slot[slot].ram_addr, ram);
    qatomic_set(&log->slot[slot].size, size);
    /* The log slot is visible before the odd sequence that names it, */
    smp_wmb();
    qatomic_set(&log->sequence, sequence + 1);
    /* and the odd sequence before the faultable RAM store. */
    smp_wmb();
}

/* Publish completion; a canceled scope changed no memory, so say so. */
void ia64_alat_log_end(IA64AlatLog *log, bool changed)
{
    uint64_t sequence = qatomic_read(&log->sequence);
    unsigned slot = (sequence / 2) % IA64_ALAT_STORE_LOG;

    g_assert(sequence & 1);
    if (!changed) {
        qatomic_set(&log->slot[slot].ram_addr, IA64_ALAT_LOG_NONE);
        qatomic_set(&log->slot[slot].size, 1);
    }
    /* Publish completion only after the RAM store is visible. */
    qatomic_store_release(&log->sequence, sequence + 1);
}

bool ia64_alat_log_replay(const IA64AlatLog *log, uint64_t *seen_p,
                          const IA64AlatSink *sink, bool *lost)
{
    uint64_t seq = qatomic_load_acquire(&log->sequence);
    uint64_t seen = *seen_p, count, k;
    unsigned inflight;
    bool clear = false;

    if (seq == seen) {
        return false;
    }
    /* An odd sequence has logged its range; replay it, and again later. */
    inflight = seq & 1;
    seq &= ~1ULL;
    count = (seq - seen) / 2 + inflight;
    if (count > IA64_ALAT_STORE_LOG) {
        clear = !ia64_alat_log_replay_chunks(log, seen, sink, lost);
        count = 0;
    }
    for (k = 0; !clear && k < count; k++) {
        unsigned slot = ((seen / 2) + k) % IA64_ALAT_STORE_LOG;
        uint64_t ram = qatomic_read(&log->slot[slot].ram_addr);
        uint32_t size = qatomic_read(&log->slot[slot].size);

        if (size == IA64_ALAT_LOG_ANY) {
            clear = true;
        } else if (ram != IA64_ALAT_LOG_NONE &&
                   sink->store(sink->opaque, ram, size)) {
            *lost = true;
        }
    }
    /*
     * A writer that lapped the log while we read it: replay is unsafe.
     * It fills slot seen/2 for store seen/2 + LOG before it publishes the
     * odd sequence, so even a completed count of LOG may have lost it.
     */
    if (!clear && count) {
        smp_rmb();          /* the slot reads above, then the recheck */
        if ((qatomic_load_acquire(&log->sequence) + 1) / 2 - seen / 2 >=
            IA64_ALAT_STORE_LOG) {
            clear = !ia64_alat_log_replay_chunks(log, seen, sink, lost);
        }
    }
    *seen_p = seq;
    return clear;
}
