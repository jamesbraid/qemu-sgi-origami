/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * VPro command-FIFO stores on the Octane2 from a guest loop: the qtest
 * accelerator takes the big lock, so only guest code goes lockless.
 */
#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sn0-user-image.h"
#include "sgi-wait.h"

#define HEART_REGS      0x0ff00000ULL
#define HEART_WIDGET    0x18000000ULL
#define MAILBOX         0x20004000ULL
#define UNCACHED(a)     (0x9000000000000000ULL | (a))
#define ENTRY           0x800
#define VPRO            0x1b000000ULL
#define BOARD           "/machine/module0/widget-11"
#define OCTANE2_CPU     "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
                        "reset-mode=0x1aa683"

#define FIFO            0x110000
#define INTR_FLAGS      0x1014
#define MEMORY_CONFIG   0x106c
#define FLAG_HIGH_WATER 0x02000000u
/* The kernel's set-up stores a register number and a value together. */
#define SETUP_6B2(v)    (0x6b2ULL << 32 | (v))

#define MB_GO           0
#define MB_STOP         4
#define MB_LIMIT        8
#define MB_COUNT        12
#define MB_DONE         20
#define MB_TRAP         24
#define MB_BAD          28
#define MB_EXPECT       32

#define R_S3            19
#define R_S4            20
#define R_T8            24
#define LEVEL_BITS      0xff80u

/*
 * A store loop; with @poll a read of the level word follows each store, and
 * MB_BAD counts a read whose bits outside the level differ from MB_EXPECT.
 */
static void build_image(SN0Image *p, bool poll)
{
    unsigned int at, wait, loop, done, ok;

    at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, at, ENTRY);
    for (unsigned int vec = SN0_VEC_TLB_REFILL; vec <= SN0_VEC_GENERAL;
         vec += 0x80) {
        p->pos = vec;
        sn0_emit_li64(p, SN0_R_K0, UNCACHED(MAILBOX));
        sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_K1, 1);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_K1, MB_TRAP);
        sn0_emit_park(p);
    }
    p->pos = ENTRY;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li64(p, SN0_R_K0, UNCACHED(MAILBOX));
    sn0_emit_li64(p, SN0_R_S1, UNCACHED(VPRO + FIFO));
    sn0_emit_li64(p, SN0_R_T9, UNCACHED(VPRO + MEMORY_CONFIG));
    sn0_emit_li(p, SN0_R_S2, 0);
    sn0_emit_li(p, R_S3, 0);
    sn0_emit_li(p, R_T8, ~LEVEL_BITS);
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);

    /* One zero command word a store, until MB_STOP or MB_LIMIT. */
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, R_S4, MB_LIMIT);
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_V0, MB_EXPECT);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_S1, SN0_R_ZERO, 0);
    if (poll) {
        sn0_emit_i(p, SN0_OPC_LW, SN0_R_T9, SN0_R_T1, 0);
        sn0_emit(p, mips_and(SN0_R_T1, SN0_R_T1, R_T8));
        ok = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_V0);
        sn0_emit_i(p, SN0_OPC_ADDIU, R_S3, R_S3, 1);
        sn0_patch_branch(p, ok, p->pos);
    }
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_S2, SN0_R_S2, 1);
    done = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_S2, R_S4);
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_STOP);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, loop);
    sn0_patch_branch(p, done, p->pos);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_S2, MB_COUNT);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, R_S3, MB_BAD);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_DONE);
    sn0_emit_park(p);
}

static uint64_t property(QTestState *s, const char *name)
{
    g_autoptr(QDict) reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        BOARD, name);

    /* A binary without the property (the bench's base) reads 0. */
    return qdict_haskey(reply, "return") ? qdict_get_int(reply, "return") : 0;
}

static void set_hold(QTestState *s, uint32_t ms)
{
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-hold-slice-ms','value':%u}}", BOARD, ms);
}

static void mailbox_set(QTestState *s, unsigned int word, uint32_t value)
{
    qtest_writel(s, MAILBOX + word, value);
}

static uint32_t mailbox_get(QTestState *s, unsigned int word)
{
    return qtest_readl(s, MAILBOX + word);
}

static void wait_word(QTestState *s, unsigned int word, const char *what)
{
    SgiWait w;

    sgi_wait_start(&w, "%s", what);
    while (!mailbox_get(s, word)) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

/* The guest stores @limit words once released; the machine is not run yet. */
static QTestState *start_with(uint32_t limit, bool poll)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        return NULL;
    }
    build_image(image, poll);
    path = sn0_image_write(image, "octane-vpro-store");
    s = qtest_initf("-M octane2 -m 256M -cpu %s -bios %s "
                    "-accel tcg,thread=multi -S "
                    "-device sgi-odyssey,slot=widget-11,product=v12",
                    OCTANE2_CPU, path);
    unlink(path);
    /* Memory bank 0 present, as the HEART CPU test configures it. */
    qtest_writel(s, HEART_REGS + 0x20, 0x80070000);
    mailbox_set(s, MB_LIMIT, limit);
    mailbox_set(s, MB_EXPECT, qtest_readl(s, VPRO + MEMORY_CONFIG) &
                              ~LEVEL_BITS);
    return s;
}

static QTestState *start(uint32_t limit)
{
    return start_with(limit, false);
}

static void go(QTestState *s)
{
    mailbox_set(s, MB_GO, 1);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
}

static void finish(QTestState *s, uint32_t want)
{
    wait_word(s, MB_DONE, "the guest's stores");
    g_assert_cmpuint(mailbox_get(s, MB_TRAP), ==, 0);
    g_assert_cmpuint(mailbox_get(s, MB_COUNT), ==, want);
    g_assert_cmpuint(property(s, "x-test-refused"), ==, 0);
}

/* A store with room joins the queue with no big lock. */
static void test_stores_with_room(void)
{
    QTestState *s = start(20000);
    uint64_t slow;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    slow = property(s, "x-test-slow-stores");
    go(s);
    finish(s, 20000);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 20000);
    g_assert_cmpuint(property(s, "x-test-slow-stores"), ==, slow);
    qtest_quit(s);
}

/* The store that reaches the 0x6b2 mark latches flag 25 and keeps the lock. */
static void test_the_high_water_store_keeps_the_big_lock(void)
{
    QTestState *s = start(100);
    uint64_t slow;
    SgiWait w;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    qtest_writeq(s, VPRO + FIFO, SETUP_6B2(10));
    sgi_wait_start(&w, "the mark to be set");
    while ((qtest_readl(s, VPRO + MEMORY_CONFIG) >> 7) & 0x1ff) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-device-fence','value':true}}", BOARD);
    /* A word to start the held slice, so the stores after it stay queued. */
    set_hold(s, 3000);
    qtest_writel(s, VPRO + FIFO, 0);
    g_assert_cmphex(qtest_readl(s, VPRO + INTR_FLAGS) & FLAG_HIGH_WATER, ==,
                    0);
    slow = property(s, "x-test-slow-stores");
    go(s);
    finish(s, 100);
    g_assert_cmpuint(property(s, "x-test-slow-stores") - slow, ==, 1);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 99);
    g_assert_cmphex(qtest_readl(s, VPRO + INTR_FLAGS) & FLAG_HIGH_WATER, ==,
                    FLAG_HIGH_WATER);
    set_hold(s, 0);
    qtest_quit(s);
}

/* A full ring sends the store to the big lock path, which waits for room. */
static void test_a_full_ring_falls_back(void)
{
    QTestState *s = start(70000);
    uint64_t slow;
    SgiWait w;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    set_hold(s, 4000);
    qtest_writel(s, VPRO + FIFO, 0);
    slow = property(s, "x-test-slow-stores");
    go(s);
    /* The guest fills the ring and its next store blocks on slow-stores. */
    sgi_wait_start(&w, "full ring fallback");
    while (property(s, "x-test-slow-stores") == slow) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    g_assert_cmpuint(mailbox_get(s, MB_DONE), ==, 0);
    set_hold(s, 0);
    finish(s, 70000);
    g_assert_cmpuint(property(s, "x-test-slow-stores") - slow, >, 0);
    g_assert_cmpuint(property(s, "x-test-fast-stores") +
                     property(s, "x-test-slow-stores") - slow, ==, 70000);
    qtest_quit(s);
}

/* Stores from the guest and from the main loop, with reads of the level. */
static void test_stores_beside_the_big_lock(void)
{
    QTestState *s = start(0xffffffff);
    uint32_t count;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    go(s);
    for (int i = 0; i < 1000; i++) {
        qtest_writel(s, VPRO + FIFO, 0);
        if (i % 10 == 0) {
            qtest_readl(s, VPRO + MEMORY_CONFIG);
        }
    }
    mailbox_set(s, MB_STOP, 1);
    wait_word(s, MB_DONE, "the guest's stores to stop");
    count = mailbox_get(s, MB_COUNT);
    g_assert_cmpuint(count, >, 0);
    g_assert_cmpuint(mailbox_get(s, MB_TRAP), ==, 0);
    g_assert_cmpuint(property(s, "x-test-refused"), ==, 0);
    g_assert_cmpuint(property(s, "x-test-fast-stores") +
                     property(s, "x-test-slow-stores"), ==, count + 1000);
    qtest_quit(s);
}

/* A read of the level after each store answers with no big lock, and right. */
static void test_level_polls_beside_stores(void)
{
    QTestState *s = start_with(5000, true);

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    go(s);
    finish(s, 5000);
    g_assert_cmpuint(mailbox_get(s, MB_BAD), ==, 0);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 5000);
    g_assert_cmpuint(property(s, "x-test-fast-polls"), >, 0);
    qtest_quit(s);
}

/* VPRO_STORE_BENCH=N times N stores; VPRO_STORE_BUSY adds BQL reads. */
static void test_store_bench(void)
{
    const char *n = g_getenv("VPRO_STORE_BENCH");
    bool busy = g_getenv("VPRO_STORE_BUSY");
    QTestState *s;
    int64_t start_us;
    uint32_t limit = 0;
    SgiWait w;

    if (n) {
        g_assert_cmpint(qemu_strtoui(n, NULL, 0, &limit), ==, 0);
    }
    g_assert_cmpuint(limit, >, 0);
    s = start(limit);
    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    start_us = g_get_monotonic_time();
    go(s);
    sgi_wait_start(&w, "%u stores", limit);
    while (!mailbox_get(s, MB_DONE)) {
        if (busy) {
            for (int i = 0; i < 100; i++) {
                qtest_readl(s, HEART_WIDGET + 4);
            }
        } else {
            g_assert_true(sgi_wait_continue(&w, 1000));
        }
    }
    start_us = g_get_monotonic_time() - start_us;
    g_test_message("%u stores in %" PRId64 " us: %.1f ns a store, %" PRIu64
                   " without the big lock, %" PRIu64 " with it", limit,
                   start_us, start_us * 1000.0 / limit,
                   property(s, "x-test-fast-stores"),
                   property(s, "x-test-slow-stores"));
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/octane/vpro-store/with-room", test_stores_with_room);
    qtest_add_func("/octane/vpro-store/high-water-keeps-the-big-lock",
                   test_the_high_water_store_keeps_the_big_lock);
    qtest_add_func("/octane/vpro-store/full-ring-falls-back",
                   test_a_full_ring_falls_back);
    qtest_add_func("/octane/vpro-store/beside-the-big-lock",
                   test_stores_beside_the_big_lock);
    qtest_add_func("/octane/vpro-store/level-polls-beside-stores",
                   test_level_polls_beside_stores);
    if (g_getenv("VPRO_STORE_BENCH")) {
        qtest_add_func("/octane/vpro-store/bench", test_store_bench);
    }
    return g_test_run();
}
