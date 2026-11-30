/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* R3000A on a bare Malta board; a stand-in ROM logs every vector taken. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-wait.h"
#include "sgi-migrate.h"
#include "sgi-mips-emit.h"

#define MAILBOX     0x1000
#define KSEG1       0xa0000000u
#define LOG_BASE    0x400
#define LOG_STRIDE  0x20
#define RESUME      0xb0
#define POP_CLEAR   0xb4
#define VECTOR_ID   0xa8
#define COUNT       0xac
#define SR_BEV      0x00400000u
#define SR_CU1      0x20000000u
#define SR_KUC      0x00000002u
#define SR_IEC      0x00000001u
#define SR_IM0      0x00000100u
#define SR_IM2      0x00000400u
#define SR_ISC      0x00010000u
#define SR_SWC      0x00020000u
#define SR_CM       0x00080000u

#define OP_TLBR     0x42000001u
#define OP_TLBWI    0x42000002u
#define OP_TLBWR    0x42000006u
#define OP_TLBP     0x42000008u
#define OP_RFE      0x42000010u
#define LO_G        0x100u
#define LO_V        0x200u
#define LO_D        0x400u
#define LO_N        0x800u

/* Registers by name; k0 holds the mailbox for the programs too. */
enum { ZERO = 0, AT = 1, T0 = 8, T1 = 9, T2 = 10, T3 = 11, S0 = 16, S1 = 17,
       S2 = 18, S3 = 19, S4 = 20, S5 = 21, S6 = 22, S7 = 23, K0 = 26, K1 = 27,
       RA = 31 };
enum { C0_INDEX = 0, C0_RANDOM = 1, C0_ENTRYLO = 2, C0_CONTEXT = 4,
       C0_BADVADDR = 8, C0_ENTRYHI = 10, C0_STATUS = 12, C0_CAUSE = 13,
       C0_EPC = 14, C0_PRID = 15 };

static char *image_path;
static uint32_t program[768];
static unsigned int length;
static uint32_t next_code;

static uint32_t here(void)
{
    return KSEG1 | (next_code + length * 4);
}

static void emit(uint32_t word)
{
    g_assert_cmpuint(length, <, G_N_ELEMENTS(program));
    program[length++] = word;
}

static void constant(unsigned int reg, uint32_t value)
{
    emit(mips_lui(reg, value >> 16));
    emit(mips_ori(reg, reg, value & 0xffff));
}

static void cp0_write(unsigned int reg, uint32_t value)
{
    constant(T0, value);
    emit(mips_mtc0(T0, reg));
    emit(mips_nop());
}

static void cp0_read(unsigned int reg, unsigned int offset)
{
    emit(mips_mfc0(T0, reg));
    emit(mips_sw(T0, K0, offset));
}

static void tlb_write(unsigned int index, uint32_t hi, uint32_t lo)
{
    constant(T0, hi);
    emit(mips_mtc0(T0, C0_ENTRYHI));
    constant(T0, lo);
    emit(mips_mtc0(T0, C0_ENTRYLO));
    constant(T0, index << 8);
    emit(mips_mtc0(T0, C0_INDEX));
    emit(OP_TLBWI);
    emit(mips_nop());
}

/* Enter @user_pc after RFE pops the Status stack @sr, in a jr delay slot. */
static void enter_user(uint32_t user_pc, uint32_t sr)
{
    uint32_t resume = here() + 11 * 4;

    constant(T0, resume);
    emit(mips_sw(T0, K0, RESUME));
    constant(T0, sr);
    emit(mips_mtc0(T0, C0_STATUS));
    emit(mips_nop());
    constant(T1, user_pc);
    emit(mips_rtype(T1, 0, 0, 0, 0x08)); /* jr t1 */
    emit(OP_RFE);
    g_assert_cmphex(here(), ==, resume);
}

static uint32_t rd(QTestState *qts, unsigned int offset)
{
    return qtest_readl(qts, MAILBOX + offset);
}

static void wr(QTestState *qts, unsigned int offset, uint32_t value)
{
    qtest_writel(qts, MAILBOX + offset, value);
}

static void run_until(QTestState *qts, unsigned int offset, uint32_t old,
                      const char *what)
{
    SgiWait wait;

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "%s", what);
    while (rd(qts, offset) == old) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_qmp_eventwait(qts, "STOP");
}

/* Hand the emitted program to the stand-in ROM and clear it for the next. */
static void start_program(QTestState *qts)
{
    uint8_t bytes[sizeof(program)];

    emit(mips_rtype(RA, 0, 0, 0, 0x08)); /* jr ra */
    emit(mips_nop());
    for (unsigned int i = 0; i < length; i++) {
        stl_be_p(bytes + i * 4, program[i]);
    }
    qtest_memwrite(qts, next_code, bytes, length * 4);
    wr(qts, 4, 0);
    wr(qts, 0, KSEG1 | next_code);
    next_code += 0x1000;
    length = 0;
}

/* Run the emitted program to its return. */
static void execute(QTestState *qts)
{
    start_program(qts);
    run_until(qts, 4, 0, "R3000 program completion");
}

/* Let a program that ends in a spin settle, then stop it. */
static void run_to_spin(QTestState *qts)
{
    start_program(qts);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_usleep(300 * 1000);
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_qmp_eventwait(qts, "STOP");
}

/* A branch to itself, and its delay slot; returns the branch's address. */
static uint32_t emit_spin(void)
{
    uint32_t spin = here();

    emit(mips_branch(MIPS_OPC_BEQ, ZERO, ZERO, -1));
    emit(mips_nop());
    return spin;
}

static QTestState *start_with(const char *extra)
{
    g_autofree char *quoted = g_shell_quote(image_path);
    QTestState *qts = qtest_initf("-M malta -m 64M -cpu R3000A -bios %s "
                                  "-nic none -accel tcg -S %s", quoted, extra);

    next_code = 0x4000;
    length = 0;
    run_until(qts, 8, 0, "R3000 reset-vector entry");
    return qts;
}

static QTestState *start(void)
{
    return start_with("");
}

/* One logged exception: n counts from the first one this machine took. */
static uint32_t logged(QTestState *qts, unsigned int n, unsigned int field)
{
    return rd(qts, LOG_BASE + n * LOG_STRIDE + field * 4);
}

enum { L_CAUSE, L_EPC, L_BADVADDR, L_STATUS, L_CONTEXT, L_ENTRYHI, L_VECTOR };

#define CAUSE_CODE(c)   (((c) >> 2) & 0x1f)
#define CAUSE_CE(c)     (((c) >> 28) & 3)
#define CAUSE_BD        0x80000000u

static void test_reset(void)
{
    QTestState *qts = start();

    for (unsigned int i = 0; i < 2; i++) {
        g_assert_cmphex(rd(qts, 0x20), ==, SR_BEV);
        g_assert_cmphex(rd(qts, 0x24), ==, 0x00000230);
        g_assert_cmpuint(rd(qts, 8), ==, i + 1);
        qtest_system_reset(qts);
        run_until(qts, 8, i + 1, "R3000 reset-vector entry");
    }
    qtest_quit(qts);
}

/* Random restarts at 63 on reset (IDT R30xx manual, page 6-4), however late. */
static void test_random_reset(void)
{
    QTestState *qts = start_with("-icount shift=0,sleep=off");

    for (unsigned int i = 0; i < 5; i++) {
        g_assert_cmpuint(rd(qts, 0x28) >> 8, >=, 55);
        g_assert_cmpuint(rd(qts, 0x28) >> 8, <=, 63);
        qtest_system_reset(qts);
        run_until(qts, 8, i + 1, "R3000 reset-vector entry");
    }
    qtest_quit(qts);
}

static void test_status_mask(void)
{
    QTestState *qts = start();

    /* Leave IM, IsC and SwC clear: no interrupt, no cache isolation. */
    cp0_write(C0_STATUS, 0xfffc00fc);
    cp0_read(C0_STATUS, 0x40);
    cp0_write(C0_STATUS, SR_BEV);
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0xf244003c);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

static void test_cp0_map(void)
{
    static const unsigned int absent[] = { 3, 5, 6, 7, 9, 11, 16, 17, 20, 30 };
    QTestState *qts = start();

    constant(T1, 0xdeadbeef);
    for (unsigned int i = 0; i < G_N_ELEMENTS(absent); i++) {
        emit(mips_rtype(T1, ZERO, T0, 0, 0x21)); /* move t0, t1 */
        emit(mips_mfc0(T0, absent[i]));
        emit(mips_sw(T0, K0, 0x40 + 4 * i));
        emit(mips_mtc0(T1, absent[i]));
    }
    constant(T1, 0xffffffff);
    emit(mips_mtc0(T1, C0_INDEX));
    cp0_read(C0_INDEX, 0x80);
    emit(mips_mtc0(T1, C0_ENTRYLO));
    cp0_read(C0_ENTRYLO, 0x84);
    emit(mips_mtc0(T1, C0_CONTEXT));
    cp0_read(C0_CONTEXT, 0x88);
    emit(mips_mtc0(T1, C0_ENTRYHI));
    cp0_read(C0_ENTRYHI, 0x8c);
    emit(mips_mtc0(T1, C0_BADVADDR));
    cp0_read(C0_BADVADDR, 0x90);
    emit(mips_mtc0(T1, C0_PRID));
    cp0_read(C0_PRID, 0x94);
    constant(T1, 0x12345678);
    emit(mips_mtc0(T1, C0_EPC));
    cp0_read(C0_EPC, 0x98);
    execute(qts);
    for (unsigned int i = 0; i < G_N_ELEMENTS(absent); i++) {
        g_assert_cmphex(rd(qts, 0x40 + 4 * i), ==, 0);
    }
    g_assert_cmphex(rd(qts, 0x80), ==, 0x00003f00);
    g_assert_cmphex(rd(qts, 0x84), ==, 0xffffff00);
    g_assert_cmphex(rd(qts, 0x88), ==, 0xffe00000);
    g_assert_cmphex(rd(qts, 0x8c), ==, 0xffffffc0);
    g_assert_cmphex(rd(qts, 0x90), ==, 0);
    g_assert_cmphex(rd(qts, 0x94), ==, 0x230);
    g_assert_cmphex(rd(qts, 0x98), ==, 0x12345678);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* The Status stack as exception entry pushes it and RFE pops it. */
static uint32_t stack_push(uint32_t sr)
{
    return (sr & ~0x3fu) | ((sr << 2) & 0x3c);
}

static uint32_t stack_pop(uint32_t sr)
{
    return (sr & ~0xfu) | ((sr >> 2) & 0xf);
}

#define POPPED  0x900

/* Every kernel-mode stack value: the pushed Status and the one RFE restores. */
static void test_exception_stack(void)
{
    QTestState *qts = start();
    uint32_t syscall_pc[32];

    for (unsigned int i = 0; i < 32; i++) {
        /* KUc stays clear so the stand-in's own code keeps kernel mode. */
        uint32_t sr = SR_BEV | (i & 1) | ((i >> 1) << 2);

        cp0_write(C0_STATUS, sr);
        syscall_pc[i] = here();
        emit(0x0000000c); /* syscall */
        cp0_read(C0_STATUS, POPPED + 4 * i);
        if (i % 8 == 7) {
            execute(qts);
        }
    }
    g_assert_cmpuint(rd(qts, COUNT), ==, 32);
    for (unsigned int i = 0; i < 32; i++) {
        uint32_t sr = SR_BEV | (i & 1) | ((i >> 1) << 2);

        g_assert_cmpuint(CAUSE_CODE(logged(qts, i, L_CAUSE)), ==, 8);
        g_assert_cmphex(logged(qts, i, L_EPC), ==, syscall_pc[i]);
        g_assert_cmphex(logged(qts, i, L_STATUS), ==, stack_push(sr));
        g_assert_cmpuint(logged(qts, i, L_VECTOR), ==, 2);
        g_assert_cmphex(rd(qts, POPPED + 4 * i), ==,
                        stack_pop(stack_push(sr)));
    }
    qtest_quit(qts);
}

/* KUc set, code in a mapped user page: the handler clears KUp to return. */
static void test_exception_stack_user(void)
{
    QTestState *qts = start();
    uint8_t bytes[4];

    stl_be_p(bytes, 0x0000000c); /* syscall */
    qtest_memwrite(qts, 0x3000, bytes, sizeof(bytes));
    tlb_write(3, 0x00100040, 0x00003600);
    cp0_write(C0_ENTRYHI, 0x00000040);
    for (unsigned int i = 0; i < 32; i++) {
        uint32_t sr = SR_BEV | (i & 1) | ((i >> 1) << 2);

        constant(T0, 0x8);
        emit(mips_sw(T0, K0, POP_CLEAR));
        enter_user(0x00100000, sr);
        cp0_read(C0_STATUS, POPPED + 4 * i);
        if (i % 8 == 7) {
            execute(qts);
        }
    }
    g_assert_cmpuint(rd(qts, COUNT), ==, 32);
    for (unsigned int i = 0; i < 32; i++) {
        uint32_t sr = SR_BEV | (i & 1) | ((i >> 1) << 2);
        uint32_t pushed = stack_push(stack_pop(sr));

        g_assert_cmpuint(CAUSE_CODE(logged(qts, i, L_CAUSE)), ==, 8);
        g_assert_cmphex(logged(qts, i, L_EPC), ==, 0x00100000);
        g_assert_cmphex(logged(qts, i, L_STATUS), ==, pushed);
        g_assert_cmphex(rd(qts, POPPED + 4 * i), ==, stack_pop(pushed & ~0x8u));
    }
    qtest_quit(qts);
}

static void test_delay_slot(void)
{
    QTestState *qts = start();
    uint32_t branch, target;

    branch = here();
    emit(mips_branch(MIPS_OPC_BEQ, ZERO, ZERO, 1));
    emit(0x0000000c); /* syscall, in the delay slot */
    emit(mips_nop());
    target = here();
    wr(qts, RESUME, target);
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 1);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 8);
    g_assert_cmphex(logged(qts, 0, L_CAUSE) & CAUSE_BD, ==, CAUSE_BD);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, branch);
    qtest_quit(qts);
}

/* KUc is user mode: the next kseg1 fetch faults. Clearing KUp retries it. */
static void test_user_mode(void)
{
    QTestState *qts = start();
    uint32_t fetch_pc;

    constant(T0, SR_BEV | SR_KUC);
    emit(mips_mtc0(T0, C0_STATUS));
    fetch_pc = here();
    emit(mips_nop());
    cp0_read(C0_STATUS, 0x40);
    wr(qts, POP_CLEAR, 0x8);
    wr(qts, RESUME, fetch_pc);
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 1);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 4);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, fetch_pc);
    g_assert_cmphex(logged(qts, 0, L_BADVADDR), ==, fetch_pc);
    g_assert_cmphex(logged(qts, 0, L_STATUS), ==, SR_BEV | 0x8);
    g_assert_cmphex(rd(qts, 0x40), ==, SR_BEV);
    qtest_quit(qts);
}

static void test_coprocessor_unusable(void)
{
    QTestState *qts = start();

    emit(0x44800000); /* mtc1 zero, f0, with CU1 clear */
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 1);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 11);
    g_assert_cmpuint(CAUSE_CE(logged(qts, 0, L_CAUSE)), ==, 1);
    qtest_quit(qts);
}

/* Misaligned data and jump targets are address errors, in a delay slot too. */
static void test_address_errors(void)
{
    QTestState *qts = start();
    uint32_t target = KSEG1 | 0x2002;
    uint32_t branch, after;

    constant(T0, 0x80002000);
    emit(mips_lw(T1, T0, 1));
    emit(mips_sw(T1, T0, 2));
    emit(mips_itype(0x21, T0, T1, 1)); /* lh t1, 1(t0) */
    emit(mips_itype(0x29, T0, T1, 3)); /* sh t1, 3(t0) */
    emit(mips_lw(T1, T0, 2));
    execute(qts);
    /* The fetch at the target faults; resume at the end of the program. */
    constant(T1, target);
    emit(mips_rtype(T1, 0, 0, 0, 0x08)); /* jr t1 */
    emit(mips_nop());
    wr(qts, RESUME, here());
    execute(qts);
    /* A load in a delay slot: EPC is the branch and BD is set. */
    constant(T0, 0x80002000);
    branch = here();
    emit(mips_branch(MIPS_OPC_BEQ, ZERO, ZERO, 1));
    emit(mips_lw(T1, T0, 2));
    emit(mips_nop());
    after = here();
    wr(qts, RESUME, after);
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 7);
    for (unsigned int n = 0; n < 7; n++) {
        g_assert_cmpuint(CAUSE_CODE(logged(qts, n, L_CAUSE)), ==,
                         n == 1 || n == 3 ? 5 : 4);
        g_assert_cmpuint(logged(qts, n, L_VECTOR), ==, 2);
    }
    g_assert_cmphex(logged(qts, 0, L_BADVADDR), ==, 0x80002001);
    g_assert_cmphex(logged(qts, 1, L_BADVADDR), ==, 0x80002002);
    g_assert_cmphex(logged(qts, 2, L_BADVADDR), ==, 0x80002001);
    g_assert_cmphex(logged(qts, 3, L_BADVADDR), ==, 0x80002003);
    g_assert_cmphex(logged(qts, 4, L_BADVADDR), ==, 0x80002002);
    g_assert_cmphex(logged(qts, 5, L_BADVADDR), ==, target);
    g_assert_cmphex(logged(qts, 5, L_EPC), ==, target);
    g_assert_cmphex(logged(qts, 6, L_BADVADDR), ==, 0x80002002);
    g_assert_cmphex(logged(qts, 6, L_EPC), ==, branch);
    g_assert_cmphex(logged(qts, 6, L_CAUSE) & CAUSE_BD, ==, CAUSE_BD);
    qtest_quit(qts);
}

static void test_software_interrupt(void)
{
    QTestState *qts = start();
    uint32_t after_unmask, resume;

    cp0_write(C0_STATUS, SR_BEV | SR_IM0);
    cp0_write(C0_CAUSE, 0x100);
    cp0_read(C0_CAUSE, 0x40); /* pending, but IEc is clear */
    constant(T0, SR_BEV | SR_IM0 | SR_IEC);
    emit(mips_mtc0(T0, C0_STATUS));
    after_unmask = here();
    emit(mips_nop());
    emit(mips_nop());
    resume = here();
    cp0_read(C0_STATUS, 0x44);
    wr(qts, RESUME, resume);
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 1);
    g_assert_cmphex(rd(qts, 0x40) & 0x300, ==, 0x100);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 0);
    g_assert_cmphex(logged(qts, 0, L_CAUSE) & 0x300, ==, 0x100);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, after_unmask);
    g_assert_cmphex(logged(qts, 0, L_STATUS), ==, SR_BEV | SR_IM0 | 0x4);
    g_assert_cmphex(rd(qts, 0x44), ==, SR_BEV | SR_IM0 | SR_IEC);
    qtest_quit(qts);
}


static void test_tlb_entries(void)
{
    QTestState *qts = start();

    tlb_write(5, 0x00400040, 0x00002600);
    tlb_write(9, 0x00500000, 0x00003f00);
    /* Read entry 5 back through TLBR after scrubbing the registers. */
    cp0_write(C0_ENTRYHI, 0);
    cp0_write(C0_ENTRYLO, 0);
    cp0_write(C0_INDEX, 5 << 8);
    emit(OP_TLBR);
    emit(mips_nop());
    cp0_read(C0_ENTRYHI, 0x40);
    cp0_read(C0_ENTRYLO, 0x44);
    cp0_write(C0_INDEX, 9 << 8);
    emit(OP_TLBR);
    emit(mips_nop());
    cp0_read(C0_ENTRYLO, 0x48);
    /* A match by ASID, a miss for another ASID, a global match. */
    cp0_write(C0_ENTRYHI, 0x00400040);
    emit(OP_TLBP);
    cp0_read(C0_INDEX, 0x4c);
    cp0_write(C0_ENTRYHI, 0x00400080);
    emit(OP_TLBP);
    cp0_read(C0_INDEX, 0x50);
    cp0_write(C0_ENTRYHI, 0x005001c0);
    emit(OP_TLBP);
    cp0_read(C0_INDEX, 0x54);
    /* TLBWR never lands in the eight entries software keeps for TLBWI. */
    for (unsigned int i = 0; i < 16; i++) {
        cp0_write(C0_ENTRYHI, 0x00a00000 + i * 0x1000);
        cp0_write(C0_ENTRYLO, 0x00007600);
        emit(OP_TLBWR);
        emit(OP_TLBP);
        cp0_read(C0_INDEX, 0x100 + 4 * i);
        cp0_read(1, 0x180 + 4 * i);
    }
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x00400040);
    g_assert_cmphex(rd(qts, 0x44), ==, 0x00002600);
    g_assert_cmphex(rd(qts, 0x48), ==, 0x00003f00);
    g_assert_cmphex(rd(qts, 0x4c), ==, 5 << 8);
    g_assert_cmphex(rd(qts, 0x50), ==, 0x80000000);
    g_assert_cmphex(rd(qts, 0x54), ==, 9 << 8);
    for (unsigned int i = 0; i < 16; i++) {
        g_assert_cmpuint(rd(qts, 0x100 + 4 * i) >> 8, >=, 8);
        g_assert_cmpuint(rd(qts, 0x100 + 4 * i) >> 8, <=, 63);
        g_assert_cmpuint(rd(qts, 0x180 + 4 * i) & 0xff, ==, 0);
        g_assert_cmpuint(rd(qts, 0x180 + 4 * i) >> 8, >=, 8);
        g_assert_cmpuint(rd(qts, 0x180 + 4 * i) >> 8, <=, 63);
    }
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

static void test_tlb_refill(void)
{
    QTestState *qts = start();
    uint32_t load_pc;

    cp0_write(C0_CONTEXT, 0x80000000);
    cp0_write(C0_ENTRYHI, 0x00000040);
    emit(mips_lui(T0, 0x40));
    load_pc = here();
    emit(mips_lw(T1, T0, 0)); /* user segment: the refill vector */
    emit(mips_sw(T1, T0, 0x10));
    emit(mips_lui(T0, 0xc000));
    emit(mips_lw(T1, T0, 0x1000)); /* kseg2: the general vector */
    /* The jump target's fetch faults; resume after the jump and its slot. */
    constant(T0, 0x00900000);
    constant(T1, here() + 5 * 4);
    emit(mips_sw(T1, K0, RESUME));
    emit(mips_rtype(T0, 0, 0, 0, 0x08)); /* jr t0 */
    emit(mips_nop());
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 4);
    for (unsigned int n = 0; n < 4; n++) {
        g_assert_cmpuint(CAUSE_CODE(logged(qts, n, L_CAUSE)), ==,
                         n == 1 ? 3 : 2);
    }
    g_assert_cmpuint(logged(qts, 0, L_VECTOR), ==, 1);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, load_pc);
    g_assert_cmphex(logged(qts, 0, L_BADVADDR), ==, 0x00400000);
    g_assert_cmphex(logged(qts, 0, L_CONTEXT), ==, 0x80001000);
    g_assert_cmphex(logged(qts, 0, L_ENTRYHI), ==, 0x00400040);
    g_assert_cmpuint(logged(qts, 1, L_VECTOR), ==, 1);
    g_assert_cmphex(logged(qts, 1, L_BADVADDR), ==, 0x00400010);
    g_assert_cmpuint(logged(qts, 2, L_VECTOR), ==, 2);
    g_assert_cmphex(logged(qts, 2, L_BADVADDR), ==, 0xc0001000);
    g_assert_cmphex(logged(qts, 2, L_CONTEXT), ==, 0x80100004);
    g_assert_cmphex(logged(qts, 2, L_ENTRYHI), ==, 0xc0001040);
    g_assert_cmpuint(logged(qts, 3, L_VECTOR), ==, 1);
    g_assert_cmphex(logged(qts, 3, L_EPC), ==, 0x00900000);
    g_assert_cmphex(logged(qts, 3, L_BADVADDR), ==, 0x00900000);
    qtest_quit(qts);
}

static void test_tlb_mapped(void)
{
    QTestState *qts = start();

    qtest_writel(qts, 0x2008, 0x12345678);
    qtest_writel(qts, 0x3004, 0xaaaa5555);
    qtest_writel(qts, 0x5000, 0x0badcafe);
    tlb_write(5, 0x00400040, 0x00002600);
    tlb_write(9, 0x00500000, 0x00003f00); /* global, uncached */
    tlb_write(8, 0xc0001000, 0x00006700);
    cp0_write(C0_ENTRYHI, 0x00000040);
    constant(T1, 0x600df00d);
    emit(mips_lui(T0, 0x40));
    emit(mips_sw(T1, T0, 0));
    emit(mips_lw(T2, T0, 8));
    emit(mips_sw(T2, K0, 0x40));
    emit(mips_lui(T0, 0x50));
    emit(mips_lw(T2, T0, 4));
    emit(mips_sw(T2, K0, 0x44));
    emit(mips_lui(T0, 0xc000));
    emit(mips_sw(T1, T0, 0x1000));
    /* Another ASID no longer sees the non-global entry, but sees kseg2. */
    cp0_write(C0_ENTRYHI, 0x00000080);
    emit(mips_lui(T0, 0x40));
    emit(mips_lw(T2, T0, 0));
    emit(mips_lui(T0, 0x50));
    emit(mips_lw(T2, T0, 4));
    /* A valid-clear entry matches and traps on the general vector. */
    tlb_write(6, 0x00700080, 0x00004400);
    emit(mips_lui(T0, 0x70));
    emit(mips_lw(T2, T0, 0));
    emit(mips_sw(T2, T0, 0));
    /* A dirty-clear entry reads and traps on a store: TLB modified. */
    tlb_write(7, 0x00800080, 0x00005200);
    emit(mips_lui(T0, 0x80));
    emit(mips_lw(T2, T0, 0));
    emit(mips_sw(T2, K0, 0x48));
    emit(mips_sw(T2, T0, 0));
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, 0x2000), ==, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, 0x6000), ==, 0x600df00d);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x12345678);
    g_assert_cmphex(rd(qts, 0x44), ==, 0xaaaa5555);
    g_assert_cmphex(rd(qts, 0x48), ==, 0x0badcafe);
    g_assert_cmphex(qtest_readl(qts, 0x5000), ==, 0x0badcafe);
    g_assert_cmpuint(rd(qts, COUNT), ==, 4);
    /* ASID mismatch: refill vector. Invalid: general. Dirty: general. */
    g_assert_cmpuint(logged(qts, 0, L_VECTOR), ==, 1);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 2);
    g_assert_cmpuint(logged(qts, 1, L_VECTOR), ==, 2);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 1, L_CAUSE)), ==, 2);
    g_assert_cmpuint(logged(qts, 2, L_VECTOR), ==, 2);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 2, L_CAUSE)), ==, 3);
    g_assert_cmpuint(logged(qts, 3, L_VECTOR), ==, 2);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 3, L_CAUSE)), ==, 1);
    qtest_quit(qts);
}

/* User code from a mapped page, and what user mode may not do. */
static void test_tlb_user(void)
{
    static const uint32_t user[] = {
        /* 0x00: CP0 is unusable */
        0x40086000, 0, 0, 0,
        /* 0x10: a kseg0 load */
        0x3c088000, 0x8d090000, 0, 0,
        /* 0x20: a kseg0 store */
        0x3c088000, 0xad090000, 0, 0,
        /* 0x30: an unmapped user page: refill */
        0x3c080020, 0x8d090000, 0, 0,
        /* 0x40: a mapped read of this page, then syscall */
        0x3c080010, 0x8d090080, 0x0000000c, 0,
        /* 0x50: RFE is a CP0 instruction too */
        0x42000010, 0, 0, 0,
        /* 0x60: a kseg2 load */
        0x3c08c000, 0x8d090000, 0, 0,
        /* 0x70: a kseg1 store */
        0x3c08a000, 0xad090000, 0, 0,
    };
    QTestState *qts = start();
    uint8_t bytes[sizeof(user)];

    for (unsigned int i = 0; i < G_N_ELEMENTS(user); i++) {
        stl_be_p(bytes + i * 4, user[i]);
    }
    qtest_memwrite(qts, 0x3000, bytes, sizeof(bytes));
    qtest_writel(qts, 0x3080, 0xcafef00d);
    tlb_write(3, 0x00100040, 0x00003600);
    cp0_write(C0_ENTRYHI, 0x00000040);
    wr(qts, POP_CLEAR, 0x8);
    /* The syscall group goes last: it leaves the mapped read in t1. */
    for (unsigned int i = 0; i < 8; i++) {
        enter_user(0x00100000 + (i < 4 ? i : i < 7 ? i + 1 : 4) * 0x10,
                   SR_BEV | 0x8);
    }
    emit(mips_sw(T1, K0, 0x40));
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 8);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 11);
    g_assert_cmpuint(CAUSE_CE(logged(qts, 0, L_CAUSE)), ==, 0);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, 0x00100000);
    g_assert_cmphex(logged(qts, 0, L_STATUS), ==, SR_BEV | 0x8);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 1, L_CAUSE)), ==, 4);
    g_assert_cmphex(logged(qts, 1, L_BADVADDR), ==, 0x80000000);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 2, L_CAUSE)), ==, 5);
    g_assert_cmphex(logged(qts, 2, L_BADVADDR), ==, 0x80000000);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 3, L_CAUSE)), ==, 2);
    g_assert_cmpuint(logged(qts, 3, L_VECTOR), ==, 1);
    g_assert_cmphex(logged(qts, 3, L_BADVADDR), ==, 0x00200000);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 4, L_CAUSE)), ==, 11);
    g_assert_cmpuint(CAUSE_CE(logged(qts, 4, L_CAUSE)), ==, 0);
    g_assert_cmphex(logged(qts, 4, L_EPC), ==, 0x00100050);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 5, L_CAUSE)), ==, 4);
    g_assert_cmphex(logged(qts, 5, L_BADVADDR), ==, 0xc0000000);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 6, L_CAUSE)), ==, 5);
    g_assert_cmphex(logged(qts, 6, L_BADVADDR), ==, 0xa0000000);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 7, L_CAUSE)), ==, 8);
    g_assert_cmphex(logged(qts, 7, L_EPC), ==, 0x00100048);
    g_assert_cmphex(rd(qts, 0x40), ==, 0xcafef00d);
    qtest_quit(qts);
}


/* Set Status, then store one word to cache or memory through @addr. */
static void status_set(uint32_t status)
{
    constant(T0, status);
    emit(mips_mtc0(T0, C0_STATUS));
    emit(mips_nop());
}

static void word_store(unsigned int base, uint32_t value, int16_t offset)
{
    constant(T2, value);
    emit(mips_sw(T2, base, offset));
}

/* Cache isolation: results stay in registers, not the cached mailbox. */
static void test_cache_isolation(void)
{
    QTestState *qts = start();

    qtest_writel(qts, 0x2000, 0x55667788);
    qtest_writel(qts, 0x2004, 0x0badf00d);
    constant(T1, 0x80002000);
    status_set(SR_BEV | SR_ISC);
    word_store(T1, 0xa5a55a5a, 0);
    emit(mips_lw(S0, T1, 0));
    emit(mips_mfc0(S1, C0_STATUS));
    /* A word never stored in the cache is a miss, and CM says so. */
    emit(mips_lw(S2, T1, 0x100));
    emit(mips_mfc0(S3, C0_STATUS));
    /* The array wraps at 32 Kbytes: this word shares the first's slot. */
    word_store(T1, 0x11112222, 0x7ffc);
    emit(mips_lui(T3, 0));
    constant(T3, 0x80002000 + 0x8000);
    word_store(T3, 0x33334444, 0);
    emit(mips_lw(S4, T1, 0));
    emit(mips_lw(S5, T1, 0x7ffc));
    /* A partial store leaves the word invalid. */
    emit(mips_itype(0x28, T1, T2, 0)); /* sb t2, 0(t1) */
    emit(mips_lw(T0, T1, 0));
    emit(mips_mfc0(T2, C0_STATUS));
    status_set(SR_BEV);
    emit(mips_sw(S0, K0, 0x40));
    emit(mips_sw(S1, K0, 0x44));
    emit(mips_sw(S2, K0, 0x48));
    emit(mips_sw(S3, K0, 0x4c));
    emit(mips_sw(S4, K0, 0x50));
    emit(mips_sw(S5, K0, 0x54));
    emit(mips_sw(T0, K0, 0x58));
    emit(mips_sw(T2, K0, 0x5c));
    /* Out of isolation, kseg0 is memory again. */
    emit(mips_lw(T0, T1, 0));
    emit(mips_sw(T0, K0, 0x60));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0xa5a55a5a);
    g_assert_cmphex(rd(qts, 0x44) & SR_CM, ==, 0);
    g_assert_cmphex(rd(qts, 0x4c) & SR_CM, ==, SR_CM);
    g_assert_cmphex(rd(qts, 0x50), ==, 0x33334444);
    g_assert_cmphex(rd(qts, 0x54), ==, 0x11112222);
    g_assert_cmphex(rd(qts, 0x5c) & SR_CM, ==, SR_CM);
    g_assert_cmphex(rd(qts, 0x60), ==, 0x55667788);
    g_assert_cmphex(qtest_readl(qts, 0x2000), ==, 0x55667788);
    g_assert_cmphex(qtest_readl(qts, 0x2004), ==, 0x0badf00d);
    g_assert_cmphex(qtest_readl(qts, 0xa000), ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* The manual's sizing idiom (5-4, 5-5), unrolled; probes end in S0..S4. */
static void size_cache(uint32_t status, uint32_t marker)
{
    constant(T1, 0x80000000);
    status_set(status);
    word_store(T1, marker, 0);
    emit(mips_lw(S0, T1, 0));
    emit(mips_mfc0(S5, C0_STATUS));
    for (unsigned int n = 0x1000; n <= 0x10000; n <<= 1) {
        constant(T3, 0x80000000 + n);
        emit(mips_sw(ZERO, T3, 0));
    }
    word_store(T1, marker, 0);
    for (unsigned int i = 0; i < 5; i++) {
        constant(T3, 0x80000000 + (0x1000 << i));
        emit(mips_lw(S0 + i, T3, 0));
    }
}

static void test_cache_sizing(void)
{
    QTestState *qts = start();

    size_cache(SR_BEV | SR_ISC, 0xa5a5a5a5);
    status_set(SR_BEV);
    for (unsigned int i = 0; i < 5; i++) {
        emit(mips_sw(S0 + i, K0, 0x40 + 4 * i));
    }
    emit(mips_sw(S5, K0, 0x54));
    /* The swapped pair is the other array: the same size, its own marker. */
    size_cache(SR_BEV | SR_ISC | SR_SWC, 0x5a5a5a5a);
    status_set(SR_BEV);
    for (unsigned int i = 0; i < 5; i++) {
        emit(mips_sw(S0 + i, K0, 0x60 + 4 * i));
    }
    constant(T1, 0x80000000);
    status_set(SR_BEV | SR_ISC);
    emit(mips_lw(S0, T1, 0));
    status_set(SR_BEV);
    emit(mips_sw(S0, K0, 0x80));
    execute(qts);
    for (unsigned int i = 0; i < 5; i++) {
        g_assert_cmphex(rd(qts, 0x40 + 4 * i), ==, i < 3 ? 0 : 0xa5a5a5a5);
        g_assert_cmphex(rd(qts, 0x60 + 4 * i), ==, i < 3 ? 0 : 0x5a5a5a5a);
    }
    g_assert_cmphex(rd(qts, 0x54) & SR_CM, ==, 0);
    g_assert_cmphex(rd(qts, 0x80), ==, 0xa5a5a5a5);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/*
 * Isolation takes uncached references too (IDT R30xx manual 3-6, 5-3); SwC
 * picks the other array.
 */
static void test_cache_isolates_uncached(void)
{
    QTestState *qts = start();

    constant(T1, 0x80002000);
    constant(T3, 0xa0002000);
    tlb_write(4, 0x00400000, 0x00002600); /* cached page onto 0x2000 */
    tlb_write(5, 0x00500000, 0x00002e00); /* the same, N set: uncached */
    status_set(SR_BEV | SR_ISC);
    word_store(T3, 0x01010101, 0);        /* kseg1: the cache */
    emit(mips_lui(T0, 0x40));
    word_store(T0, 0x02020202, 4);        /* cached mapped page: cache */
    emit(mips_lui(T0, 0x50));
    word_store(T0, 0x03030303, 8);        /* N page: the cache */
    emit(mips_lw(S0, T1, 0));
    emit(mips_lw(S4, T3, 8));
    /* Data cache and instruction cache hold different words. */
    word_store(T1, 0x04040404, 0x40);
    status_set(SR_BEV | SR_ISC | SR_SWC);
    word_store(T1, 0x05050505, 0x40);
    emit(mips_lw(S1, T1, 0x40));
    status_set(SR_BEV | SR_ISC);
    emit(mips_lw(S2, T1, 0x40));
    emit(mips_lw(S3, T1, 4)); /* the mapped store's word, in the cache */
    status_set(SR_BEV);
    emit(mips_sw(S0, K0, 0x40));
    emit(mips_sw(S1, K0, 0x44));
    emit(mips_sw(S2, K0, 0x48));
    emit(mips_sw(S3, K0, 0x4c));
    emit(mips_sw(S4, K0, 0x50));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x01010101);
    g_assert_cmphex(rd(qts, 0x44), ==, 0x05050505);
    g_assert_cmphex(rd(qts, 0x48), ==, 0x04040404);
    g_assert_cmphex(rd(qts, 0x4c), ==, 0x02020202);
    g_assert_cmphex(rd(qts, 0x50), ==, 0x03030303);
    g_assert_cmphex(qtest_readl(qts, 0x2000), ==, 0);
    g_assert_cmphex(qtest_readl(qts, 0x2004), ==, 0);
    g_assert_cmphex(qtest_readl(qts, 0x2008), ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* kseg0 is cached memory and kseg1 the same memory uncached. */
#define CACHED(pa)      (0x80000000u | (pa))
#define UNCACHED(pa)    (KSEG1 | (pa))

static void sb_store(unsigned int base, uint8_t value, int16_t offset)
{
    emit(mips_addiu(T2, ZERO, value));
    emit(mips_itype(0x28, base, T2, offset)); /* sb t2, offset(base) */
}

/* An isolated store through a page above 3 Gbytes cannot be hit by RAM. */
static void test_cache_high_tag(void)
{
    QTestState *qts = start();

    qtest_writel(qts, 0x3040, 0x0e0e0e0e);
    tlb_write(4, 0x00400000, 0x00003600 | 0xc0000000u);
    emit(mips_lui(T1, 0x40));
    constant(T3, CACHED(0x3040));
    constant(T2, 0x0badf00d);
    status_set(SR_BEV | SR_ISC);
    emit(mips_sw(T2, T1, 0x40));
    status_set(SR_BEV);
    /* A byte store does not hit that line either, and the load misses. */
    emit(mips_itype(0x28, T3, T2, 0)); /* sb t2, 0(t3) */
    emit(mips_lw(S0, T3, 0));
    emit(mips_sw(S0, K0, 0x40));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x0d0e0e0e);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/*
 * The PROM's diagnostic: a cached load sees a cached store that an uncached
 * one went around, until an isolated store retags.
 */
static void test_cache_stale_line(void)
{
    QTestState *qts = start();

    constant(T1, CACHED(0x3000));
    constant(T3, UNCACHED(0x3000));
    constant(S3, 0x9f003000);
    emit(mips_addiu(T2, ZERO, -1));
    emit(mips_sw(T2, T1, 0));
    emit(mips_lw(S0, T3, 0));
    emit(mips_sw(ZERO, T3, 0));
    emit(mips_lw(S1, T1, 0));
    emit(mips_lw(S2, T3, 0));
    constant(S5, 0x0badf00d);
    status_set(SR_BEV | SR_ISC);
    emit(mips_sw(S5, S3, 0));
    status_set(SR_BEV);
    emit(mips_lw(S4, T1, 0));
    emit(mips_sw(S0, K0, 0x40));
    emit(mips_sw(S1, K0, 0x44));
    emit(mips_sw(S2, K0, 0x48));
    emit(mips_sw(S4, K0, 0x4c));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0xffffffff);
    g_assert_cmphex(rd(qts, 0x44), ==, 0xffffffff);
    g_assert_cmphex(rd(qts, 0x48), ==, 0);
    g_assert_cmphex(rd(qts, 0x4c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, 0x3000), ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* A miss fills a word, a hit keeps it, and a word store writes through. */
static void test_cache_fill_and_write_through(void)
{
    QTestState *qts = start();

    qtest_writel(qts, 0x3010, 0x11111111);
    qtest_writel(qts, 0x3018, 0x66666666);
    constant(T1, CACHED(0x3010));
    constant(T3, UNCACHED(0x3010));
    emit(mips_lw(S0, T1, 0));
    constant(T2, 0x33333333);
    emit(mips_sw(T2, T3, 0));
    emit(mips_lw(S1, T1, 0));
    emit(mips_lw(S2, T3, 0));
    /* A word store allocates the line: the later uncached store is stale. */
    constant(T2, 0x44444444);
    emit(mips_sw(T2, T1, 4));
    emit(mips_lw(S3, T3, 4));
    constant(T2, 0x55555555);
    emit(mips_sw(T2, T3, 4));
    emit(mips_lw(S4, T1, 4));
    /* A word never filled reads memory. */
    emit(mips_lw(S5, T1, 8));
    constant(T2, 0x77777777);
    emit(mips_sw(T2, T3, 12));
    emit(mips_lw(S6, T1, 12));
    for (unsigned int i = 0; i < 7; i++) {
        emit(mips_sw(S0 + i, K0, 0x40 + 4 * i));
    }
    /* A word store that hits updates the cached word. */
    constant(T2, 0x99999999);
    emit(mips_sw(T2, T1, 8));
    emit(mips_sw(ZERO, T3, 8));
    emit(mips_lw(S0, T1, 8));
    emit(mips_sw(S0, K0, 0x5c));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x11111111);
    g_assert_cmphex(rd(qts, 0x44), ==, 0x11111111);
    g_assert_cmphex(rd(qts, 0x48), ==, 0x33333333);
    g_assert_cmphex(rd(qts, 0x4c), ==, 0x44444444);
    g_assert_cmphex(rd(qts, 0x50), ==, 0x44444444);
    g_assert_cmphex(rd(qts, 0x54), ==, 0x66666666);
    g_assert_cmphex(rd(qts, 0x58), ==, 0x77777777);
    g_assert_cmphex(rd(qts, 0x5c), ==, 0x99999999);
    g_assert_cmphex(qtest_readl(qts, 0x3010), ==, 0x33333333);
    g_assert_cmphex(qtest_readl(qts, 0x3014), ==, 0x55555555);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* A partial-word store updates a cached word and leaves a missing one out. */
static void test_cache_partial_store(void)
{
    QTestState *qts = start();

    qtest_writel(qts, 0x3020, 0xaabbccdd);
    qtest_writel(qts, 0x3024, 0x55667788);
    qtest_writel(qts, 0x3028, 0x01020304);
    qtest_writel(qts, 0x302c, 0xa1b2c3d4);
    qtest_writel(qts, 0x3030, 0x55667788);
    qtest_writel(qts, 0x3034, 0x66778899);
    constant(T1, CACHED(0x3020));
    constant(T3, UNCACHED(0x3020));
    /* A miss: memory takes the byte, and the cache takes nothing. */
    sb_store(T1, 0x11, 0);
    emit(mips_lw(S0, T3, 0));
    constant(T2, 0x01020304);
    emit(mips_sw(T2, T3, 0));
    emit(mips_lw(S1, T1, 0));
    /* A hit: the cached word merges the byte and memory takes it too. */
    emit(mips_lw(S2, T1, 4));
    sb_store(T1, 0x99, 4);
    emit(mips_lw(S3, T3, 4));
    emit(mips_sw(ZERO, T3, 4));
    emit(mips_lw(S4, T1, 4));
    for (unsigned int i = 0; i < 5; i++) {
        emit(mips_sw(S0 + i, K0, 0x40 + 4 * i));
    }
    /* A byte lands in its own lane, a byte load fills the whole word. */
    emit(mips_lw(S0, T1, 8));
    sb_store(T1, 0x99, 10);
    emit(mips_sw(ZERO, T3, 8));
    emit(mips_lw(S1, T1, 8));
    emit(mips_itype(0x24, T1, S2, 10)); /* lbu s2, 10(t1) */
    emit(mips_itype(0x24, T1, S3, 15)); /* lbu s3, 15(t1): a miss */
    /* A halfword and swl on hits merge into their own bytes. */
    emit(mips_lw(S4, T1, 16));
    emit(mips_lw(S5, T1, 20));
    emit(mips_addiu(T2, ZERO, 0x1234));
    emit(mips_itype(0x29, T1, T2, 18)); /* sh t2, 18(t1) */
    constant(T2, 0xaabbccdd);
    emit(mips_itype(0x2a, T1, T2, 21)); /* swl t2, 21(t1) */
    emit(mips_sw(ZERO, T3, 16));
    emit(mips_sw(ZERO, T3, 20));
    emit(mips_lw(S4, T1, 16));
    emit(mips_lw(S5, T1, 20));
    for (unsigned int i = 0; i < 6; i++) {
        emit(mips_sw(S0 + i, K0, 0x60 + 4 * i));
    }
    execute(qts);
    g_assert_cmphex(rd(qts, 0x60), ==, 0x01020304);
    g_assert_cmphex(rd(qts, 0x64), ==, 0x01029904);
    g_assert_cmphex(rd(qts, 0x68), ==, 0x99);
    g_assert_cmphex(rd(qts, 0x6c), ==, 0xd4);
    g_assert_cmphex(rd(qts, 0x70), ==, 0x55661234);
    g_assert_cmphex(rd(qts, 0x74), ==, 0x66aabbcc);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x11bbccdd);
    g_assert_cmphex(rd(qts, 0x44), ==, 0x01020304);
    g_assert_cmphex(rd(qts, 0x48), ==, 0x55667788);
    g_assert_cmphex(rd(qts, 0x4c), ==, 0x99667788);
    g_assert_cmphex(rd(qts, 0x50), ==, 0x99667788);
    g_assert_cmphex(qtest_readl(qts, 0x3024), ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* The cache is direct mapped: a word 32 Kbytes away takes the line. */
static void test_cache_conflict(void)
{
    QTestState *qts = start();

    qtest_writel(qts, 0x3030, 0x0a0a0a0a);
    qtest_writel(qts, 0xb030, 0x0b0b0b0b);
    qtest_writel(qts, 0x3034, 0x0c0c0c0c);
    qtest_writel(qts, 0x3038, 0x0e0e0e0e);
    qtest_writel(qts, 0x803038, 0x0f0f0f0f);
    constant(T1, CACHED(0x3030));
    constant(T3, UNCACHED(0x3030));
    constant(S6, CACHED(0xb030));
    constant(T2, 0x0d0d0d0d);
    emit(mips_lw(S0, T1, 0));
    emit(mips_lw(S1, T1, 4));
    emit(mips_lw(S2, S6, 0));
    emit(mips_sw(T2, T3, 0));
    emit(mips_sw(T2, T3, 4));
    emit(mips_lw(S3, T1, 0));
    emit(mips_lw(S4, T1, 4));
    emit(mips_lw(S5, S6, 0));
    for (unsigned int i = 0; i < 6; i++) {
        emit(mips_sw(S0 + i, K0, 0x40 + 4 * i));
    }
    /* Addresses that differ only in the high tag bits conflict too. */
    constant(S6, CACHED(0x803038));
    emit(mips_lw(S0, T1, 8));
    emit(mips_lw(S1, S6, 0));
    emit(mips_sw(T2, T3, 8));
    emit(mips_lw(S2, T1, 8));
    emit(mips_lw(S3, S6, 0));
    for (unsigned int i = 0; i < 4; i++) {
        emit(mips_sw(S0 + i, K0, 0x60 + 4 * i));
    }
    execute(qts);
    g_assert_cmphex(rd(qts, 0x4c), ==, 0x0d0d0d0d);
    g_assert_cmphex(rd(qts, 0x50), ==, 0x0c0c0c0c);
    g_assert_cmphex(rd(qts, 0x54), ==, 0x0b0b0b0b);
    g_assert_cmphex(rd(qts, 0x68), ==, 0x0d0d0d0d);
    g_assert_cmphex(rd(qts, 0x6c), ==, 0x0f0f0f0f);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* A cached TLB page uses the cache; an N page and kseg1 do not. */
static void test_cache_tlb_pages(void)
{
    QTestState *qts = start();

    tlb_write(4, 0x00400000, 0x00003600); /* cached page onto 0x3000 */
    tlb_write(5, 0x00500000, 0x00003e00); /* the same, N set: uncached */
    emit(mips_lui(T1, 0x40));
    emit(mips_lui(T3, 0x50));
    emit(mips_addiu(T2, ZERO, -1));
    emit(mips_sw(T2, T1, 0x40));
    emit(mips_sw(ZERO, T3, 0x40));
    emit(mips_lw(S0, T1, 0x40));
    emit(mips_lw(S1, T3, 0x40));
    constant(S3, UNCACHED(0x3040));
    emit(mips_lw(S2, S3, 0));
    for (unsigned int i = 0; i < 3; i++) {
        emit(mips_sw(S0 + i, K0, 0x40 + 4 * i));
    }
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0xffffffff);
    g_assert_cmphex(rd(qts, 0x44), ==, 0);
    g_assert_cmphex(rd(qts, 0x48), ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* Fetches have their own TLB, so a page code runs from still isolates data. */
static void test_cache_isolates_code_page(void)
{
    QTestState *qts = start();
    const uint32_t stub[] = {
        mips_sw(T2, T1, 0x800),
        mips_lw(S0, T1, 0x800),
        mips_rtype(S1, 0, 0, 0, 0x08), /* jr s1 */
        mips_nop(),
    };
    uint8_t bytes[sizeof(stub)];

    for (unsigned int i = 0; i < G_N_ELEMENTS(stub); i++) {
        stl_be_p(bytes + i * 4, stub[i]);
    }
    qtest_memwrite(qts, 0x8000, bytes, sizeof(bytes));
    constant(T1, 0x80008000);
    constant(T2, 0xc0debabe);
    status_set(SR_BEV | SR_ISC);
    emit(mips_rtype(T1, 0, S1, 0, 0x09)); /* jalr s1, t1: fetch from kseg0 */
    emit(mips_nop());
    status_set(SR_BEV);
    emit(mips_sw(S0, K0, 0x40));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0xc0debabe);
    g_assert_cmphex(qtest_readl(qts, 0x8800), ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* The monitor's virtual memory reads see memory, not the isolated caches. */
static void test_cache_debug_access(void)
{
    QTestState *qts = start();
    g_autofree char *reply = NULL;

    qtest_writel(qts, 0x2000, 0x55667788);
    constant(T1, 0x80002000);
    status_set(SR_BEV | SR_ISC);
    word_store(T1, 0xa5a55a5a, 0);
    emit_spin();
    run_to_spin(qts); /* the guest idles with IsC still set */
    reply = qtest_hmp(qts, "x /1xw 0xffffffff80002000");
    g_assert_nonnull(strstr(reply, "0x55667788"));
    qtest_quit(qts);
}

/* A store through the cache to a page that code ran from changes the code. */
static void test_cache_store_to_code(void)
{
    QTestState *qts = start();
    uint8_t bytes[12];

    stl_be_p(bytes, mips_addiu(S0, ZERO, 1));
    stl_be_p(bytes + 4, mips_rtype(RA, 0, 0, 0, 0x08)); /* jr ra */
    stl_be_p(bytes + 8, mips_nop());
    qtest_memwrite(qts, 0x6000, bytes, sizeof(bytes));
    emit(mips_rtype(RA, ZERO, S6, 0, 0x21)); /* move s6, ra */
    for (unsigned int i = 0; i < 2; i++) {
        constant(T1, UNCACHED(0x6000));
        emit(mips_rtype(T1, 0, RA, 0, 0x09)); /* jalr t1 */
        emit(mips_nop());
        emit(mips_sw(S0, K0, 0x40 + 4 * i));
        if (!i) {
            constant(T2, mips_addiu(S0, ZERO, 2));
            constant(T3, CACHED(0x6000));
            emit(mips_sw(T2, T3, 0));
        }
    }
    emit(mips_rtype(S6, ZERO, RA, 0, 0x21)); /* move ra, s6 */
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 1);
    g_assert_cmphex(rd(qts, 0x44), ==, 2);
    g_assert_cmphex(qtest_readl(qts, 0x6000), ==, mips_addiu(S0, ZERO, 2));
    qtest_quit(qts);
}

/*
 * The data cache against a model of its rules: random loads and stores, then
 * a probe of every word.
 */
#define RAND_REGIONS    3
#define RAND_WORDS      16
#define RAND_RESULTS    0x10000

static const uint32_t rand_phys[RAND_REGIONS] = { 0x20000, 0x28000, 0x30000 };
static const uint32_t rand_alias[4] = { 0x80000000, KSEG1, 0x00400000,
                                        0x00800000 };

typedef struct {
    uint8_t mem[RAND_REGIONS][RAND_WORDS * 4];
    uint8_t line[RAND_WORDS][4];
    uint32_t tag[RAND_WORDS];
    bool valid[RAND_WORDS];
} CacheModel;

static uint32_t model_load(CacheModel *m, bool cached, unsigned int r,
                           unsigned int off, unsigned int size)
{
    unsigned int w = off / 4;
    uint32_t tag = rand_phys[r] >> 15;
    const uint8_t *src = m->mem[r] + off;

    if (cached) {
        if (!m->valid[w] || m->tag[w] != tag) {
            memcpy(m->line[w], m->mem[r] + w * 4, 4);
            m->valid[w] = true;
            m->tag[w] = tag;
        }
        src = m->line[w] + (off & 3);
    }
    return size == 1 ? ldub_p(src) : size == 2 ? lduw_be_p(src) :
                                                 ldl_be_p(src);
}

static void model_store(CacheModel *m, bool cached, unsigned int r,
                        unsigned int off, unsigned int size, uint32_t val)
{
    unsigned int w = off / 4;
    uint32_t tag = rand_phys[r] >> 15;
    uint8_t bytes[4];

    stl_be_p(bytes, val << (32 - 8 * size));
    memcpy(m->mem[r] + off, bytes, size);
    if (cached && (size == 4 || (m->valid[w] && m->tag[w] == tag))) {
        memcpy(m->line[w] + (off & 3), bytes, size);
        m->valid[w] = true;
        m->tag[w] = tag;
    }
}

/* Emit one reference and apply it to the model; loads return into results. */
static void rand_ref(CacheModel *m, unsigned int *loads, uint32_t *expect,
                     unsigned int kind, unsigned int alias, unsigned int r,
                     unsigned int off, uint32_t val)
{
    static const struct { uint8_t op; uint8_t size; int8_t sign; } k[] = {
        { 0x23, 4, 0 }, { 0x21, 2, 1 }, { 0x25, 2, 0 }, { 0x20, 1, 1 },
        { 0x24, 1, 0 }, { 0x2b, 4, 0 }, { 0x29, 2, 0 }, { 0x28, 1, 0 },
    };
    bool cached = alias == 0 || alias == 2;
    uint32_t va = rand_alias[alias] +
                  (alias < 2 ? rand_phys[r] : r * 0x10000) + off;

    constant(T0, va);
    if (kind < 5) {
        uint32_t v = model_load(m, cached, r, off, k[kind].size);

        if (k[kind].sign) {
            v = k[kind].size == 1 ? (int8_t)v : (int16_t)v;
        }
        emit(mips_itype(k[kind].op, T0, T2, 0));
        emit(mips_sw(T2, S7, 4 * *loads));
        expect[(*loads)++] = v;
    } else {
        constant(T1, val);
        emit(mips_itype(k[kind].op, T0, T1, 0));
        model_store(m, cached, r, off, k[kind].size, val);
    }
}

static void run_random(uint32_t seed)
{
    GRand *rng = g_rand_new_with_seed(seed);
    CacheModel *m = g_new0(CacheModel, 1);
    uint32_t expect[256];
    unsigned int loads = 0;
    QTestState *qts = start();

    for (unsigned int r = 0; r < RAND_REGIONS; r++) {
        for (unsigned int w = 0; w < RAND_WORDS; w++) {
            uint32_t v = 0x01010101 * (r * RAND_WORDS + w + 1);

            stl_be_p(m->mem[r] + w * 4, v);
            qtest_writel(qts, rand_phys[r] + w * 4, v);
        }
        tlb_write(8 + 2 * r, 0x00400000 + r * 0x10000,
                  rand_phys[r] | LO_V | LO_D | LO_G);
        tlb_write(9 + 2 * r, 0x00800000 + r * 0x10000,
                  rand_phys[r] | LO_V | LO_D | LO_G | LO_N);
    }
    constant(S7, UNCACHED(RAND_RESULTS));
    for (unsigned int n = 0; n < 60; n++) {
        unsigned int kind = g_rand_int_range(rng, 0, 8);
        unsigned int size = kind == 0 || kind == 5 ? 4 :
                            kind == 1 || kind == 2 || kind == 6 ? 2 : 1;
        unsigned int off = g_rand_int_range(rng, 0, RAND_WORDS * 4 / size) *
                           size;

        rand_ref(m, &loads, expect, kind, g_rand_int_range(rng, 0, 4),
                 g_rand_int_range(rng, 0, RAND_REGIONS), off,
                 g_rand_int(rng));
    }
    execute(qts);
    /* Probe each word: an uncached store, then what a cached load sees. */
    for (unsigned int r = 0; r < RAND_REGIONS; r++) {
        for (unsigned int w = 0; w < RAND_WORDS; w++) {
            rand_ref(m, &loads, expect, 5, 1, r, w * 4,
                     0xa5000000 + r * 64 + w);
            rand_ref(m, &loads, expect, 0, 0, r, w * 4, 0);
        }
    }
    execute(qts);
    for (unsigned int n = 0; n < loads; n++) {
        g_assert_cmphex(qtest_readl(qts, RAND_RESULTS + 4 * n), ==, expect[n]);
    }
    for (unsigned int r = 0; r < RAND_REGIONS; r++) {
        for (unsigned int w = 0; w < RAND_WORDS; w++) {
            g_assert_cmphex(qtest_readl(qts, rand_phys[r] + w * 4), ==,
                            (uint32_t)ldl_be_p(m->mem[r] + w * 4));
        }
    }
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
    g_free(m);
    g_rand_free(rng);
}

static void test_cache_random(void)
{
    for (uint32_t seed = 1; seed <= 4; seed++) {
        run_random(seed);
    }
}

/*
 * A cached reference to ROM or unassigned space: a store the bus refuses
 * leaves the line alone, one it ignores fills it.
 */
static void test_cache_not_ram(void)
{
    QTestState *qts = start();

    constant(T1, CACHED(0x1fc00040));
    emit(mips_lw(S0, T1, 0));
    constant(T2, 0x12345678);
    emit(mips_sw(T2, T1, 8));
    emit(mips_lw(S1, T1, 8));
    constant(T3, UNCACHED(0x1fc00048));
    emit(mips_lw(S2, T3, 0));
    constant(T1, CACHED(0x0c000000));
    emit(mips_sw(T2, T1, 0));
    emit(mips_lw(S3, T1, 0));
    emit(mips_sw(S0, K0, 0x40));
    emit(mips_sw(S1, K0, 0x44));
    emit(mips_sw(S2, K0, 0x48));
    emit(mips_sw(S3, K0, 0x4c));
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 1);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 7);
    g_assert_cmphex(rd(qts, 0x40), ==, qtest_readl(qts, 0x1fc00040));
    g_assert_cmphex(rd(qts, 0x44), ==, qtest_readl(qts, 0x1fc00048));
    g_assert_cmphex(rd(qts, 0x48), ==, qtest_readl(qts, 0x1fc00048));
    g_assert_cmphex(rd(qts, 0x4c), ==, 0x12345678);
    qtest_quit(qts);
}

/* Isolated cache contents and the TLB survive a migration. */
static void test_migration(void)
{
    g_autofree char *quoted = g_shell_quote(image_path);
    g_autofree char *dir = g_dir_make_tmp("r3000-migrate-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migrate.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start();
    QTestState *to;
    uint8_t nop[4];
    uint32_t spin;

    constant(T1, 0x80002000);
    tlb_write(11, 0x00600040, 0x00004600);
    /* A stale line in the data cache, too. */
    constant(T3, 0x80010040);
    emit(mips_addiu(T2, ZERO, -1));
    emit(mips_sw(T2, T3, 0));
    constant(T3, 0xa0010040);
    emit(mips_sw(ZERO, T3, 0));
    status_set(SR_BEV | SR_ISC);
    word_store(T1, 0xfeedface, 0x20);
    spin = emit_spin();
    /* What the destination runs once the spin is patched out. */
    constant(T1, 0x80002000);
    emit(mips_lw(S0, T1, 0x20));
    emit(mips_mfc0(S1, C0_STATUS));
    status_set(SR_BEV);
    emit(mips_sw(S0, K0, 0x40));
    emit(mips_sw(S1, K0, 0x44));
    constant(T3, 0x80010040);
    emit(mips_lw(S2, T3, 0));
    emit(mips_sw(S2, K0, 0x4c));
    cp0_write(C0_ENTRYHI, 0x00600040);
    emit(OP_TLBP);
    cp0_read(C0_INDEX, 0x48);
    run_to_spin(from);
    to = qtest_initf("-M malta -m 64M -cpu R3000A -bios %s -nic none "
                     "-accel tcg -S -incoming %s", quoted, uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    stl_be_p(nop, mips_nop());
    qtest_memwrite(to, spin & 0x1fffffff, nop, sizeof(nop));
    run_until(to, 4, 0, "R3000 program completion");
    g_assert_cmphex(rd(to, 0x40), ==, 0xfeedface);
    g_assert_cmphex(rd(to, 0x44) & (SR_ISC | SR_CM), ==, SR_ISC);
    g_assert_cmphex(rd(to, 0x48), ==, 11 << 8);
    g_assert_cmphex(rd(to, 0x4c), ==, 0xffffffff);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(socket);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* R3010 words, assembled here: COP1 format, register and function fields. */
enum { FMT_S = 16, FMT_D = 17, FMT_W = 20 };
enum { F_ADD = 0, F_SUB = 1, F_MUL = 2, F_DIV = 3, F_CVT_S = 32, F_CVT_D = 33,
       F_CVT_W = 36, F_C_EQ = 0x32, F_C_LT = 0x3c };

static uint32_t cop1(unsigned fmt, unsigned ft, unsigned fs, unsigned fd,
                     unsigned func)
{
    return 0x44000000u | fmt << 21 | ft << 16 | fs << 11 | fd << 6 | func;
}

static uint32_t c1_move(uint32_t base, unsigned rt, unsigned fs)
{
    return base | rt << 16 | fs << 11;
}

#define MFC1(rt, fs)    c1_move(0x44000000u, rt, fs)
#define CFC1(rt, fs)    c1_move(0x44400000u, rt, fs)
#define MTC1(rt, fs)    c1_move(0x44800000u, rt, fs)
#define CTC1(rt, fs)    c1_move(0x44c00000u, rt, fs)
#define BC1(tf, off)    (0x45000000u | (tf) << 16 | ((off) & 0xffff))
#define LWC1(ft, base, off) (0xc4000000u | (base) << 21 | (ft) << 16 | (off))
#define SWC1(ft, base, off) (0xe4000000u | (base) << 21 | (ft) << 16 | (off))

static void fp_store(unsigned fr, unsigned offset)
{
    emit(SWC1(fr, K0, offset));
}

/* A compare, its delay, and a branch over one ADDIU that adds @bit to s0. */
static void branch_adds(unsigned tf, unsigned reg, unsigned bit)
{
    emit(BC1(tf, 2));
    emit(mips_nop());
    emit(mips_addiu(reg, reg, bit));
}

static void test_fpu(void)
{
    QTestState *qts = start();

    wr(qts, 0x100, 0x3fc00000); /* 1.5 */
    wr(qts, 0x104, 0x40100000); /* 2.25 */
    wr(qts, 0x108, 0x40200000); /* 2.5 */
    wr(qts, 0x10c, 0x40600000); /* 3.5 */
    cp0_write(C0_STATUS, SR_BEV | SR_CU1);
    emit(LWC1(0, K0, 0x100));
    emit(LWC1(2, K0, 0x104));
    emit(cop1(FMT_S, 2, 0, 4, F_ADD));
    fp_store(4, 0x40);
    emit(cop1(FMT_S, 0, 2, 4, F_SUB));
    fp_store(4, 0x44);
    emit(cop1(FMT_S, 2, 0, 4, F_MUL));
    fp_store(4, 0x48);
    emit(cop1(FMT_S, 0, 2, 4, F_DIV));
    fp_store(4, 0x4c);
    /* Doubles live in even registers, built from the singles. */
    emit(cop1(FMT_S, 0, 0, 12, F_CVT_D));
    emit(cop1(FMT_S, 0, 2, 14, F_CVT_D));
    emit(cop1(FMT_D, 14, 12, 16, F_ADD));
    emit(cop1(FMT_D, 14, 12, 18, F_MUL));
    emit(cop1(FMT_D, 12, 14, 20, F_DIV));
    emit(cop1(FMT_D, 0, 16, 22, F_CVT_S));
    fp_store(22, 0x50);
    emit(cop1(FMT_D, 0, 18, 22, F_CVT_S));
    fp_store(22, 0x54);
    emit(cop1(FMT_D, 0, 20, 22, F_CVT_S));
    fp_store(22, 0x58);
    /* Integer to single and double. */
    emit(mips_addiu(T0, ZERO, 7));
    emit(MTC1(T0, 24));
    emit(cop1(FMT_W, 0, 24, 26, F_CVT_S));
    fp_store(26, 0x5c);
    emit(cop1(FMT_W, 0, 24, 28, F_CVT_D));
    emit(cop1(FMT_D, 0, 28, 30, F_CVT_S));
    fp_store(30, 0x60);
    /* The odd register is its own single, apart from the even one. */
    constant(T0, 0x12345678);
    emit(MTC1(T0, 1));
    constant(T1, 0x9abcdef0);
    emit(MTC1(T1, 0));
    emit(MFC1(S0, 1));
    emit(MFC1(S1, 0));
    emit(mips_sw(S0, K0, 0x64));
    emit(mips_sw(S1, K0, 0x68));
    /* cvt.w.s takes the rounding mode from FCSR: 2.5 and 3.5 in each. */
    emit(LWC1(8, K0, 0x108));
    emit(LWC1(10, K0, 0x10c));
    for (unsigned int rm = 0; rm < 4; rm++) {
        emit(mips_addiu(T0, ZERO, rm));
        emit(CTC1(T0, 31));
        emit(cop1(FMT_S, 0, 8, 6, F_CVT_W));
        emit(MFC1(T0, 6));
        emit(mips_sw(T0, K0, 0x70 + 8 * rm));
        emit(cop1(FMT_S, 0, 10, 6, F_CVT_W));
        emit(MFC1(T0, 6));
        emit(mips_sw(T0, K0, 0x74 + 8 * rm));
    }
    emit(CTC1(ZERO, 31));
    /* Conditions go to bit 23 alone; the branches fall through or take. */
    emit(cop1(FMT_S, 2, 0, 0, F_C_LT)); /* 1.5 < 2.25 */
    emit(mips_nop());
    emit(CFC1(S2, 31));
    emit(BC1(0, 2));
    emit(mips_nop());
    emit(mips_addiu(S0, ZERO, 1));
    emit(cop1(FMT_S, 0, 2, 0, F_C_LT)); /* 2.25 < 1.5: false */
    emit(mips_nop());
    emit(BC1(1, 2));
    emit(mips_nop());
    emit(mips_addiu(S0, S0, 2));
    emit(cop1(FMT_D, 12, 12, 0, F_C_EQ));
    emit(mips_nop());
    emit(BC1(0, 2));
    emit(mips_nop());
    emit(mips_addiu(S0, S0, 4));
    emit(mips_sw(S0, K0, 0x94));
    emit(mips_sw(S2, K0, 0x98));
    emit(mips_addiu(S1, ZERO, 0));
    emit(cop1(FMT_S, 2, 0, 0, F_C_LT)); /* true */
    emit(mips_nop());
    branch_adds(1, S1, 1);
    emit(cop1(FMT_S, 0, 2, 0, F_C_LT)); /* false */
    emit(mips_nop());
    branch_adds(0, S1, 2);
    emit(cop1(FMT_D, 14, 12, 0, F_C_EQ)); /* 1.5 == 2.25: false */
    emit(mips_nop());
    branch_adds(0, S1, 4);
    emit(mips_sw(S1, K0, 0x9c));
    /* FCSR keeps C, the cause, enable, flag and rounding fields only. */
    constant(T0, 0xffffffff);
    emit(CTC1(T0, 31));
    emit(CFC1(T1, 31));
    emit(CTC1(ZERO, 31));
    emit(mips_sw(T1, K0, 0xa0));
    emit(CFC1(T1, 0));
    emit(mips_sw(T1, K0, 0xa4));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x40700000); /* 3.75 */
    g_assert_cmphex(rd(qts, 0x44), ==, 0x3f400000); /* 0.75 */
    g_assert_cmphex(rd(qts, 0x48), ==, 0x40580000); /* 3.375 */
    g_assert_cmphex(rd(qts, 0x4c), ==, 0x3fc00000); /* 1.5 */
    g_assert_cmphex(rd(qts, 0x50), ==, 0x40700000);
    g_assert_cmphex(rd(qts, 0x54), ==, 0x40580000);
    g_assert_cmphex(rd(qts, 0x58), ==, 0x3fc00000);
    g_assert_cmphex(rd(qts, 0x5c), ==, 0x40e00000); /* 7.0 */
    g_assert_cmphex(rd(qts, 0x60), ==, 0x40e00000);
    g_assert_cmphex(rd(qts, 0x64), ==, 0x12345678);
    g_assert_cmphex(rd(qts, 0x68), ==, 0x9abcdef0);
    /* Nearest-even, toward zero, toward +inf, toward -inf. */
    g_assert_cmpuint(rd(qts, 0x70), ==, 2);
    g_assert_cmpuint(rd(qts, 0x74), ==, 4);
    g_assert_cmpuint(rd(qts, 0x78), ==, 2);
    g_assert_cmpuint(rd(qts, 0x7c), ==, 3);
    g_assert_cmpuint(rd(qts, 0x80), ==, 3);
    g_assert_cmpuint(rd(qts, 0x84), ==, 4);
    g_assert_cmpuint(rd(qts, 0x88), ==, 2);
    g_assert_cmpuint(rd(qts, 0x8c), ==, 3);
    g_assert_cmpuint(rd(qts, 0x94), ==, 7);
    g_assert_cmphex(rd(qts, 0x98), ==, 0x00800000);
    g_assert_cmpuint(rd(qts, 0x9c), ==, 0);
    g_assert_cmphex(rd(qts, 0xa0), ==, 0x0083ffff);
    g_assert_cmphex(rd(qts, 0xa4), ==, 0x00000340);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

/* All sixteen c.cond.s conditions on ordered operands: the manual's table. */
static void test_fpu_conditions(void)
{
    static const uint32_t pairs[3][2] = {
        { 0x3fc00000, 0x40100000 }, { 0x40100000, 0x40100000 },
        { 0x40100000, 0x3fc00000 },
    };
    /* Less, equal and greater; unordered never arises with these. */
    static const uint8_t expect[3][8] = {
        { 0, 0, 0, 0, 1, 1, 1, 1 }, { 0, 0, 1, 1, 0, 0, 1, 1 },
        { 0, 0, 0, 0, 0, 0, 0, 0 },
    };
    QTestState *qts = start();

    cp0_write(C0_STATUS, SR_BEV | SR_CU1);
    for (unsigned int p = 0; p < 3; p++) {
        wr(qts, 0x100, pairs[p][0]);
        wr(qts, 0x104, pairs[p][1]);
        emit(LWC1(0, K0, 0x100));
        emit(LWC1(2, K0, 0x104));
        for (unsigned int k = 0; k < 16; k++) {
            emit(cop1(FMT_S, 2, 0, 0, 0x30 + k));
            emit(mips_nop());
            emit(CFC1(T0, 31));
            emit(mips_sw(T0, K0, 0x200 + 0x40 * p + 4 * k));
        }
        execute(qts);
    }
    for (unsigned int p = 0; p < 3; p++) {
        for (unsigned int k = 0; k < 16; k++) {
            g_assert_cmphex(rd(qts, 0x200 + 0x40 * p + 4 * k), ==,
                            expect[p][k % 8] ? 0x00800000 : 0);
        }
    }
    qtest_quit(qts);
}

/* An enabled exception comes out on hardware interrupt 0, not as a trap. */
static void test_fpu_interrupt(void)
{
    QTestState *qts = start();
    uint32_t after_unmask, resume;

    wr(qts, 0x100, 0x3f800000); /* 1.0 */
    wr(qts, POP_CLEAR, 0x4);    /* return with IEc clear: the line stays up */
    cp0_write(C0_STATUS, SR_BEV | SR_CU1 | SR_IM2);
    emit(LWC1(0, K0, 0x100));
    emit(LWC1(2, K0, 0x104));
    constant(T0, 0x400); /* enable divide by zero */
    emit(CTC1(T0, 31));
    cp0_read(C0_CAUSE, 0x40);
    emit(cop1(FMT_S, 2, 0, 4, F_DIV)); /* 1.0 / 0.0 */
    emit(mips_nop());
    cp0_read(C0_CAUSE, 0x44);
    emit(CFC1(T0, 31));
    emit(mips_sw(T0, K0, 0x48));
    constant(T0, SR_BEV | SR_CU1 | SR_IM2 | SR_IEC);
    emit(mips_mtc0(T0, C0_STATUS));
    after_unmask = here();
    emit(mips_nop());
    emit(mips_nop());
    resume = here();
    emit(CTC1(ZERO, 31));
    cp0_read(C0_CAUSE, 0x4c);
    wr(qts, RESUME, resume);
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40) & 0x400, ==, 0);
    g_assert_cmphex(rd(qts, 0x44) & 0x400, ==, 0x400);
    /* Cause set, enable set, no flag: the result is not committed as a trap. */
    g_assert_cmphex(rd(qts, 0x48), ==, 0x00008400);
    g_assert_cmphex(rd(qts, 0x4c) & 0x400, ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, 1);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 0);
    g_assert_cmphex(logged(qts, 0, L_CAUSE) & 0xff00, ==, 0x400);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, after_unmask);
    qtest_quit(qts);
}

/* CUn clear: CpU with CE=n even in kernel mode (3-5, 3-7); CUn set: RI. */
static void test_coprocessor_numbers(void)
{
    static const struct {
        uint32_t word;
        unsigned int cp;
    } words[] = {
        { LWC1(0, K0, 0x100), 1 }, { SWC1(0, K0, 0x100), 1 },
        { 0x4448f800, 1 }, { 0x44c8f800, 1 }, { 0x44080000, 1 },
        { BC1(1, 1), 1 }, { 0x46000000, 1 },
        { 0x48080000, 2 }, { 0x48480000, 2 }, { 0x49000001, 2 },
        { 0x4a000001, 2 }, { 0xc8000000 | K0 << 21, 2 },
        { 0xe8000000 | K0 << 21, 2 },
        { 0x4c080000, 3 }, { 0x4c480000, 3 }, { 0x4d000001, 3 },
        { 0x4e000001, 3 }, { 0xcc000000 | K0 << 21, 3 },
        { 0xec000000 | K0 << 21, 3 },
    };
    QTestState *qts = start();
    unsigned int n = G_N_ELEMENTS(words);

    cp0_write(C0_STATUS, SR_BEV);
    for (unsigned int i = 0; i < n; i++) {
        emit(words[i].word);
        emit(mips_nop());
    }
    /* The same words with every coprocessor enabled. */
    cp0_write(C0_STATUS, SR_BEV | 0xf0000000);
    for (unsigned int i = 7; i < n; i++) {
        emit(words[i].word);
        emit(mips_nop());
    }
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, n + n - 7);
    for (unsigned int i = 0; i < n; i++) {
        g_assert_cmpuint(CAUSE_CODE(logged(qts, i, L_CAUSE)), ==, 11);
        g_assert_cmpuint(CAUSE_CE(logged(qts, i, L_CAUSE)), ==, words[i].cp);
    }
    for (unsigned int i = 7; i < n; i++) {
        g_assert_cmpuint(CAUSE_CODE(logged(qts, n + i - 7, L_CAUSE)), ==, 10);
    }
    qtest_quit(qts);
}

/* MIPS II and later words that the R3000 must take as reserved. */
static const uint32_t reserved[] = {
    0xc3480000, /* ll */
    0xe3480000, /* sc */
    0x50000000, /* beql */
    0x54000000, /* bnel */
    0x58000000, /* blezl */
    0x5c000000, /* bgtzl */
    0x04020000, /* bltzl */
    0x00000034, /* teq */
    0x00000030, /* tge */
    0x00000036, /* tne */
    0x040c0000, /* teqi */
    0x040e0000, /* tnei */
    0x0000000f, /* sync */
    0x0108400a, /* movz t0, t0, t0 */
    0x0108400b, /* movn t0, t0, t0 */
    0x70084002, /* mul t0, zero, t0 (special2) */
    0x70000020, /* clz */
    0x7c000000, /* ext (special3) */
    0x0000002d, /* daddu */
    0x00084078, /* dsll t0, t0, 1 */
    0x0108001c, /* dmult t0, t0 */
    0x40284000, /* dmfc0 t0, status */
    0x6b480000, /* ldl */
    0xdf480000, /* ld */
    0xff480000, /* sd */
    0xd3480000, /* lld */
    0x9f480000, /* lwu */
    0xbf400000, /* cache */
    0x42000018, /* eret */
    0x42000020, /* wait */
    0x42000003, /* tlbinv */
    0x4200001f, /* deret */
    0xd7400000, /* ldc1 */
    0xf7400000, /* sdc1 */
    0x46000104, /* sqrt.s */
    0x46200104, /* sqrt.d */
    0x4600010c, /* round.w.s */
    0x4600010d, /* trunc.w.s */
    0x4620010d, /* trunc.w.d */
    0x4600010e, /* ceil.w.s */
    0x4600010f, /* floor.w.s */
    0x46000125, /* cvt.l.s */
    0x46000115, /* recip.s */
    0x46080112, /* movz.s */
    0x46000132, /* c.eq.s with condition code 1 */
    0x46240880, /* add.d f2, f1, f4: an odd double register */
    0x45020001, /* bc1fl */
    0x45030001, /* bc1tl */
    0x45050001, /* bc1t with condition code 1 */
    0x44600000, /* mfhc1 */
};

static void test_reserved(void)
{
    QTestState *qts = start();
    uint32_t pc[G_N_ELEMENTS(reserved)];
    unsigned int first = 0, missing = 0;

    cp0_write(C0_STATUS, SR_BEV | SR_CU1);
    for (unsigned int i = 0; i < G_N_ELEMENTS(reserved); i++) {
        pc[i] = here();
        emit(reserved[i]);
        emit(mips_nop()); /* a branch-likely that does not trap skips this */
        if (i % 20 == 19 || i == G_N_ELEMENTS(reserved) - 1) {
            execute(qts);
            /* Every word must have logged a reserved-instruction entry. */
            for (unsigned int n = first; n <= i; n++) {
                bool found = false;

                for (unsigned int e = first; e < rd(qts, COUNT); e++) {
                    found |= logged(qts, e, L_EPC) == pc[n] &&
                             CAUSE_CODE(logged(qts, e, L_CAUSE)) == 10;
                }
                if (!found) {
                    g_test_message("word %08x did not trap", reserved[n]);
                    missing++;
                }
            }
            first = i + 1;
        }
    }
    g_assert_cmpuint(missing, ==, 0);
    g_assert_cmpuint(rd(qts, COUNT), ==, G_N_ELEMENTS(reserved));
    qtest_quit(qts);
}

/* BGEZL runs as BGEZ here: the delay slot is never annulled. */
static void test_bgezl(void)
{
    QTestState *qts = start();

    emit(mips_addiu(T0, ZERO, -2));
    emit(mips_itype(1, T0, 3, 2)); /* bgezl t0, +2: not taken */
    emit(mips_itype(0x08, T0, T0, 1)); /* addi t0, t0, 1: delay slot */
    emit(mips_itype(0x08, T0, T0, 1));
    emit(mips_sw(T0, K0, 0x40));
    emit(mips_addiu(T1, ZERO, 5));
    emit(mips_itype(1, T1, 3, 2)); /* bgezl t1, +2: taken */
    emit(mips_itype(0x08, T1, T1, 1)); /* addi t1, t1, 1: delay slot */
    emit(mips_itype(0x08, T1, T1, 100)); /* skipped */
    emit(mips_sw(T1, K0, 0x44));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0);
    g_assert_cmphex(rd(qts, 0x44), ==, 6);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

static void test_mips1_arithmetic(void)
{
    QTestState *qts = start();

    constant(T0, 0x01234567);
    emit(mips_sw(T0, K0, 0x50));
    constant(T0, 0x89abcdef);
    emit(mips_sw(T0, K0, 0x54));
    emit(mips_itype(0x22, K0, T2, 0x51)); /* lwl t2, 0x51(k0) */
    emit(mips_itype(0x26, K0, T2, 0x54)); /* lwr t2, 0x54(k0) */
    emit(mips_sw(T2, K0, 0x40));
    constant(T0, 0x00010000);
    emit(mips_rtype(T0, T0, 0, 0, 0x19)); /* multu */
    emit(mips_rtype(0, 0, T1, 0, 0x10)); /* mfhi */
    emit(mips_sw(T1, K0, 0x44));
    constant(T0, 7);
    constant(T1, 2);
    emit(mips_rtype(T0, T1, 0, 0, 0x1a)); /* div */
    emit(mips_rtype(0, 0, T2, 0, 0x12)); /* mflo */
    emit(mips_sw(T2, K0, 0x48));
    emit(mips_rtype(0, 0, T2, 0, 0x10)); /* mfhi */
    emit(mips_sw(T2, K0, 0x4c));
    execute(qts);
    g_assert_cmphex(rd(qts, 0x40), ==, 0x23456789);
    g_assert_cmphex(rd(qts, 0x44), ==, 1);
    g_assert_cmphex(rd(qts, 0x48), ==, 3);
    g_assert_cmphex(rd(qts, 0x4c), ==, 1);
    g_assert_cmpuint(rd(qts, COUNT), ==, 0);
    qtest_quit(qts);
}

static void store_words(uint8_t *image, unsigned int offset,
                        const uint32_t *words, unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        stl_be_p(image + offset + i * 4, words[i]);
    }
}

#define J(addr) (0x08000000u | (((addr) >> 2) & 0x03ffffffu))

/* A vector stub names itself and enters the common handler. */
static void vector_stub(uint8_t *image, unsigned int offset, uint32_t id)
{
    const uint32_t code[] = {
        mips_lui(K0, 0xa000), mips_ori(K0, K0, MAILBOX),
        mips_addiu(K1, ZERO, id), mips_sw(K1, K0, VECTOR_ID),
        mips_lui(K1, 0xbfc0), mips_ori(K1, K1, 0x200),
        mips_rtype(K1, 0, 0, 0, 0x08), /* jr k1: a j cannot leave kseg0 */
        mips_nop(),
    };

    store_words(image, offset, code, G_N_ELEMENTS(code));
}

/* BEV clear: vectors in RAM, 0x80000000 for a user refill, else 0x80000080. */
static void test_bev_clear(void)
{
    uint8_t ram[0xc0] = { 0 };
    QTestState *qts = start();
    uint32_t syscall_pc;

    vector_stub(ram, 0, 3);
    vector_stub(ram, 0x80, 4);
    qtest_memwrite(qts, 0, ram, sizeof(ram));
    cp0_write(C0_STATUS, 0);
    syscall_pc = here();
    emit(0x0000000c); /* syscall */
    emit(mips_lui(T0, 0x40));
    emit(mips_lw(T1, T0, 0)); /* user-segment refill */
    emit(mips_lui(T0, 0xc000));
    emit(mips_lw(T1, T0, 0x1000)); /* kseg2 refill: the general vector */
    execute(qts);
    g_assert_cmpuint(rd(qts, COUNT), ==, 3);
    g_assert_cmpuint(CAUSE_CODE(logged(qts, 0, L_CAUSE)), ==, 8);
    g_assert_cmphex(logged(qts, 0, L_EPC), ==, syscall_pc);
    g_assert_cmphex(logged(qts, 0, L_STATUS) & SR_BEV, ==, 0);
    g_assert_cmpuint(logged(qts, 0, L_VECTOR), ==, 4);
    g_assert_cmpuint(logged(qts, 1, L_VECTOR), ==, 3);
    g_assert_cmpuint(logged(qts, 2, L_VECTOR), ==, 4);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    uint8_t image[0x2000] = { 0 };
    int fd, result;
    const uint32_t entry[] = {
        mips_lui(K0, 0xa000), mips_ori(K0, K0, MAILBOX),
        mips_mfc0(T0, C0_STATUS), mips_sw(T0, K0, 0x20),
        mips_mfc0(T0, C0_PRID), mips_sw(T0, K0, 0x24),
        mips_mfc0(T0, C0_RANDOM), mips_sw(T0, K0, 0x28),
        mips_lw(T0, K0, 8), mips_nop(), mips_addiu(T0, T0, 1),
        mips_sw(T0, K0, 8),
        /* wait: lw k1, 0(k0); nop; beq k1, zero, wait; nop */
        mips_lw(K1, K0, 0), mips_nop(),
        mips_branch(MIPS_OPC_BEQ, K1, ZERO, -3), mips_nop(),
        mips_sw(ZERO, K0, 0),
        mips_rtype(K1, 0, RA, 0, 0x09), /* jalr k1 */
        mips_nop(),
        mips_addiu(T0, ZERO, 1), mips_sw(T0, K0, 4),
        mips_branch(MIPS_OPC_BEQ, ZERO, ZERO, -10), mips_nop(),
    };
    /* The common handler logs one entry per exception, then resumes. */
    const uint32_t handler[] = {
        mips_lw(AT, K0, COUNT), mips_nop(),
        mips_rtype(0, AT, K1, 5, 0x00), /* sll k1, at, 5 */
        mips_rtype(K1, K0, K1, 0, 0x21), /* addu k1, k1, k0 */
        mips_addiu(AT, AT, 1), mips_sw(AT, K0, COUNT),
        mips_mfc0(AT, C0_CAUSE), mips_sw(AT, K1, LOG_BASE),
        mips_mfc0(AT, C0_EPC), mips_sw(AT, K1, LOG_BASE + 4),
        mips_mfc0(AT, C0_BADVADDR), mips_sw(AT, K1, LOG_BASE + 8),
        mips_mfc0(AT, C0_STATUS), mips_sw(AT, K1, LOG_BASE + 12),
        mips_mfc0(AT, C0_CONTEXT), mips_sw(AT, K1, LOG_BASE + 16),
        mips_mfc0(AT, C0_ENTRYHI), mips_sw(AT, K1, LOG_BASE + 20),
        mips_lw(AT, K0, VECTOR_ID), mips_nop(), mips_sw(AT, K1, LOG_BASE + 24),
        /* A pending software interrupt would be taken again: clear it. */
        mips_mtc0(ZERO, C0_CAUSE),
        /* Clear the bits the test asked to drop from the popped Status. */
        mips_lw(AT, K0, POP_CLEAR), mips_nop(),
        mips_rtype(AT, ZERO, AT, 0, 0x27), /* nor at, at, zero */
        mips_mfc0(K1, C0_STATUS), mips_nop(),
        mips_rtype(K1, AT, K1, 0, 0x24), /* and k1, k1, at */
        mips_mtc0(K1, C0_STATUS), mips_nop(),
        /* Resume at the requested address, else after the faulting word. */
        mips_lw(K1, K0, RESUME), mips_nop(),
        mips_branch(MIPS_OPC_BNE, K1, ZERO, 4), mips_nop(),
        mips_mfc0(K1, C0_EPC), mips_nop(),
        mips_addiu(K1, K1, 4),
        mips_rtype(K1, 0, 0, 0, 0x08), /* jr k1 */
        0x42000010, /* rfe, in the delay slot */
    };

    g_test_init(&argc, &argv, NULL);
    store_words(image, 0x40, entry, G_N_ELEMENTS(entry));
    store_words(image, 0x200, handler, G_N_ELEMENTS(handler));
    /* Malta owns the board-ID word at ROM offset 0x10. */
    stl_be_p(image, J(0xbfc00040));
    vector_stub(image, 0x100, 1);
    vector_stub(image, 0x180, 2);
    fd = g_file_open_tmp("r3000-cpu-code-XXXXXX", &image_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, sizeof(image)), ==, sizeof(image));
    close(fd);
    if (qtest_has_accel("tcg") && qtest_has_cpu_model("R3000A")) {
        qtest_add_func("/r3000/reset", test_reset);
        qtest_add_func("/r3000/random-reset", test_random_reset);
        qtest_add_func("/r3000/status-mask", test_status_mask);
        qtest_add_func("/r3000/cp0-map", test_cp0_map);
        qtest_add_func("/r3000/exception-stack", test_exception_stack);
        qtest_add_func("/r3000/exception-stack-user",
                       test_exception_stack_user);
        qtest_add_func("/r3000/bev-clear", test_bev_clear);
        qtest_add_func("/r3000/delay-slot", test_delay_slot);
        qtest_add_func("/r3000/user-mode", test_user_mode);
        qtest_add_func("/r3000/coprocessor-unusable",
                       test_coprocessor_unusable);
        qtest_add_func("/r3000/address-errors", test_address_errors);
        qtest_add_func("/r3000/coprocessor-numbers",
                       test_coprocessor_numbers);
        qtest_add_func("/r3000/software-interrupt", test_software_interrupt);
        qtest_add_func("/r3000/tlb-entries", test_tlb_entries);
        qtest_add_func("/r3000/tlb-refill", test_tlb_refill);
        qtest_add_func("/r3000/tlb-mapped", test_tlb_mapped);
        qtest_add_func("/r3000/tlb-user", test_tlb_user);
        qtest_add_func("/r3000/cache-isolation", test_cache_isolation);
        qtest_add_func("/r3000/cache-sizing", test_cache_sizing);
        qtest_add_func("/r3000/cache-isolates-uncached",
                       test_cache_isolates_uncached);
        qtest_add_func("/r3000/cache-stale-line", test_cache_stale_line);
        qtest_add_func("/r3000/cache-fill-write-through",
                       test_cache_fill_and_write_through);
        qtest_add_func("/r3000/cache-partial-store", test_cache_partial_store);
        qtest_add_func("/r3000/cache-conflict", test_cache_conflict);
        qtest_add_func("/r3000/cache-tlb-pages", test_cache_tlb_pages);
        qtest_add_func("/r3000/cache-high-tag", test_cache_high_tag);
        qtest_add_func("/r3000/cache-isolates-code-page",
                       test_cache_isolates_code_page);
        qtest_add_func("/r3000/cache-debug-access", test_cache_debug_access);
        qtest_add_func("/r3000/cache-store-to-code", test_cache_store_to_code);
        qtest_add_func("/r3000/cache-random", test_cache_random);
        qtest_add_func("/r3000/cache-not-ram", test_cache_not_ram);
        qtest_add_func("/r3000/migration", test_migration);
        qtest_add_func("/r3000/fpu", test_fpu);
        qtest_add_func("/r3000/fpu-conditions", test_fpu_conditions);
        qtest_add_func("/r3000/fpu-interrupt", test_fpu_interrupt);
        qtest_add_func("/r3000/reserved", test_reserved);
        qtest_add_func("/r3000/bgezl", test_bgezl);
        qtest_add_func("/r3000/mips1-arithmetic", test_mips1_arithmetic);
    }
    result = g_test_run();
    unlink(image_path);
    g_free(image_path);
    return result;
}
