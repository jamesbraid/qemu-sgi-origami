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
    struct {
        uint64_t ram;
        uint64_t size;
        bool valid;
    } entry[ENTRIES];
} Reader;

static bool reader_store(void *opaque, uint64_t ram, uint64_t size)
{
    Reader *r = opaque;
    bool hit = false;

    for (int i = 0; i < ENTRIES; i++) {
        if (r->entry[i].valid && ram < r->entry[i].ram + r->entry[i].size &&
            r->entry[i].ram < ram + size) {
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
    ia64_alat_log_begin(log, true, false, 0, 8);
    ia64_alat_log_end(log, true);
    g_assert_true(replay(log, &r, &lost));
    reader_init(&r);
    ia64_alat_log_begin(log, true, true, 0x1000, 0);
    ia64_alat_log_end(log, true);
    g_assert_true(replay(log, &r, &lost));
}

/* The log holds 1023 completed stores a reader has not seen; 1024 lap it. */
static void test_log_holds_1023_stores_then_laps(void)
{
    g_autofree IA64AlatLog *log = log_new();
    Reader r;
    bool lost;

    reader_init(&r);
    for (int i = 0; i < 1023; i++) {
        ia64_alat_log_begin(log, true, true, 0x2000, 8);
        ia64_alat_log_end(log, true);
    }
    g_assert_false(replay(log, &r, &lost));
    g_assert_true(r.entry[0].valid);
    reader_init(&r);
    ia64_alat_log_begin(log, true, true, 0x2000, 8);
    ia64_alat_log_end(log, true);
    ia64_alat_log_begin(log, true, true, 0x2000, 8);
    ia64_alat_log_end(log, true);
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
    g_test_add_func("/ia64-alat-log/log-holds-1023-stores-then-laps",
                    test_log_holds_1023_stores_then_laps);
    return g_test_run();
}
