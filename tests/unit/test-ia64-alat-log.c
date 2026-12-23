/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The ALAT store log (target/ia64/arch/alat-log.c) on its own: what a peer
 * replays for each way a store can begin and end. The probe result is an
 * argument, so cases a running guest cannot hold open are reachable here.
 */

#include "qemu/osdep.h"
#include "target/ia64/arch/alat-log.h"

#define ENTRIES 4

typedef struct Reader {
    IA64AlatSink sink;
    uint64_t seen;
    /* Stores to add to @log while it is being replayed, and where. */
    IA64AlatLog *log;
    unsigned inject;
    uint64_t inject_ram;
    struct {
        uint64_t ram;
        uint64_t size;
        bool valid;
    } entry[ENTRIES];
} Reader;

static void stores(IA64AlatLog *log, unsigned n, uint64_t ram)
{
    for (unsigned i = 0; i < n; i++) {
        ia64_alat_log_begin(log, true, true, ram, 8);
        ia64_alat_log_end(log, true);
    }
}

static bool reader_store(void *opaque, uint64_t ram, uint64_t size)
{
    Reader *r = opaque;
    bool hit = false;

    if (r->inject) {
        stores(r->log, r->inject, r->inject_ram);
        r->inject = 0;
    }

    for (int i = 0; i < ENTRIES; i++) {
        if (r->entry[i].valid && ram < r->entry[i].ram + r->entry[i].size &&
            r->entry[i].ram < ram + size) {
            r->entry[i].valid = false;
            hit = true;
        }
    }
    return hit;
}

static bool reader_lapped(void *opaque, const IA64AlatLog *log, uint64_t seen)
{
    Reader *r = opaque;
    bool hit = false;

    for (int i = 0; i < ENTRIES; i++) {
        if (r->entry[i].valid &&
            ia64_alat_log_touched(log, seen, r->entry[i].ram,
                                  r->entry[i].size)) {
            r->entry[i].valid = false;
            hit = true;
        }
    }
    return hit;
}

/* A reader holding entry 0 at 0x1000 and entry 1 at 0x40001000 (8 bytes). */
static void reader_init(Reader *r)
{
    memset(r, 0, sizeof(*r));
    r->sink.opaque = r;
    r->sink.store = reader_store;
    r->sink.lapped = reader_lapped;
    r->entry[0].ram = 0x1000;
    r->entry[1].ram = 0x40001000;
    for (int i = 0; i < 2; i++) {
        r->entry[i].size = 8;
        r->entry[i].valid = true;
    }
}

/* Replay @log into @r: whether the reader must drop its whole table. */
static bool replay(const IA64AlatLog *log, Reader *r, bool *lost)
{
    *lost = false;
    return ia64_alat_log_replay(log, &r->seen, &r->sink, lost);
}

static IA64AlatLog *log_new(void)
{
    return g_new0(IA64AlatLog, 1);
}

/* A completed store removes the entries it overlaps and no others. */
static void test_completed_store_hits_only_its_ram(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    ia64_alat_log_begin(log, true, true, 0x1004, 4);
    ia64_alat_log_end(log, true);
    g_assert_false(replay(log, &r, &lost));
    g_assert_true(lost);
    g_assert_false(r.entry[0].valid);
    g_assert_true(r.entry[1].valid);
    g_assert_cmpuint(r.seen, ==, 2);
}

/* A store in flight is replayed at once, and again once it completes. */
static void test_store_in_flight_is_replayed_twice(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    ia64_alat_log_begin(log, true, true, 0x40001000, 8);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(r.entry[1].valid);
    g_assert_cmpuint(r.seen, ==, 0);
    ia64_alat_log_end(log, true);
    g_assert_false(replay(log, &r, &lost));
    g_assert_cmpuint(r.seen, ==, 2);
}

/* A scope that wrote nothing leaves every entry alone. */
static void test_canceled_store_changes_nothing(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    ia64_alat_log_begin(log, true, true, 0x1000, 8);
    ia64_alat_log_end(log, false);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(lost);
    g_assert_true(r.entry[0].valid);
}

/* A store to something that is not RAM is logged as changing no entry. */
static void test_store_to_non_ram_changes_nothing(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    ia64_alat_log_begin(log, true, true, IA64_ALAT_LOG_NONE, 8);
    ia64_alat_log_end(log, true);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(lost);
    g_assert_true(r.entry[0].valid);
}

/* A range nobody knows costs the reader its whole table. */
static void test_unknown_range_clears_the_reader(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    ia64_alat_log_begin(log, false, true, 0x1000, 8);
    ia64_alat_log_end(log, true);
    g_assert_true(replay(log, &r, &lost));
    reader_init(&r);
    ia64_alat_log_begin(log, true, true, 0x1000, 0);
    ia64_alat_log_end(log, true);
    g_assert_true(replay(log, &r, &lost));
}

/*
 * A store whose page would fault writes nothing: a peer that looks while it
 * is open, or after it aborts, keeps everything, and so does a lap over it.
 */
static void test_store_whose_probe_fails_changes_nothing(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    ia64_alat_log_begin(log, true, false, 0, 8);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(lost);
    ia64_alat_log_end(log, false);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(lost);
    g_assert_true(r.entry[0].valid);
    g_assert_true(r.entry[1].valid);
    reader_init(&r);
    stores(log, 1500, 0x2000);
    ia64_alat_log_begin(log, true, false, 0, 8);
    g_assert_false(replay(log, &r, &lost));
    g_assert_true(r.entry[1].valid);
}

/* The log holds 1023 stores a reader has not seen; a lap drops one granule. */
static void test_lapped_log_drops_the_written_granule(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    stores(log, 1023, 0x2000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(lost);
    g_assert_true(r.entry[0].valid);
    reader_init(&r);
    stores(log, 2, 0x2000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_true(lost);
    g_assert_false(r.entry[0].valid);
    g_assert_true(r.entry[1].valid);
}

/* However far behind the reader is, only a written granule costs it. */
static void test_lap_has_no_bound(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    stores(log, 300000, 0x2000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(r.entry[0].valid);
    g_assert_true(r.entry[1].valid);
    reader_init(&r);
    r.seen = log->sequence;
    stores(log, 1, 0x40002000);
    stores(log, 300000, 0x2000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(r.entry[1].valid);
}

/* A store the reader has already seen does not count in a later lap. */
static void test_lap_ignores_stores_already_seen(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    stores(log, 1, 0x40002000);
    g_assert_false(replay(log, &r, &lost));
    stores(log, 1500, 0x2000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_true(r.entry[1].valid);
}

/* The stores since the reader last looked are all counted, the last too. */
static void test_lap_counts_every_store_since_seen(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    stores(log, 2048, 0x2000);
    stores(log, 100, 0x40002000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(r.entry[0].valid);
    g_assert_false(r.entry[1].valid);
}

/* A store that straddles two granules counts in both. */
static void test_lap_counts_a_store_straddling_granules(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    r.entry[0].ram = 0x3f001000;
    stores(log, 1500, 0x3ffffffc);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(r.entry[0].valid);
    g_assert_false(r.entry[1].valid);
}

/* A writer lapping the log while the reader replays it costs one granule. */
static void test_lap_during_replay_drops_the_written_granule(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    r.log = log;
    r.inject = 1100;
    r.inject_ram = 0x2000;
    stores(log, 10, 0x1000);
    g_assert_false(replay(log, &r, &lost));
    g_assert_false(r.entry[0].valid);
    g_assert_true(r.entry[1].valid);
}

/* A store in flight with an unknown range costs a lapped reader everything. */
static void test_unknown_store_in_flight_counts_in_a_lap(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    stores(log, 1500, 0x2000);
    ia64_alat_log_begin(log, true, true, 0x2000, 0);
    g_assert_true(replay(log, &r, &lost));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/ia64-alat-log/completed-store-hits-only-its-ram",
                    test_completed_store_hits_only_its_ram);
    g_test_add_func("/ia64-alat-log/store-in-flight-is-replayed-twice",
                    test_store_in_flight_is_replayed_twice);
    g_test_add_func("/ia64-alat-log/canceled-store-changes-nothing",
                    test_canceled_store_changes_nothing);
    g_test_add_func("/ia64-alat-log/store-to-non-ram-changes-nothing",
                    test_store_to_non_ram_changes_nothing);
    g_test_add_func("/ia64-alat-log/unknown-range-clears-the-reader",
                    test_unknown_range_clears_the_reader);
    g_test_add_func("/ia64-alat-log/store-whose-probe-fails-changes-nothing",
                    test_store_whose_probe_fails_changes_nothing);
    g_test_add_func("/ia64-alat-log/lapped-log-drops-the-written-granule",
                    test_lapped_log_drops_the_written_granule);
    g_test_add_func("/ia64-alat-log/lap-has-no-bound", test_lap_has_no_bound);
    g_test_add_func("/ia64-alat-log/lap-ignores-stores-already-seen",
                    test_lap_ignores_stores_already_seen);
    g_test_add_func("/ia64-alat-log/lap-counts-every-store-since-seen",
                    test_lap_counts_every_store_since_seen);
    g_test_add_func("/ia64-alat-log/lap-counts-a-store-straddling-granules",
                    test_lap_counts_a_store_straddling_granules);
    g_test_add_func("/ia64-alat-log/lap-during-replay-drops-the-granule",
                    test_lap_during_replay_drops_the_written_granule);
    g_test_add_func("/ia64-alat-log/unknown-store-in-flight-counts-in-a-lap",
                    test_unknown_store_in_flight_counts_in_a_lap);
    return g_test_run();
}
