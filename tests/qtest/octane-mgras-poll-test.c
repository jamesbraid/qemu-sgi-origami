/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * MGRAS polls on the Octane from a guest loop: the qtest accelerator takes
 * the big lock, so only guest code reaches the lockless path.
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
#define SI              0x1b000000ULL
#define BOARD           "/machine/module0/widget-11"

#define HQ_STATUS       0x020000
#define HQ_FIFO_STATUS  0x020008
#define HQ_FLAGS        0x020010
#define HQ_FLAGS_CLEAR  0x020018
#define HQ_BUS_STATUS   0x020100
#define HQ_DMA_STATUS   0x020200
#define HQ_PENDING      0x011020
#define HQ_ACK          0x011028
#define HQ_ENABLE       0x011040
#define HQ_DEST_UPPER   0x011060
#define HQ_DEST_LOWER   0x011068
#define HQ_VECTORS      0x011070
#define HQ_PREFIX       0x011000
#define HQ_ENTRY        0x130500
#define HQ_COMMAND      0x120400
#define RASTER_REG      0x02c454
#define PENDING_FLAGS   0x00080000
#define PENDING_SWAP    0x00000400
#define PENDING_CONTEXT 0x10000000
#define SWAP_TOKEN      0x3700
#define GENERAL_VECTOR  18
#define XIO_SET         0x100
/* A flag the engine keeps for software only, so a poll must always see it. */
#define STABLE_FLAG     (1u << 20)
#define STATUS_IDLE     0x53
#define STATUS_BUSY     0x50

#define MB_GO           0
#define MB_STOP         4
#define MB_LIMIT        8
#define MB_POLLS        12
#define MB_BAD          16
#define MB_DONE         20
#define MB_TRAP         24
#define MB_ROUNDS       28
#define MB_SWEPT        32
#define MB_GO2          36
#define MB_BUSY         40
#define MB_OTHER        44
#define MB_SWEEP        0x100

#define R_T3            11
#define R_T4            12
#define R_T5            13
#define R_S3            19
#define R_S4            20
#define R_S5            21
#define R_S6            22
#define R_S7            23

static const unsigned int sweep_offsets[6] = {
    HQ_STATUS, HQ_FIFO_STATUS, HQ_FLAGS, HQ_FLAGS_CLEAR, HQ_BUS_STATUS,
    HQ_DMA_STATUS,
};

/* Read once, wait on GO2 and store, then poll. Words are in the mailbox. */
static void build_image(SN0Image *p)
{
    unsigned int at, skip, round, other, next, loop, done, wait, ok;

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
    sn0_emit_li64(p, SN0_R_S1, UNCACHED(SI + HQ_FLAGS));
    sn0_emit_li(p, SN0_R_T8, STABLE_FLAG);
    sn0_emit_li(p, SN0_R_S2, 0);
    sn0_emit_li(p, R_S3, 0);
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);

    for (unsigned int i = 0; i < ARRAY_SIZE(sweep_offsets); i++) {
        sn0_emit_li64(p, R_T3, UNCACHED(SI + sweep_offsets[i]));
        sn0_emit_i(p, SN0_OPC_LW, R_T3, SN0_R_T1, 0);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T1, MB_SWEEP + 4 * i);
    }
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_SWEPT);
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO2);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);

    /* A store, then a status read: it reads busy while the store runs. */
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, R_S5, MB_ROUNDS);
    sn0_emit_li64(p, R_S6, UNCACHED(SI + RASTER_REG));
    sn0_emit_li64(p, R_S7, UNCACHED(SI + HQ_STATUS));
    sn0_emit_li(p, R_T4, 0);
    sn0_emit_li(p, R_T5, 0);
    skip = sn0_emit_branch(p, SN0_OPC_BEQ, R_S5, SN0_R_ZERO);
    round = p->pos;
    sn0_emit_i(p, SN0_OPC_SW, R_S6, R_S5, 0);
    sn0_emit_i(p, SN0_OPC_LW, R_S7, SN0_R_T1, 0);
    sn0_emit_li(p, SN0_R_T2, STATUS_IDLE);
    next = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_T2);
    sn0_emit_li(p, SN0_R_T2, STATUS_BUSY);
    other = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T1, SN0_R_T2);
    sn0_emit_i(p, SN0_OPC_ADDIU, R_T4, R_T4, 1);
    ok = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, other, p->pos);
    sn0_emit_i(p, SN0_OPC_ADDIU, R_T5, R_T5, 1);
    sn0_patch_branch(p, next, p->pos);
    sn0_patch_branch(p, ok, p->pos);
    sn0_emit_i(p, SN0_OPC_ADDIU, R_S5, R_S5, 0xffff);
    at = sn0_emit_branch(p, SN0_OPC_BNE, R_S5, SN0_R_ZERO);
    sn0_patch_branch(p, at, round);
    sn0_patch_branch(p, skip, p->pos);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, R_T4, MB_BUSY);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, R_T5, MB_OTHER);

    /* Read the flags until MB_STOP or MB_LIMIT, counting misses. */
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, R_S4, MB_LIMIT);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_S1, SN0_R_T1, 0);
    sn0_emit(p, mips_and(SN0_R_T2, SN0_R_T1, SN0_R_T8));
    ok = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_ZERO);
    sn0_emit_i(p, SN0_OPC_ADDIU, R_S3, R_S3, 1);
    sn0_patch_branch(p, ok, p->pos);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_S2, SN0_R_S2, 1);
    done = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_S2, R_S4);
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_STOP);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, loop);
    sn0_patch_branch(p, done, p->pos);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_S2, MB_POLLS);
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

    /* A binary without the property still runs the bench. */
    return qdict_haskey(reply, "return") ? qdict_get_int(reply, "return") : 0;
}

static void mailbox_set(QTestState *s, unsigned int word, uint32_t value)
{
    qtest_writel(s, MAILBOX + word, value);
}

static uint32_t mailbox_get(QTestState *s, unsigned int word)
{
    return qtest_readl(s, MAILBOX + word);
}

/* The board in the state the kernel leaves it in: context entered, swap on. */
static void board_setup(QTestState *s)
{
    qtest_writel(s, SI + HQ_DEST_UPPER, 8u << 24);
    qtest_writel(s, SI + HQ_DEST_LOWER, 0x80);
    qtest_writel(s, SI + HQ_VECTORS, GENERAL_VECTOR << 8);
    qtest_writel(s, SI + HQ_ENABLE, PENDING_SWAP);
    qtest_writel(s, SI + HQ_PREFIX, 0);
    qtest_writel(s, SI + HQ_ENTRY, 0x4fc);
    qtest_writel(s, SI + HQ_ACK, PENDING_FLAGS);
    for (int i = 0; i < 63; i++) {
        qtest_writel(s, SI + HQ_COMMAND, i);
    }
    qtest_writel(s, SI + HQ_ACK, PENDING_CONTEXT);
    qtest_writel(s, SI + HQ_FLAGS, STABLE_FLAG);
}

/* The guest runs at once and stops after @limit flag polls. */
static QTestState *start(const char *board_args, uint32_t limit,
                         uint32_t rounds, bool second_go)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *s;
    SgiWait w;

    if (!qtest_has_accel("tcg")) {
        return NULL;
    }
    build_image(image);
    path = sn0_image_write(image, "octane-mgras-poll");
    s = qtest_initf("-M octane -m 128M -cpu R10000 -bios %s "
                    "-accel tcg,thread=multi -S "
                    "-device sgi-mgras,slot=widget-11,product=si%s",
                    path, board_args);
    unlink(path);
    /* Memory bank 0 present, as the HEART CPU test configures it. */
    qtest_writel(s, HEART_REGS + 0x20, 0x80030000);
    board_setup(s);
    mailbox_set(s, MB_LIMIT, limit);
    mailbox_set(s, MB_ROUNDS, rounds);
    mailbox_set(s, MB_GO2, second_go);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    /* Status reads busy while the setup commands run; the guest waits for GO. */
    sgi_wait_start(&w, "the setup commands to finish");
    while (qtest_readl(s, SI + HQ_STATUS) != STATUS_IDLE) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    /* A read pumps, so the polls start with no events waiting. */
    qtest_readl(s, SI + HQ_PENDING);
    mailbox_set(s, MB_GO, 1);
    return s;
}

static void wait_word(QTestState *s, unsigned int word, const char *what)
{
    SgiWait w;

    sgi_wait_start(&w, "%s", what);
    while (!mailbox_get(s, word)) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

static void wait_polls(QTestState *s, uint64_t more)
{
    uint64_t want = property(s, "x-test-fast-polls") + more;
    SgiWait w;

    sgi_wait_start(&w, "%" PRIu64 " more polls without the big lock", more);
    while (property(s, "x-test-fast-polls") < want) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

static void finish(QTestState *s, uint32_t *polls)
{
    mailbox_set(s, MB_STOP, 1);
    wait_word(s, MB_DONE, "the guest's poll loop to stop");
    g_assert_cmpuint(mailbox_get(s, MB_TRAP), ==, 0);
    g_assert_cmpuint(mailbox_get(s, MB_BAD), ==, 0);
    *polls = mailbox_get(s, MB_POLLS);
}

/* A refused poll, a lost swap or a stale read-back means two calls met. */
static void test_polls_beside_engine_work(void)
{
    QTestState *s = start("", 0xffffffff, 0, true);
    uint32_t polls;
    SgiWait w;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    wait_polls(s, 1000);
    for (uint32_t i = 1; i <= 100; i++) {
        for (uint32_t j = 0; j < 50; j++) {
            qtest_writel(s, SI + RASTER_REG, i * 64 + j);
            g_assert_cmphex(qtest_readl(s, SI + RASTER_REG), ==, i * 64 + j);
        }
        qtest_writel(s, SI + HQ_COMMAND, SWAP_TOKEN);
        sgi_wait_start(&w, "swap %u to raise its interrupt", i);
        while (!(qtest_readl(s, SI + HQ_PENDING) & PENDING_SWAP)) {
            g_assert_true(sgi_wait_continue(&w, 1000));
        }
        g_assert_cmphex(property(s, "x-test-last-interrupt-value"), ==,
                        XIO_SET | GENERAL_VECTOR);
        qtest_writel(s, SI + HQ_ACK, PENDING_SWAP | 1);
    }
    wait_polls(s, 1000);
    finish(s, &polls);
    g_assert_cmpuint(polls, >, 2000);
    g_test_message("%u polls, %" PRIu64 " without the big lock", polls,
                   property(s, "x-test-fast-polls"));
    g_assert_cmpuint(property(s, "x-test-error"), ==, 0);
    g_assert_cmpuint(property(s, "x-test-poll-refused"), ==, 0);
    g_assert_cmpuint(polls, >=, property(s, "x-test-fast-polls"));
    qtest_quit(s);
}

/* With the bottom half held off, only a poll can deliver the interrupt. */
static void test_poll_with_events_waiting_pumps(void)
{
    QTestState *s = start(",x-test-hold-bh=on", 0xffffffff, 0, true);
    uint64_t fast;
    uint32_t polls;
    SgiWait w;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    wait_polls(s, 1000);
    g_assert_cmphex(property(s, "x-test-last-interrupt-value"), ==, 0);
    qtest_writel(s, SI + HQ_COMMAND, SWAP_TOKEN);
    sgi_wait_start(&w, "a poll to deliver the swap interrupt");
    while (property(s, "x-test-last-interrupt-value") !=
           (XIO_SET | GENERAL_VECTOR)) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    fast = property(s, "x-test-fast-polls");
    wait_polls(s, 1000);
    g_assert_cmpuint(property(s, "x-test-fast-polls"), >, fast);
    finish(s, &polls);
    qtest_quit(s);
}

/* Each fast offset reads lockless; a read behind a store reads busy. */
static void test_every_fast_offset(void)
{
    static const uint32_t want[6] = {
        STATUS_IDLE, 0, STABLE_FLAG, STABLE_FLAG, 0, 0,
    };
    QTestState *s = start("", 1, 2000, false);

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    wait_word(s, MB_SWEPT, "the guest's six reads");
    g_assert_cmpuint(property(s, "x-test-fast-polls"), ==, 6);
    for (unsigned int i = 0; i < ARRAY_SIZE(want); i++) {
        g_assert_cmphex(mailbox_get(s, MB_SWEEP + 4 * i), ==, want[i]);
    }
    mailbox_set(s, MB_GO2, 1);
    wait_word(s, MB_DONE, "the guest's busy reads");
    g_assert_cmpuint(mailbox_get(s, MB_OTHER), ==, 0);
    g_assert_cmpuint(mailbox_get(s, MB_BUSY), >, 0);
    g_assert_cmpuint(mailbox_get(s, MB_TRAP), ==, 0);
    g_assert_cmpuint(property(s, "x-test-fast-polls"), >, 1000);
    qtest_quit(s);
}

/* MGRAS_POLL_BENCH=N times N polls; MGRAS_POLL_BUSY adds BQL reads. */
static void test_poll_bench(void)
{
    const char *n = g_getenv("MGRAS_POLL_BENCH");
    bool busy = g_getenv("MGRAS_POLL_BUSY");
    QTestState *s;
    int64_t start_us;
    uint32_t polls;
    uint32_t limit = 0;
    SgiWait w;

    if (n) {
        g_assert_cmpint(qemu_strtoui(n, NULL, 0, &limit), ==, 0);
    }
    g_assert_cmpuint(limit, >, 0);
    s = start("", limit, 0, true);
    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    start_us = g_get_monotonic_time();
    sgi_wait_start(&w, "%u polls", limit);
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
    polls = mailbox_get(s, MB_POLLS);
    g_test_message("%u polls in %" PRId64 " us: %.1f ns a poll, %" PRIu64
                   " without the big lock", polls, start_us,
                   start_us * 1000.0 / polls, property(s, "x-test-fast-polls"));
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/octane/mgras-poll/beside-engine-work",
                   test_polls_beside_engine_work);
    qtest_add_func("/octane/mgras-poll/events-waiting-pump",
                   test_poll_with_events_waiting_pumps);
    qtest_add_func("/octane/mgras-poll/every-fast-offset",
                   test_every_fast_offset);
    if (g_getenv("MGRAS_POLL_BENCH")) {
        qtest_add_func("/octane/mgras-poll/bench", test_poll_bench);
    }
    return g_test_run();
}
