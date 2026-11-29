/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * MGRAS polls and command stores on the Octane from a guest loop: the qtest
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
#define HQ_FIFO         0x020400
#define RASTER_REG      0x02c454
#define RASTER_REG_B    0x02c458
/* The shell's own registers: two plain slots, the identity word, a mark. */
#define PLAIN_A         0x040068
#define PLAIN_B         0x040070
#define IDENT           0x000000
#define MARK            0x040000
#define PLAIN_WORD      0x55000000
#define MARK_VALUE      0x20
#define PLAIN_LOOPS     1000
#define COMMAND_PAGE    "sgi-mgras.command-page"
/* OpenBSD's raster packet: the register in bits 48:40, the value below. */
#define PACKET(reg, v)  (0x0018000400000000ULL | (uint64_t)(reg) << 40 | (v))
#define REG_A           0x115
#define REG_B           0x116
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
#define MB_CTX          48
#define MB_CTXDONE      52
#define MB_PLAIN        56
#define MB_IDENT        60
#define CONTEXT_WORDS   63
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
static void emit_prologue(SN0Image *p)
{
    unsigned int at;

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
}

static void build_image(SN0Image *p)
{
    unsigned int at, skip, round, other, next, loop, done, wait, ok;

    emit_prologue(p);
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

/*
 * Optional context words, then raster packets to @port that set register A to
 * the count so far; @poll adds a flags read after each, MB_BAD counts misses.
 */
static void build_store_image(SN0Image *p, unsigned int port, bool poll)
{
    unsigned int at, skip, wait, loop, ctx, done, ok;

    emit_prologue(p);
    sn0_emit_li64(p, SN0_R_S1, UNCACHED(SI + HQ_FLAGS));
    sn0_emit_li(p, SN0_R_T8, STABLE_FLAG);
    sn0_emit_li(p, R_S3, 0);
    sn0_emit_li64(p, R_S6, UNCACHED(SI + port));
    sn0_emit_li64(p, R_S7, PACKET(REG_A, 0));
    sn0_emit_li(p, SN0_R_S2, 0);
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);

    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_CTX);
    skip = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_emit_li(p, R_S5, 0);
    ctx = p->pos;
    sn0_emit_i(p, SN0_OPC_SW, R_S6, R_S5, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, R_S5, R_S5, 1);
    sn0_emit_li(p, SN0_R_T1, CONTEXT_WORDS);
    at = sn0_emit_branch(p, SN0_OPC_BNE, R_S5, SN0_R_T1);
    sn0_patch_branch(p, at, ctx);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_CTXDONE);
    sn0_patch_branch(p, skip, p->pos);

    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO2);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);

    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, R_S4, MB_LIMIT);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_S2, SN0_R_S2, 1);
    sn0_emit_or(p, SN0_R_T1, R_S7, SN0_R_S2);
    sn0_emit_i(p, SN0_OPC_SD, R_S6, SN0_R_T1, 0);
    if (poll) {
        sn0_emit_i(p, SN0_OPC_LW, SN0_R_S1, SN0_R_T1, 0);
        sn0_emit(p, mips_and(SN0_R_T1, SN0_R_T1, SN0_R_T8));
        ok = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T1, SN0_R_ZERO);
        sn0_emit_i(p, SN0_OPC_ADDIU, R_S3, R_S3, 1);
        sn0_patch_branch(p, ok, p->pos);
    }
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

/* Loop MB_LIMIT times: store, read back and compare, load the identity word. */
static void build_plain_image(SN0Image *p)
{
    unsigned int at, ok, wait, loop;

    emit_prologue(p);
    sn0_emit_li64(p, SN0_R_S1, UNCACHED(SI + PLAIN_A));
    sn0_emit_li64(p, R_S6, UNCACHED(SI + PLAIN_B));
    sn0_emit_li64(p, R_S7, UNCACHED(SI + IDENT));
    sn0_emit_li64(p, R_T3, UNCACHED(SI + MARK));
    sn0_emit_li(p, SN0_R_T8, PLAIN_WORD);
    sn0_emit_li(p, SN0_R_S2, 0);
    sn0_emit_li(p, R_S3, 0);
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);

    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, R_S4, MB_LIMIT);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_S2, SN0_R_S2, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_S1, SN0_R_S2, 0);
    sn0_emit_or(p, SN0_R_T1, SN0_R_S2, SN0_R_T8);
    sn0_emit_i(p, SN0_OPC_SW, R_S6, SN0_R_T1, 0);
    sn0_emit_i(p, SN0_OPC_LW, R_S6, SN0_R_T2, 0);
    sn0_emit_i(p, SN0_OPC_LW, R_S7, SN0_R_T0, 0);
    ok = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_ADDIU, R_S3, R_S3, 1);
    sn0_patch_branch(p, ok, p->pos);
    at = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S2, R_S4);
    sn0_patch_branch(p, at, loop);
    /* One store to a register the engine sees, which must take the big lock. */
    sn0_emit_li(p, SN0_R_T1, MARK_VALUE);
    sn0_emit_i(p, SN0_OPC_SW, R_T3, SN0_R_T1, 0);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T2, MB_PLAIN);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_IDENT);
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

/* The kernel's context switch up to the words, which a guest may send. */
static void board_select(QTestState *s)
{
    qtest_writel(s, SI + HQ_DEST_UPPER, 8u << 24);
    qtest_writel(s, SI + HQ_DEST_LOWER, 0x80);
    qtest_writel(s, SI + HQ_VECTORS, GENERAL_VECTOR << 8);
    qtest_writel(s, SI + HQ_ENABLE, PENDING_SWAP);
    qtest_writel(s, SI + HQ_PREFIX, 0);
    qtest_writel(s, SI + HQ_ENTRY, 0x4fc);
    qtest_writel(s, SI + HQ_ACK, PENDING_FLAGS);
}

static void board_finish(QTestState *s)
{
    qtest_writel(s, SI + HQ_ACK, PENDING_CONTEXT);
    qtest_writel(s, SI + HQ_FLAGS, STABLE_FLAG);
}

/* The board in the state the kernel leaves it in: context entered, swap on. */
static void board_setup(QTestState *s)
{
    board_select(s);
    for (int i = 0; i < CONTEXT_WORDS; i++) {
        qtest_writel(s, SI + HQ_COMMAND, i);
    }
    board_finish(s);
}

/* The guest runs at once and stops after @limit flag polls. */
static QTestState *boot(const SN0Image *image, const char *board_args)
{
    g_autofree char *path = sn0_image_write(image, "octane-mgras-poll");
    QTestState *s;

    s = qtest_initf("-M octane -m 128M -cpu R10000 -bios %s "
                    "-accel tcg,thread=multi -S "
                    "-device sgi-mgras,slot=widget-11,product=si%s",
                    path, board_args);
    unlink(path);
    /* Memory bank 0 present, as the HEART CPU test configures it. */
    qtest_writel(s, HEART_REGS + 0x20, 0x80030000);
    return s;
}

/* Status reads busy while the setup commands run. */
static void wait_idle(QTestState *s)
{
    SgiWait w;

    sgi_wait_start(&w, "the setup commands to finish");
    while (qtest_readl(s, SI + HQ_STATUS) != STATUS_IDLE) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

static QTestState *start(const char *board_args, uint32_t limit,
                         uint32_t rounds, bool second_go)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        return NULL;
    }
    build_image(image);
    s = boot(image, board_args);
    board_setup(s);
    mailbox_set(s, MB_LIMIT, limit);
    mailbox_set(s, MB_ROUNDS, rounds);
    mailbox_set(s, MB_GO2, second_go);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_idle(s);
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
    g_assert_cmpuint(property(s, "x-test-refused"), ==, 0);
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

/* A guest that stores raster packets to @port, after the context is set up. */
static QTestState *start_stores(const char *board_args, unsigned int port,
                                bool context, bool poll, uint32_t limit)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        return NULL;
    }
    build_store_image(image, port, poll);
    s = boot(image, board_args);
    if (context) {
        board_select(s);
        mailbox_set(s, MB_CTX, 1);
    } else {
        board_setup(s);
    }
    mailbox_set(s, MB_LIMIT, limit);
    mailbox_set(s, MB_GO, 1);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    return s;
}

static void finish_stores(QTestState *s, uint32_t want)
{
    wait_word(s, MB_DONE, "the guest's stores");
    g_assert_cmpuint(mailbox_get(s, MB_TRAP), ==, 0);
    g_assert_cmpuint(mailbox_get(s, MB_BAD), ==, 0);
    g_assert_cmpuint(mailbox_get(s, MB_POLLS), ==, want);
    g_assert_cmpuint(property(s, "x-test-error"), ==, 0);
    g_assert_cmpuint(property(s, "x-test-refused"), ==, 0);
}

/* Words with room in the queue take no big lock, on either command port. */
static void test_stores_with_room(gconstpointer port)
{
    QTestState *s = start_stores("", GPOINTER_TO_UINT(port), false, false,
                                 20000);
    uint64_t slow;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    slow = property(s, "x-test-slow-stores");
    mailbox_set(s, MB_GO2, 1);
    finish_stores(s, 20000);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 20000);
    g_assert_cmpuint(property(s, "x-test-slow-stores"), ==, slow);
    g_assert_cmphex(qtest_readl(s, SI + RASTER_REG), ==, 20000);
    qtest_quit(s);
}

/* A full queue sends the store to the big lock path, which waits for room. */
static void full_queue_falls_back(const char *board_args, unsigned int port)
{
    QTestState *s = start_stores(board_args, port, false, false, 3000);
    uint64_t slow;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    slow = property(s, "x-test-slow-stores");
    mailbox_set(s, MB_GO2, 1);
    finish_stores(s, 3000);
    g_assert_cmpuint(property(s, "x-test-slow-stores"), >, slow);
    g_assert_cmpuint(property(s, "x-test-fast-stores") +
                     property(s, "x-test-slow-stores") - slow, ==, 3000);
    g_assert_cmphex(qtest_readl(s, SI + RASTER_REG), ==, 3000);
    qtest_quit(s);
}

static void test_full_queue_falls_back(void)
{
    full_queue_falls_back(",x-test-queue-ops=4", HQ_FIFO);
}

/* The 63 context words complete a switch and raise an interrupt: BQL only. */
static void test_context_words_take_the_big_lock(void)
{
    QTestState *s = start_stores("", HQ_COMMAND, true, false, 2000);

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    wait_word(s, MB_CTXDONE, "the guest's context words");
    g_assert_cmpuint(property(s, "x-test-slow-stores"), ==, CONTEXT_WORDS);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 0);
    g_assert_cmphex(qtest_readl(s, SI + HQ_PENDING) & PENDING_CONTEXT, ==,
                    PENDING_CONTEXT);
    board_finish(s);
    mailbox_set(s, MB_GO2, 1);
    finish_stores(s, 2000);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 2000);
    g_assert_cmphex(qtest_readl(s, SI + RASTER_REG), ==, 2000);
    qtest_quit(s);
}

/* A poll after each lockless store sees the flag and no refusal. */
static void test_stores_against_polls(void)
{
    QTestState *s = start_stores("", HQ_FIFO, false, true, 5000);

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    mailbox_set(s, MB_GO2, 1);
    finish_stores(s, 5000);
    g_assert_cmpuint(property(s, "x-test-fast-stores"), ==, 5000);
    g_assert_cmpuint(property(s, "x-test-fast-polls"), >, 0);
    g_assert_cmphex(qtest_readl(s, SI + RASTER_REG), ==, 5000);
    qtest_quit(s);
}

/* The guest's lockless stores and the host's slow ones keep one order each. */
static void test_stores_beside_the_big_lock(void)
{
    QTestState *s = start_stores("", HQ_FIFO, false, false, 0xffffffff);
    uint32_t count;
    uint64_t slow;

    if (!s) {
        g_test_skip("TCG is unavailable");
        return;
    }
    slow = property(s, "x-test-slow-stores");
    mailbox_set(s, MB_GO2, 1);
    for (uint32_t j = 1; j <= 1000; j++) {
        qtest_writeq(s, SI + HQ_FIFO, PACKET(REG_B, j));
        if (j % 10 == 0) {
            qtest_readl(s, SI + HQ_STATUS);
        }
    }
    mailbox_set(s, MB_STOP, 1);
    wait_word(s, MB_DONE, "the guest's stores to stop");
    count = mailbox_get(s, MB_POLLS);
    g_assert_cmpuint(count, >, 0);
    g_assert_cmpuint(property(s, "x-test-error"), ==, 0);
    g_assert_cmpuint(property(s, "x-test-refused"), ==, 0);
    g_assert_cmphex(qtest_readl(s, SI + RASTER_REG), ==, count);
    g_assert_cmphex(qtest_readl(s, SI + RASTER_REG_B), ==, 1000);
    /* A full queue sends some of the guest's stores the slow way too. */
    g_assert_cmpuint(property(s, "x-test-slow-stores") - slow, >=, 1000);
    g_assert_cmpuint(property(s, "x-test-fast-stores") +
                     property(s, "x-test-slow-stores") - slow, ==,
                     count + 1000);
    qtest_quit(s);
}

/* Plain registers and the identity word go lockless; a mark store does not. */
static void test_plain_registers_lockless(void)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    uint64_t fast, slow;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    build_plain_image(image);
    s = boot(image, "");
    board_setup(s);
    mailbox_set(s, MB_LIMIT, PLAIN_LOOPS);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_idle(s);
    fast = property(s, "x-test-fast-plain");
    slow = property(s, "x-test-slow-accesses");
    mailbox_set(s, MB_GO, 1);
    finish_stores(s, PLAIN_LOOPS);
    /* Four accesses a round; only the mark store is left for the big lock. */
    g_assert_cmpuint(property(s, "x-test-fast-plain") - fast, ==,
                     4 * PLAIN_LOOPS);
    g_assert_cmpuint(property(s, "x-test-slow-accesses") - slow, ==, 1);
    g_assert_cmphex(qtest_readl(s, SI + PLAIN_B), ==,
                    mailbox_get(s, MB_PLAIN));
    g_assert_cmphex(qtest_readl(s, SI + IDENT), ==, mailbox_get(s, MB_IDENT));
    g_assert_cmphex(qtest_readl(s, SI + PLAIN_A), ==, PLAIN_LOOPS);
    g_assert_cmphex(qtest_readl(s, SI + MARK), ==, MARK_VALUE);
    qtest_quit(s);
}

/*
 * Posting changes timing, never the engine's end state. The posted flag has
 * no qtest-visible trace, so this covers layout and end state only.
 */
static void test_posted_command_matches_unposted(void)
{
    static const char *const args[2] = {
        ",x-posted-command=on", ",x-posted-command=off",
    };
    uint64_t fast[2];
    uint32_t reg[2];

    for (int i = 0; i < 2; i++) {
        QTestState *s = start_stores(args[i], HQ_COMMAND, false, false, 3000);

        if (!s) {
            g_test_skip("TCG is unavailable");
            return;
        }
        mailbox_set(s, MB_GO2, 1);
        finish_stores(s, 3000);
        fast[i] = property(s, "x-test-fast-stores");
        reg[i] = qtest_readl(s, SI + RASTER_REG);
        qtest_quit(s);
    }
    g_assert_cmpuint(fast[0], ==, 3000);
    g_assert_cmpuint(fast[1], ==, fast[0]);
    g_assert_cmphex(reg[0], ==, 3000);
    g_assert_cmphex(reg[1], ==, reg[0]);
    full_queue_falls_back(",x-posted-command=on,x-test-queue-ops=4",
                          HQ_COMMAND);
}

/* The page is a flat 4 KiB range at the board's command offset, or absent. */
static void test_command_page_is_its_own_region(void)
{
    static const char *const args[2] = {
        ",x-posted-command=on", ",x-posted-command=off",
    };

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    for (int i = 0; i < 2; i++) {
        g_autofree SN0Image *image = g_new0(SN0Image, 1);
        QTestState *s;
        g_autofree char *mtree = NULL;
        const char *line;
        bool at_command = false;
        int found = 0;

        build_plain_image(image);
        s = boot(image, args[i]);
        mtree = qtest_hmp(s, "info mtree -f");
        for (line = strstr(mtree, COMMAND_PAGE); line;
             line = strstr(line + 1, COMMAND_PAGE)) {
            const char *bol = line;
            uint64_t first, last;

            while (bol > mtree && bol[-1] != '\n') {
                bol--;
            }
            g_assert_cmpint(sscanf(bol, " %" SCNx64 "-%" SCNx64, &first,
                                   &last), ==, 2);
            g_assert_cmphex(last - first + 1, ==, 0x1000);
            at_command |= first == SI + 0x120000;
            found++;
        }
        g_assert_cmpint(found > 0, ==, i == 0);
        g_assert_cmpint(at_command, ==, i == 0);
        qtest_quit(s);
    }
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

/*
 * MGRAS_STORE_BENCH=N times N stores to the FIFO, then to the command port with
 * the page posted and not; MGRAS_POLL_BUSY adds BQL reads.
 */
static void test_store_bench(void)
{
    static const struct {
        const char *args;
        unsigned int port;
    } runs[] = {
        { "", HQ_FIFO },
        { ",x-posted-command=on", HQ_COMMAND },
        { ",x-posted-command=off", HQ_COMMAND },
    };
    const char *n = g_getenv("MGRAS_STORE_BENCH");
    bool busy = g_getenv("MGRAS_POLL_BUSY");
    uint32_t limit = 0;

    if (n) {
        g_assert_cmpint(qemu_strtoui(n, NULL, 0, &limit), ==, 0);
    }
    g_assert_cmpuint(limit, >, 0);
    for (unsigned int i = 0; i < ARRAY_SIZE(runs); i++) {
        QTestState *s = start_stores(runs[i].args, runs[i].port, false, false,
                                     limit);
        int64_t start_us;
        SgiWait w;

        if (!s) {
            g_test_skip("TCG is unavailable");
            return;
        }
        start_us = g_get_monotonic_time();
        mailbox_set(s, MB_GO2, 1);
        sgi_wait_start(&w, "%u stores", limit);
        while (!mailbox_get(s, MB_DONE)) {
            if (busy) {
                for (int k = 0; k < 100; k++) {
                    qtest_readl(s, HEART_WIDGET + 4);
                }
            } else {
                g_assert_true(sgi_wait_continue(&w, 1000));
            }
        }
        start_us = g_get_monotonic_time() - start_us;
        g_test_message("port 0x%x%s: %u stores in %" PRId64 " us: %.1f ns a "
                       "store, %" PRIu64 " without the big lock, %" PRIu64
                       " with it", runs[i].port, runs[i].args, limit, start_us,
                       start_us * 1000.0 / limit,
                       property(s, "x-test-fast-stores"),
                       property(s, "x-test-slow-stores"));
        qtest_quit(s);
    }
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
    qtest_add_data_func("/octane/mgras-poll/stores-with-room-fifo",
                        GUINT_TO_POINTER(HQ_FIFO), test_stores_with_room);
    qtest_add_data_func("/octane/mgras-poll/stores-with-room-command",
                        GUINT_TO_POINTER(HQ_COMMAND), test_stores_with_room);
    qtest_add_func("/octane/mgras-poll/full-queue-falls-back",
                   test_full_queue_falls_back);
    qtest_add_func("/octane/mgras-poll/context-words-take-the-big-lock",
                   test_context_words_take_the_big_lock);
    qtest_add_func("/octane/mgras-poll/stores-beside-the-big-lock",
                   test_stores_beside_the_big_lock);
    qtest_add_func("/octane/mgras-poll/stores-against-polls",
                   test_stores_against_polls);
    if (g_getenv("MGRAS_POLL_BENCH")) {
        qtest_add_func("/octane/mgras-poll/bench", test_poll_bench);
    }
    qtest_add_func("/octane/mgras-poll/plain-registers-lockless",
                   test_plain_registers_lockless);
    qtest_add_func("/octane/mgras-poll/posted-command-matches-unposted",
                   test_posted_command_matches_unposted);
    qtest_add_func("/octane/mgras-poll/command-page-is-its-own-region",
                   test_command_page_is_its_own_region);
    if (g_getenv("MGRAS_STORE_BENCH")) {
        qtest_add_func("/octane/mgras-poll/store-bench", test_store_bench);
    }
    return g_test_run();
}
