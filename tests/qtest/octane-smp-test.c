/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A two-processor Octane under multi-threaded and round-robin TCG, running
 * hand-assembled -bios images.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sn0-user-image.h"
#include "sgi-migrate.h"
#include "sgi-launch.h"

#define HEART_REGS      0x0ff00000ULL
#define HEART_MASK1     (HEART_REGS + 0x10008)
#define HEART_SET_ISR   (HEART_REGS + 0x10020)
#define HEART_ISR       (HEART_REGS + 0x10030)
#define MAILBOX         0x20004000ULL
#define UNCACHED(a)     (0x9000000000000000ULL | (a))
#define ENTRY           0x800
#define HANDLER         0x400
#define IPI_BIT(n)      (1ULL << (46 + (n)))

#define FLASH_PHYS      0x1fc00000ULL
#define FLASH_KSEG0     (0xffffffff80000000ULL | FLASH_PHYS)
#define FLASH_KSEG1     (0xffffffffa0000000ULL | FLASH_PHYS)
#define BRIDGE_CONTROL  0x1f000024ULL
#define FLASH_LOOP      0x900
#define FLASH_PROGRAM   0xa00
#define FLASH_STATUS    0x0080

/* 64-bit mailbox slots, one per processor where a case says so. */
#define MB_ID           0x00
#define MB_ARMED        0x10
#define MB_CAUSE0       0x18
#define MB_DONE0        0x20
#define MB_HCAUSE       0x30
#define MB_TAKEN        0x40
#define MB_PENDING      0x50
#define MB_COUNT        0x60
#define MB_CAUSE        0x70
#define MB_GO           0x80
#define MB_MEMERR       0x90
#define MB_ENTRIES      0xa0

#define OPC_DADDIU      25
#define OPC_XORI        14
#define OPC_SH          41
#define CP0_CONFIG      16
#define R_T3            11
#define STATUS_IE       1
#define STATUS_IM_IP4   0x1000
#define STATUS_IM_LOW   0x7c00
#define HEART_WIDGET    0x18000000ULL
#define EMPTY_STORE     0x1e130400ULL
#define EMPTY_LOAD      0x1d00002cULL
#define POISON(n)       (0x20008000ULL + 0x1000 * (n))
#define ECC_ENABLE      ((1ULL << 15) | 1)
#define ECC_GENERATE    (1ULL << 19)
#define CAUSE_IP_SHIFT  8
#define HOLD(n)         (1ULL << (60 + (n)))
#define COUNTS          5000

typedef enum {
    CASE_ID,
    CASE_IPI,
    CASE_PENDING,
    CASE_ARMED,
    CASE_BOOTS,
    CASE_COUNTER,
    CASE_VCPU_HOLD,
    CASE_HAMMER,
    CASE_ERRORS,
    CASE_FLASH,
    CASE_FLASH_PEER,
} Case;

static const char *const threading[] = { "multi", "single" };

/* rd = rs + rt, 64-bit. */
static void emit_daddu(SN0Image *p, unsigned rd, unsigned rs, unsigned rt)
{
    sn0_emit(p, (rs << 21) | (rt << 16) | (rd << 11) | 0x2d);
}

/* rd = rt << rs, 64-bit. */
static void emit_dsllv(SN0Image *p, unsigned rd, unsigned rt, unsigned rs)
{
    sn0_emit(p, (rs << 21) | (rt << 16) | (rd << 11) | 0x14);
}

/* t2 = mailbox + 8 * id, from the number in s1. */
static void emit_slot(SN0Image *p, unsigned offset)
{
    sn0_emit_sll(p, SN0_R_T2, SN0_R_S1, 3);
    emit_daddu(p, SN0_R_T2, SN0_R_K0, SN0_R_T2);
    sn0_emit_i(p, OPC_DADDIU, SN0_R_T2, SN0_R_T2, offset);
}

static void emit_wait_word(SN0Image *p, unsigned offset)
{
    unsigned loop = p->pos;

    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, offset);
    sn0_emit_i(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO,
               (uint16_t)(((int)loop - (int)(p->pos + 4)) / 4));
    sn0_emit_nop(p);
}

static void build_image(SN0Image *p, Case which)
{
    unsigned at, cpu1 = 0;

    at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, at, ENTRY);
    p->pos = SN0_VEC_GENERAL;
    at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, at, HANDLER);

    /* The handler records Cause, clears the IPI, then flags it was taken. */
    p->pos = HANDLER;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S2, SN0_R_S1, 0);
    sn0_emit_mfc0(p, SN0_R_T0, SN0_CP0_CAUSE);
    emit_slot(p, MB_HCAUSE);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_T2, SN0_R_T0, 0);
    sn0_emit_li64(p, SN0_R_T0, IPI_BIT(0));
    emit_dsllv(p, SN0_R_T0, SN0_R_T0, SN0_R_S1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, 0x28);
    emit_slot(p, MB_TAKEN);
    sn0_emit_li(p, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_T2, SN0_R_T0, 0);
    sn0_emit_park(p);

    p->pos = ENTRY;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li64(p, SN0_R_K0, UNCACHED(MAILBOX));
    sn0_emit_li64(p, SN0_R_S0, UNCACHED(HEART_REGS + 0x10000));
    sn0_emit_li64(p, SN0_R_S2, UNCACHED(HEART_REGS + 0x50000));
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S2, SN0_R_S1, 0);

    switch (which) {
    case CASE_ID:
        emit_slot(p, MB_ID);
        sn0_emit_li(p, SN0_R_T0, 0x5a00);
        sn0_emit_or(p, SN0_R_T0, SN0_R_T0, SN0_R_S1);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        break;
    case CASE_PENDING:
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T0, 0x38);
        emit_slot(p, MB_PENDING);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_mfc0(p, SN0_R_T0, SN0_CP0_CAUSE);
        emit_slot(p, MB_CAUSE);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_T2, SN0_R_T0, 0);
        break;
    case CASE_BOOTS:
        emit_slot(p, MB_COUNT);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_i(p, OPC_DADDIU, SN0_R_T0, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        break;
    case CASE_COUNTER:
        /* Count entries once, then count in the CPU's own slot forever. */
        emit_slot(p, MB_ENTRIES);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_i(p, OPC_DADDIU, SN0_R_T0, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        emit_slot(p, MB_COUNT);
        cpu1 = p->pos;
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_i(p, OPC_DADDIU, SN0_R_T0, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
        sn0_patch_branch(p, at, cpu1);
        return;
    case CASE_VCPU_HOLD:
    case CASE_HAMMER:
        /* CPU 0 holds and releases the counting CPU 1, once or in a loop. */
        cpu1 = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S1, SN0_R_ZERO);
        sn0_emit_li64(p, SN0_R_T1, UNCACHED(HEART_REGS));
        sn0_emit_li64(p, SN0_R_T8, HOLD(1));
        if (which == CASE_HAMMER) {
            at = p->pos;
            sn0_emit_i(p, SN0_OPC_SD, SN0_R_T1, SN0_R_T8, 0);
            sn0_emit_i(p, SN0_OPC_SD, SN0_R_T1, SN0_R_ZERO, 0);
            sn0_patch_branch(p, sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0), at);
        } else {
            emit_wait_word(p, MB_COUNT + 8 + 4);
            sn0_emit_i(p, SN0_OPC_SD, SN0_R_T1, SN0_R_T8, 0);
            sn0_emit_li(p, SN0_R_T0, 1);
            sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_ARMED);
            emit_wait_word(p, MB_GO);
            sn0_emit_i(p, SN0_OPC_SD, SN0_R_T1, SN0_R_ZERO, 0);
            sn0_emit_li(p, SN0_R_T0, 1);
            sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_DONE0);
            sn0_emit_park(p);
        }
        sn0_patch_branch(p, cpu1, p->pos);
        emit_slot(p, MB_COUNT);
        cpu1 = p->pos;
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_i(p, OPC_DADDIU, SN0_R_T0, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
        sn0_patch_branch(p, at, cpu1);
        return;
    case CASE_FLASH:
    case CASE_FLASH_PEER:
        /*
         * Run cached from the flash (K0 = 3); CPU 0 then sets status mode. A
         * register jump, not a branch, makes each pass fetch again.
         */
        sn0_emit_mfc0(p, SN0_R_T0, CP0_CONFIG);
        sn0_emit_i(p, SN0_OPC_ORI, SN0_R_T0, SN0_R_T0, 7);
        sn0_emit_i(p, OPC_XORI, SN0_R_T0, SN0_R_T0, 4);
        sn0_emit_mtc0(p, SN0_R_T0, CP0_CONFIG);
        sn0_emit_li64(p, R_T3, FLASH_KSEG0 + FLASH_LOOP);
        sn0_emit_li64(p, SN0_R_T9, FLASH_KSEG0 + FLASH_PROGRAM);
        sn0_emit(p, (SN0_R_T9 << 21) | 0x08); /* jr t9 */
        sn0_emit_nop(p);

        p->pos = FLASH_LOOP;
        emit_slot(p, MB_COUNT);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_i(p, OPC_DADDIU, SN0_R_T0, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit(p, (R_T3 << 21) | 0x08); /* jr t3 */
        sn0_emit_nop(p);

        p->pos = FLASH_PROGRAM;
        at = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S1, SN0_R_ZERO);
        sn0_patch_branch(p, at, FLASH_LOOP);
        if (which == CASE_FLASH_PEER) {
            emit_wait_word(p, MB_COUNT + 8 + 4);
        }
        sn0_emit_li64(p, SN0_R_T1, UNCACHED(BRIDGE_CONTROL));
        sn0_emit_i(p, SN0_OPC_LW, SN0_R_T1, SN0_R_T0, 0);
        sn0_emit_li(p, SN0_R_T8, 0x80000000);
        sn0_emit_or(p, SN0_R_T0, SN0_R_T0, SN0_R_T8);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_T1, SN0_R_T0, 0);
        sn0_emit_li64(p, SN0_R_T1, FLASH_KSEG1);
        sn0_emit_li(p, SN0_R_T0, 0x70);
        sn0_emit_i(p, OPC_SH, SN0_R_T1, SN0_R_T0, 0);
        sn0_emit_li(p, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_DONE0);
        at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
        sn0_patch_branch(p, at, FLASH_LOOP);
        return;
    case CASE_ERRORS:
        /* Each CPU reads an ECC-poisoned word; CPU 1 then takes a bus error. */
        sn0_emit_li64(p, SN0_R_T9, UNCACHED(HEART_REGS));
        sn0_emit_li64(p, SN0_R_T8, UNCACHED(HEART_WIDGET));
        cpu1 = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S1, SN0_R_ZERO);
        sn0_emit_li64(p, SN0_R_T1, UNCACHED(POISON(0)));
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T1, SN0_R_T0, 0);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T9, SN0_R_T0, 0x98);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T0, MB_MEMERR);
        sn0_emit_li(p, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_GO);
        sn0_emit_park(p);
        sn0_patch_branch(p, cpu1, p->pos);
        emit_wait_word(p, MB_GO);
        sn0_emit_li64(p, SN0_R_T1, UNCACHED(POISON(1)));
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T1, SN0_R_T0, 0);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T9, SN0_R_T0, 0x98);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T0, MB_MEMERR + 8);
        sn0_emit_li64(p, SN0_R_T0, 0x3ff7fc0f);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T8, SN0_R_T0, 0x68);
        sn0_emit_li64(p, SN0_R_T1, UNCACHED(EMPTY_STORE));
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T1, SN0_R_ZERO, 0);
        /* The flush: a HEART widget read and a sync. */
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T8, SN0_R_T0, 0);
        sn0_emit(p, 0x0000000f);
        sn0_emit_li64(p, SN0_R_T1, UNCACHED(EMPTY_LOAD));
        sn0_emit_i(p, SN0_OPC_LW, SN0_R_T1, SN0_R_T0, 0);
        break;
    case CASE_ARMED:
        /* Each CPU arms its own IPI bit and IP4, tells the host, spins. */
        sn0_emit_li64(p, SN0_R_T0, IPI_BIT(0));
        emit_dsllv(p, SN0_R_T0, SN0_R_T0, SN0_R_S1);
        sn0_emit_sll(p, SN0_R_T2, SN0_R_S1, 3);
        emit_daddu(p, SN0_R_T2, SN0_R_S0, SN0_R_T2);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_T0, 0);
        sn0_emit_li(p, SN0_R_T0,
                    SN0_STATUS_KERNEL | STATUS_IE | STATUS_IM_IP4);
        sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
        emit_slot(p, MB_ARMED);
        sn0_emit_li(p, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_T2, SN0_R_T0, 0);
        break;
    case CASE_IPI:
        cpu1 = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S1, SN0_R_ZERO);
        /* CPU 0: every interrupt but the count/compare one is enabled. */
        sn0_emit_li(p, SN0_R_T0,
                    SN0_STATUS_KERNEL | STATUS_IE | STATUS_IM_LOW);
        sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
        emit_wait_word(p, MB_ARMED);
        sn0_emit_li64(p, SN0_R_T0, IPI_BIT(1));
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, 0x20);
        sn0_emit_mfc0(p, SN0_R_T0, SN0_CP0_CAUSE);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_CAUSE0);
        /* The handler stores a word at 8 * id; CPU 1's is the second. */
        emit_wait_word(p, MB_TAKEN + 8);
        sn0_emit_li(p, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_DONE0);
        sn0_emit_park(p);
        /* CPU 1: take IP4 from mask 1 bit 47 alone. */
        sn0_patch_branch(p, cpu1, p->pos);
        sn0_emit_li64(p, SN0_R_T0, IPI_BIT(1));
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, 8);
        sn0_emit_li(p, SN0_R_T0,
                    SN0_STATUS_KERNEL | STATUS_IE | STATUS_IM_IP4);
        sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
        sn0_emit_li(p, SN0_R_T0, 1);
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, MB_ARMED);
        sn0_emit_park(p);
        return;
    }
    sn0_emit_park(p);
}

static QTestState *start_cpus(Case which, unsigned thread, unsigned cpus,
                              const char *extra)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *s;

    build_image(image, which);
    path = sn0_image_write(image, "octane-smp");
    s = qtest_initf("-M octane -m 128M -smp %u -cpu R10000 -accel "
                    "tcg,thread=%s -S -bios %s %s",
                    cpus, threading[thread], path, extra);
    unlink(path);
    return s;
}

static QTestState *start(Case which, unsigned thread, const char *extra)
{
    return start_cpus(which, thread, 2, extra);
}

static uint32_t wait_word(QTestState *s, uint64_t addr, const char *what)
{
    uint32_t value;
    SgiWait w;

    sgi_wait_start(&w, "%s", what);
    while (!(value = qtest_readl(s, addr)) && sgi_wait_continue(&w, 1000)) {
        /* poll */
    }
    return value;
}

static uint64_t wait_qword(QTestState *s, uint64_t addr, const char *what)
{
    uint64_t value;
    SgiWait w;

    sgi_wait_start(&w, "%s", what);
    while (!(value = qtest_readq(s, addr)) && sgi_wait_continue(&w, 1000)) {
        /* poll */
    }
    return value;
}

static void run(QTestState *s)
{
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
}

/* Both processors read their own number and store it in their own slot. */
static void test_processor_id(gconstpointer data)
{
    QTestState *s = start(CASE_ID, GPOINTER_TO_UINT(data), "");

    run(s);
    g_assert_cmphex(wait_qword(s, MAILBOX + MB_ID, "CPU 0 id"), ==, 0x5a00);
    g_assert_cmphex(wait_qword(s, MAILBOX + MB_ID + 8, "CPU 1 id"), ==,
                    0x5a01);
    /* A debugger or DMA access has no processor and counts as 0. */
    g_assert_cmphex(qtest_readq(s, HEART_REGS + 0x50000), ==, 0);
    qtest_quit(s);
}

/*
 * IPI bit 47 in mask 1 reaches CPU 1 alone, as Cause IP4, and the
 * clear register ends it.
 */
static void test_ipi(gconstpointer data)
{
    QTestState *s = start(CASE_IPI, GPOINTER_TO_UINT(data), "");

    run(s);
    g_assert_cmphex(wait_word(s, MAILBOX + MB_DONE0, "CPU 0 done"), ==, 1);
    g_assert_cmphex(qtest_readl(s, MAILBOX + MB_TAKEN + 8), ==, 1);
    g_assert_cmphex(qtest_readl(s, MAILBOX + MB_TAKEN), ==, 0);
    g_assert_cmphex((qtest_readl(s, MAILBOX + MB_HCAUSE + 8) >>
                     CAUSE_IP_SHIFT) & 0xff, ==, 0x10);
    g_assert_cmphex((qtest_readl(s, MAILBOX + MB_CAUSE0) >>
                     CAUSE_IP_SHIFT) & 0xff, ==, 0);
    g_assert_cmphex(qtest_readq(s, HEART_ISR), ==, 0);
    qtest_quit(s);
}

/* Each CPU's read of the masked pending word is ANDed with its own mask. */
static void test_masked_pending(gconstpointer data)
{
    QTestState *s = start(CASE_PENDING, GPOINTER_TO_UINT(data), "");

    qtest_writeq(s, HEART_REGS + 0x10000, 0x400);
    qtest_writeq(s, HEART_MASK1, 0x800);
    qtest_writeq(s, HEART_SET_ISR, 0x1c00);
    run(s);
    g_assert_cmphex(wait_qword(s, MAILBOX + MB_PENDING, "CPU 0 pending"), ==,
                    0x400);
    g_assert_cmphex(wait_qword(s, MAILBOX + MB_PENDING + 8, "CPU 1 pending"),
                    ==, 0x800);
    g_assert_cmphex(qtest_readq(s, HEART_ISR), ==, 0x1c00);
    qtest_quit(s);
}

/*
 * A bit enabled in both masks raises both processors' lines: IRIX arms the
 * HEART exception bit in every processor's mask and expects each to take it.
 */
static void test_ipi_both_masks(gconstpointer data)
{
    QTestState *s = start(CASE_PENDING, GPOINTER_TO_UINT(data), "");

    qtest_writeq(s, HEART_REGS + 0x10000, IPI_BIT(1));
    qtest_writeq(s, HEART_MASK1, IPI_BIT(1));
    qtest_writeq(s, HEART_SET_ISR, IPI_BIT(1));
    run(s);
    for (unsigned n = 0; n < 2; n++) {
        g_assert_cmphex(wait_word(s, MAILBOX + MB_CAUSE + 8 * n,
                                  "Cause") >> CAUSE_IP_SHIFT & 0xff, ==,
                        0x10);
    }
    qtest_quit(s);
}

/* The memory-error word and the widget-error latches name the calling CPU. */
static void test_requester_fields(gconstpointer data)
{
    QTestState *s = start(CASE_ERRORS, GPOINTER_TO_UINT(data), "");

    qtest_writeq(s, HEART_REGS, ECC_ENABLE | ECC_GENERATE);
    qtest_writeq(s, POISON(0), 0x0123456789abcdefULL);
    qtest_writeq(s, POISON(1), 0xfedcba9876543210ULL);
    qtest_writeq(s, HEART_REGS, ECC_ENABLE);
    run(s);
    g_assert_cmpuint(wait_qword(s, MAILBOX + MB_MEMERR, "CPU 0 error") >> 43 &
                     3, ==, 0);
    g_assert_cmpuint(wait_qword(s, MAILBOX + MB_MEMERR + 8, "CPU 1 error") >>
                     43 & 3, ==, 1);
    wait_word(s, MAILBOX + MB_TAKEN + 8, "CPU 1 bus error");
    g_assert_cmphex(qtest_readq(s, HEART_WIDGET + 0x70), ==, 1ULL << 22);
    g_assert_cmphex(qtest_readq(s, HEART_WIDGET + 0x90), ==,
                    0xd000 | 1ULL << 18);
    qtest_quit(s);
}

/* A system reset resets both processors, which run the reset vector again,
 * and HEART. */
static void test_reset_both(gconstpointer data)
{
    QTestState *s = start(CASE_BOOTS, GPOINTER_TO_UINT(data), "");
    SgiWait w;

    qtest_writeq(s, HEART_REGS, 1ULL << 13);
    qtest_writeq(s, HEART_REGS + 0x10000, 0x5);
    qtest_writeq(s, HEART_MASK1, 0x1234);
    qtest_writeq(s, HEART_SET_ISR, 0x30);
    run(s);
    for (unsigned n = 0; n < 2; n++) {
        g_assert_cmpuint(wait_qword(s, MAILBOX + MB_COUNT + 8 * n, "boot"),
                         ==, 1);
    }
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    for (unsigned n = 0; n < 2; n++) {
        sgi_wait_start(&w, "CPU %u back at the reset vector", n);
        while (qtest_readq(s, MAILBOX + MB_COUNT + 8 * n) < 2 &&
               sgi_wait_continue(&w, 1000)) {
            /* poll */
        }
        g_assert_cmpuint(qtest_readq(s, MAILBOX + MB_COUNT + 8 * n), ==, 2);
    }
    g_assert_cmphex(qtest_readq(s, HEART_REGS), ==, 0);
    g_assert_cmphex(qtest_readq(s, HEART_REGS + 0x10000), ==, 0);
    g_assert_cmphex(qtest_readq(s, HEART_MASK1), ==, 0);
    g_assert_cmphex(qtest_readq(s, HEART_ISR), ==, 0);
    qtest_quit(s);
}

static uint64_t counter(QTestState *s, unsigned n)
{
    return qtest_readq(s, MAILBOX + MB_COUNT + 8 * n);
}

static void wait_counter(QTestState *s, unsigned n, uint64_t above)
{
    SgiWait w;

    sgi_wait_start(&w, "CPU %u counting past %" PRIu64, n, above);
    while (counter(s, n) <= above && sgi_wait_continue(&w, 1000)) {
        /* poll */
    }
    g_assert_cmpuint(counter(s, n), >, above);
}

static void set_mode(QTestState *s, uint64_t bits, bool on)
{
    uint64_t mode = qtest_readq(s, HEART_REGS);

    qtest_writeq(s, HEART_REGS, on ? mode | bits : mode & ~bits);
}

#define STILL_US        300000

/* A hold lands on the CPU's own thread: wait until its counter is flat. */
static uint64_t wait_held(QTestState *s, unsigned n)
{
    uint64_t held;
    SgiWait w;

    sgi_wait_start(&w, "CPU %u stopping", n);
    do {
        held = counter(s, n);
        g_usleep(50000);
    } while (counter(s, n) != held && sgi_wait_continue(&w, 0));
    return held;
}

/*
 * Mode bit 60+n freezes CPU n, which resumes where it stopped; bits of absent
 * CPUs do nothing and a system reset releases the hold.
 */
static void test_disable_holds(gconstpointer data)
{
    QTestState *s = start(CASE_COUNTER, GPOINTER_TO_UINT(data), "");
    uint64_t held;

    run(s);
    wait_counter(s, 1, 0);
    set_mode(s, HOLD(2) | HOLD(3), true);
    wait_counter(s, 1, counter(s, 1) + COUNTS);
    set_mode(s, HOLD(1), true);
    held = wait_held(s, 1);
    wait_counter(s, 0, counter(s, 0) + COUNTS);
    g_assert_cmpuint(counter(s, 1), ==, held);

    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    run(s);
    wait_counter(s, 0, counter(s, 0) + COUNTS);
    g_assert_cmpuint(counter(s, 1), ==, held);

    set_mode(s, HOLD(1), false);
    wait_counter(s, 1, held + COUNTS);
    g_assert_cmpuint(qtest_readq(s, MAILBOX + MB_ENTRIES + 8), ==, 1);

    set_mode(s, HOLD(1), true);
    held = wait_held(s, 1);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    wait_counter(s, 1, held);
    g_assert_cmpuint(qtest_readq(s, MAILBOX + MB_ENTRIES + 8), ==, 2);
    g_assert_cmphex(qtest_readq(s, HEART_REGS) >> 60, ==, 0);
    qtest_quit(s);
}

/* A hold released while the machine is stopped must not start the CPU. */
static void test_release_while_stopped(gconstpointer data)
{
    QTestState *s = start(CASE_COUNTER, GPOINTER_TO_UINT(data), "");
    uint64_t held;

    run(s);
    wait_counter(s, 1, 0);
    set_mode(s, HOLD(1), true);
    wait_counter(s, 0, counter(s, 0) + COUNTS);
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    held = counter(s, 1);
    set_mode(s, HOLD(1), false);
    g_usleep(STILL_US);
    g_assert_cmpuint(counter(s, 1), ==, held);
    run(s);
    wait_counter(s, 1, held + COUNTS);
    qtest_quit(s);
}

/* A processor writes the hold and the release of another itself. */
static void test_vcpu_holds(gconstpointer data)
{
    QTestState *s = start(CASE_VCPU_HOLD, GPOINTER_TO_UINT(data), "");
    uint64_t held;

    run(s);
    wait_word(s, MAILBOX + MB_ARMED, "CPU 0 holds CPU 1");
    g_assert_cmphex(qtest_readq(s, HEART_REGS) >> 60, ==, 2);
    held = wait_held(s, 1);
    g_usleep(STILL_US);
    g_assert_cmpuint(counter(s, 1), ==, held);
    qtest_writel(s, MAILBOX + MB_GO, 1);
    wait_word(s, MAILBOX + MB_DONE0, "CPU 0 releases CPU 1");
    g_assert_cmphex(qtest_readq(s, HEART_REGS) >> 60, ==, 0);
    wait_counter(s, 1, held + COUNTS);
    qtest_quit(s);
}

/* Stop and continue while a CPU holds and releases another in a loop. */
static void test_stop_under_holds(gconstpointer data)
{
    QTestState *s = start(CASE_HAMMER, GPOINTER_TO_UINT(data), "");

    run(s);
    for (unsigned i = 0; i < 20; i++) {
        qtest_qmp_assert_success(s, "{'execute':'stop'}");
        run(s);
    }
    wait_counter(s, 1, counter(s, 1) + COUNTS);
    qtest_quit(s);
}

/*
 * One store releases a held CPU and requests a cold reset: the release must
 * not undo the pause the reset starts, and the CPU re-enters the reset vector.
 */
static void test_release_with_reset(gconstpointer data)
{
    QTestState *s = start(CASE_COUNTER, GPOINTER_TO_UINT(data), "");
    uint64_t held;
    SgiWait w;

    run(s);
    wait_counter(s, 1, 0);
    set_mode(s, HOLD(1), true);
    held = wait_held(s, 1);
    qtest_writeq(s, HEART_REGS, 1ULL << 23);
    sgi_wait_start(&w, "CPU 1 back at the reset vector");
    while (qtest_readq(s, MAILBOX + MB_ENTRIES + 8) < 2 &&
           sgi_wait_continue(&w, 1000)) {
        /* poll */
    }
    g_assert_cmpuint(qtest_readq(s, MAILBOX + MB_ENTRIES + 8), ==, 2);
    wait_counter(s, 1, held);
    qtest_quit(s);
}

/* The status word carries one present bit per fitted CPU. */
static void test_status(gconstpointer data)
{
    QTestState *s = start(CASE_ID, GPOINTER_TO_UINT(data), "");

    g_assert_cmphex(qtest_readq(s, HEART_REGS + 0x80), ==, 0x138);
    qtest_quit(s);
}

/*
 * Cached code and data keep running from the flash while the chip is in
 * status mode, as the processor's caches would; a bus read sees the status.
 */
static void check_cached_flash(Case which, unsigned thread, unsigned cpus)
{
    QTestState *s = start_cpus(which, thread, cpus, "");

    run(s);
    wait_word(s, MAILBOX + MB_DONE0, "CPU 0 issues the status command");
    g_assert_cmphex(qtest_readw(s, FLASH_PHYS), ==, FLASH_STATUS);
    for (unsigned n = cpus; n-- > 0;) {
        wait_counter(s, n, counter(s, n) + COUNTS);
    }
    g_assert_cmphex(qtest_readw(s, FLASH_PHYS), ==, FLASH_STATUS);
    qtest_quit(s);
}

static void test_cached_flash(gconstpointer data)
{
    check_cached_flash(CASE_FLASH, GPOINTER_TO_UINT(data), 1);
}

/* CPU 0 programs the flash while CPU 1 loops in it. */
static void test_cached_flash_peer(gconstpointer data)
{
    check_cached_flash(CASE_FLASH_PEER, GPOINTER_TO_UINT(data), 2);
}

#define MAILBOX_PHYS    0xc00u
#define MAILBOX_KSEG_HI 0xa000
#define BE_ENTRY        0x400
#define LE_RAM_ENTRY    0x600000u
#define LE_FLASH_ENTRY  0x800
#define LE_DISPATCH     0x8444
#define BANK_128M_WRAP  (0x80030000u | 0x1f0)
#define RESTART_IMAGE   0x10000

#include "sgi-restart-le.h"

static void build_restart_image(uint8_t *img)
{
    Code c = { .b = img, .pos = BE_ENTRY, .be = true };

    memset(img, 0, RESTART_IMAGE);
    stl_be_p(img, 0x10210010);
    stl_be_p(img + 0x44, 0x10000000 | (uint16_t)((BE_ENTRY - 0x44 - 4) / 4));
    stl_le_p(img + LE_DISPATCH, 0x10000000 |
             (uint16_t)((LE_FLASH_ENTRY - LE_DISPATCH - 4) / 4));
    emit_stub(&c, BE_BASE, BE_DONE, STUB_COUNT);
    c.pos = LE_FLASH_ENTRY;
    c.be = false;
    emit_stub(&c, LE_BASE, LE_DONE, STUB_COUNT);
}

/* Both CPUs run the stub big-endian, then again after a little-endian restart. */
static void test_restart_le(gconstpointer data)
{
    g_autofree uint8_t *img = g_malloc(RESTART_IMAGE);
    g_autofree char *bios = NULL;
    uint8_t stub[0x100] = { };
    Code c = { .b = stub };
    QTestState *qts;
    int fd = g_file_open_tmp("octane-smp-le-XXXXXX", &bios, NULL);

    g_assert_cmpint(fd, >=, 0);
    build_restart_image(img);
    g_assert_cmpint(write(fd, img, RESTART_IMAGE), ==, RESTART_IMAGE);
    close(fd);
    qts = qtest_initf("-M octane,x-heart-bank-wrap=on -m 128M -smp 2 "
                      "-cpu R10000 -bios %s -accel tcg,thread=%s",
                      bios, threading[GPOINTER_TO_UINT(data)]);
    unlink(bios);

    check_order(qts, true, 2);
    qtest_writel(qts, HEART_REGS + 0x20, BANK_128M_WRAP);
    emit_stub(&c, LE_BASE, LE_DONE, STUB_COUNT);
    qtest_memwrite(qts, LE_RAM_ENTRY, stub, c.pos);
    restart(qts, LE_RAM_ENTRY);
    check_order(qts, false, 2);
    g_assert_true(order_is(qts, "little"));
    qtest_quit(qts);
}

/*
 * Both armed CPUs migrate mid-spin and still take their IPI. They store once
 * and spin: a guest that keeps storing trips a dirty-page assertion.
 */
static void test_migrate(gconstpointer data)
{
    unsigned thread = GPOINTER_TO_UINT(data);
    g_autofree char *dir = g_dir_make_tmp("octane-smp-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migrate.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start(CASE_ARMED, thread, "");
    QTestState *to = start(CASE_ARMED, thread, "-incoming defer");

    run(from);
    wait_word(from, MAILBOX + MB_ARMED, "CPU 0 armed");
    wait_word(from, MAILBOX + MB_ARMED + 8, "CPU 1 armed");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    sgi_migrate_resume(to);
    qtest_writeq(to, HEART_SET_ISR, IPI_BIT(0) | IPI_BIT(1));
    for (unsigned n = 0; n < 2; n++) {
        wait_word(to, MAILBOX + MB_TAKEN + 8 * n, "IPI after migration");
        g_assert_cmphex((qtest_readl(to, MAILBOX + MB_HCAUSE + 8 * n) >>
                         CAUSE_IP_SHIFT) & 0xff, ==, 0x10);
    }
    g_assert_cmphex(qtest_readq(to, HEART_ISR), ==, 0);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    rmdir(dir);
}

/* A held CPU migrates held, and runs on once released on the destination. */
static void test_migrate_held(gconstpointer data)
{
    unsigned thread = GPOINTER_TO_UINT(data);
    g_autofree char *dir = g_dir_make_tmp("octane-smp-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migrate.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start(CASE_COUNTER, thread, "");
    QTestState *to = start(CASE_COUNTER, thread, "-incoming defer");
    uint64_t held;

    run(from);
    wait_counter(from, 1, 0);
    set_mode(from, HOLD(1), true);
    wait_counter(from, 0, counter(from, 0) + COUNTS);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    held = counter(from, 1);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    g_assert_cmphex(qtest_readq(to, HEART_REGS) >> 60, ==, 2);
    wait_counter(to, 0, counter(to, 0) + COUNTS);
    g_assert_cmpuint(counter(to, 1), ==, held);
    set_mode(to, HOLD(1), false);
    wait_counter(to, 1, held + COUNTS);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    rmdir(dir);
}

/* A third processor is more than the board fits. */
static void test_refusals(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "octane", "-smp", "3", "-display",
        "none", NULL
    };
    g_autofree char *error_output = NULL;
    int status;

    g_assert_true(sgi_spawn_refused((char **)args, 0, NULL, &error_output,
                                    &status, NULL));
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output, "max CPUs supported by machine "
                            "'octane' is 2"));
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*fn)(gconstpointer);
    } cases[] = {
        { "processor-id", test_processor_id },
        { "ipi", test_ipi },
        { "masked-pending", test_masked_pending },
        { "ipi-both-masks", test_ipi_both_masks },
        { "requester-fields", test_requester_fields },
        { "reset-both", test_reset_both },
        { "disable-holds", test_disable_holds },
        { "release-while-stopped", test_release_while_stopped },
        { "vcpu-holds", test_vcpu_holds },
        { "stop-under-holds", test_stop_under_holds },
        { "release-with-reset", test_release_with_reset },
        { "status", test_status },
        { "cached-flash", test_cached_flash },
        { "cached-flash-peer", test_cached_flash_peer },
        { "restart-le", test_restart_le },
        { "migrate", test_migrate },
        { "migrate-held", test_migrate_held },
    };

    g_test_init(&argc, &argv, NULL);
    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return g_test_run();
    }
    qtest_add_func("/octane/smp/refusals", test_refusals);
    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        for (unsigned t = 0; t < ARRAY_SIZE(threading); t++) {
            g_autofree char *path = g_strdup_printf(
                "/octane/smp/%s/%s", threading[t], cases[i].name);

            qtest_add_data_func(path, GUINT_TO_POINTER(t), cases[i].fn);
        }
    }
    return g_test_run();
}
