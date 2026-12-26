/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * 64-bit fixed-point (L format) FPU operations with Status.FR clear on the
 * MIPS III/IV processors: the long sits in an even/odd register pair.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-mips-emit.h"
#include "sgi-wait.h"

#define PROM_SIZE   0x1000
#define CODE_AT     0x400
#define RES_PHYS    0x100000u
#define RES_KSEG1   0xa0100000u
#define EXC_PHYS    (RES_PHYS + 0x800)
#define USER_PHYS   0x200000u
#define DONE        0x600df00du

#define ST_KERNEL   0x20400000u /* CU1, BEV, FR clear */
#define ST_USER     0x20400012u /* the same in user mode, at EXL */
#define ST_UX       0x20u

#define EXC_RI      (10 << 2)
#define EXC_SYS     (8 << 2)
#define EXC_FPE     (15 << 2)
#define FCSR_CAUSE_E 0x20000u

enum { T0 = 8, AT = 1, K0 = 26, K1 = 27, S0 = 16 };
enum { FMT_S = 16, FMT_D = 17, FMT_L = 21 };

typedef struct Code {
    uint32_t w[PROM_SIZE / 4];
    unsigned int n;
} Code;

static void emit(Code *c, uint32_t word)
{
    g_assert_cmpuint(c->n, <, ARRAY_SIZE(c->w));
    c->w[c->n++] = word;
}

static void emit_li(Code *c, int rt, uint32_t value)
{
    emit(c, mips_lui(rt, value >> 16));
    emit(c, mips_ori(rt, rt, value));
}

static void emit_mtc0(Code *c, int reg, uint32_t value)
{
    emit_li(c, T0, value);
    emit(c, mips_mtc0(T0, reg));
    for (int i = 0; i < 4; i++) {
        emit(c, mips_nop());
    }
}

static uint32_t fp_op(int fmt, int fs, int fd, int funct)
{
    return 0x11u << 26 | fmt << 21 | fs << 11 | fd << 6 | funct;
}

static void emit_mtc1(Code *c, int fs, uint32_t value)
{
    emit_li(c, T0, value);
    emit(c, 0x44800000 | T0 << 16 | fs << 11);
}

static void emit_store_fpr(Code *c, int fs, unsigned int slot)
{
    emit(c, 0x44000000 | T0 << 16 | fs << 11); /* mfc1 */
    emit(c, mips_sw(T0, S0, slot * 4));
}

/* f6/f7 hold a marker so that a refused operation is visible. */
static void emit_case(Code *c, uint32_t insn, unsigned int slot)
{
    emit_mtc1(c, 6, 0x11111111);
    emit_mtc1(c, 7, 0x22222222);
    emit(c, insn);
    emit_store_fpr(c, 6, slot);
    emit_store_fpr(c, 7, slot + 1);
}

typedef struct Case {
    const char *name;
    uint8_t fmt, fs, fd, funct;
    uint32_t lo, hi;            /* expected f6, f7 */
    bool refused;
} Case;

/* f0 = -3.5f, f2/f3 = -3.5, f4/f5 = -7 as a long */
static const Case cases[] = {
    { "round.l.s", FMT_S, 0, 6, 8, -4, -1 },
    { "trunc.l.s", FMT_S, 0, 6, 9, -3, -1 },
    { "ceil.l.s",  FMT_S, 0, 6, 10, -3, -1 },
    { "floor.l.s", FMT_S, 0, 6, 11, -4, -1 },
    { "cvt.l.s",   FMT_S, 0, 6, 37, -4, -1 },
    { "round.l.d", FMT_D, 2, 6, 8, -4, -1 },
    { "trunc.l.d", FMT_D, 2, 6, 9, -3, -1 },
    { "ceil.l.d",  FMT_D, 2, 6, 10, -3, -1 },
    { "floor.l.d", FMT_D, 2, 6, 11, -4, -1 },
    { "cvt.l.d",   FMT_D, 2, 6, 37, -4, -1 },
    { "cvt.d.l",   FMT_L, 4, 6, 33, 0x00000000, 0xc01c0000 },
    { "cvt.s.l",   FMT_L, 4, 6, 32, 0xc0e00000, 0x22222222 },
    /* The single result may go to an odd register; a long may not. */
    { "cvt.s.l odd fd", FMT_L, 4, 7, 32, 0x11111111, 0xc0e00000 },
    { "trunc.l.s odd fd", FMT_S, 0, 7, 9, 0x11111111, 0x22222222, true },
    { "trunc.l.d odd fs", FMT_D, 3, 6, 9, 0x11111111, 0x22222222, true },
    { "cvt.d.l odd fs", FMT_L, 5, 6, 33, 0x11111111, 0x22222222, true },
    { "cvt.s.l odd fs", FMT_L, 5, 6, 32, 0x11111111, 0x22222222, true },
};

#define USER_SLOT  (ARRAY_SIZE(cases) * 2)
#define FCSR_SLOT  (USER_SLOT + 2)
#define DONE_SLOT  (FCSR_SLOT + 1)

static void build(Code *c, bool ux)
{
    unsigned int leave;

    emit(c, mips_branch(MIPS_OPC_BEQ, 0, 0, (CODE_AT - 4) / 4));
    emit(c, mips_nop());

    c->n = CODE_AT / 4;
    emit_mtc0(c, 12, ST_KERNEL);
    emit_li(c, S0, RES_KSEG1);
    emit_li(c, K1, RES_KSEG1 + EXC_PHYS - RES_PHYS);
    emit_mtc1(c, 0, 0xc0600000);
    emit_mtc1(c, 2, 0x00000000);
    emit_mtc1(c, 3, 0xc00c0000);
    emit_mtc1(c, 4, 0xfffffff9);
    emit_mtc1(c, 5, 0xffffffff);
    for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
        emit_case(c, fp_op(cases[i].fmt, cases[i].fs, cases[i].fd,
                           cases[i].funct), i * 2);
    }

    /* Map the user page and run one trunc.l.s there. */
    emit_mtc0(c, 0, 0);                                 /* Index */
    emit_mtc0(c, 5, 0);                                 /* PageMask */
    emit_mtc0(c, 10, 0x00400000);                       /* EntryHi */
    emit_mtc0(c, 2, (USER_PHYS >> 6) | 0x1f);           /* EntryLo0 */
    emit_mtc0(c, 3, ((USER_PHYS + 0x1000) >> 6) | 0x1f);
    emit(c, 0x42000002);                                /* tlbwi */
    emit_mtc1(c, 6, 0x11111111);
    emit_mtc1(c, 7, 0x22222222);
    emit_mtc0(c, 14, 0x00400000);                       /* EPC */
    emit_mtc0(c, 12, ST_USER | (ux ? ST_UX : 0));
    emit(c, 0x42000018);                                /* eret */

    /* The user program's syscall comes back here, in kernel mode. */
    leave = c->n;
    emit_store_fpr(c, 6, USER_SLOT);
    emit_store_fpr(c, 7, USER_SLOT + 1);
    emit(c, 0x44400000 | T0 << 16 | 31 << 11);          /* cfc1 FCSR */
    emit(c, mips_sw(T0, S0, FCSR_SLOT * 4));
    emit_li(c, T0, DONE);
    emit(c, mips_sw(T0, S0, DONE_SLOT * 4));
    emit(c, mips_branch(MIPS_OPC_BEQ, 0, 0, -1));
    emit(c, mips_nop());
    g_assert_cmpuint(c->n, <, ARRAY_SIZE(c->w));

    /* General vector: log Cause, then skip, or leave on a syscall. */
    c->n = 0x380 / 4;
    emit(c, mips_mfc0(K0, 13));
    emit(c, mips_sw(K0, K1, 0));
    emit(c, mips_addiu(K1, K1, 4));
    emit(c, mips_andi(K0, K0, 0x7c));
    emit(c, mips_addiu(AT, 0, EXC_SYS));
    emit(c, mips_branch(MIPS_OPC_BEQ, K0, AT, 8));
    emit(c, mips_nop());
    emit(c, mips_mfc0(K0, 14));
    emit(c, mips_addiu(K0, K0, 4));
    emit(c, mips_mtc0(K0, 14));
    emit(c, mips_nop());
    emit(c, mips_nop());
    emit(c, mips_nop());
    emit(c, 0x42000018);
    emit_li(c, K0, 0xbfc00000 + leave * 4);
    emit(c, mips_mtc0(K0, 14));
    emit_li(c, K0, ST_KERNEL | 2);
    emit(c, mips_mtc0(K0, 12));
    emit(c, mips_nop());
    emit(c, mips_nop());
    emit(c, mips_nop());
    emit(c, 0x42000018);
}

static void run(const char *cpu, bool ux)
{
    g_autofree char *path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree Code *c = g_new0(Code, 1);
    uint8_t image[PROM_SIZE];
    uint8_t user[8];
    uint32_t user_cause, sys_cause, lo, hi;
    unsigned int refused = 0;
    bool r10k = g_str_has_prefix(cpu, "R1");
    SgiWait wait;
    QTestState *qts;
    int fd;

    build(c, ux);
    for (unsigned int i = 0; i < ARRAY_SIZE(c->w); i++) {
        stl_be_p(image + i * 4, c->w[i]);
    }
    fd = g_file_open_tmp("sgi-fpu-l-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, sizeof(image)), ==, sizeof(image));
    close(fd);
    quoted = g_shell_quote(path);
    qts = qtest_initf("-M malta -m 64M -cpu %s -bios %s -nic none "
                      "-accel tcg -S", cpu, quoted);

    stl_be_p(user, fp_op(FMT_S, 0, 6, 9));      /* trunc.l.s f6, f0 */
    stl_be_p(user + 4, 0x0000000c);             /* syscall */
    qtest_memwrite(qts, USER_PHYS, user, sizeof(user));
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "L format program");
    while (qtest_readl(qts, RES_PHYS + DONE_SLOT * 4) != DONE) {
        sgi_wait_pause(&wait, 1000);
    }

    for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
        g_test_message("%s %s", cpu, cases[i].name);
        g_assert_cmphex(qtest_readl(qts, RES_PHYS + i * 8), ==, cases[i].lo);
        g_assert_cmphex(qtest_readl(qts, RES_PHYS + i * 8 + 4), ==,
                        cases[i].hi);
        refused += cases[i].refused;
    }
    for (unsigned int i = 0; i < refused; i++) {
        g_assert_cmphex(qtest_readl(qts, EXC_PHYS + i * 4) & 0x7c, ==, EXC_RI);
    }

    user_cause = qtest_readl(qts, EXC_PHYS + refused * 4) & 0x7c;
    lo = qtest_readl(qts, RES_PHYS + USER_SLOT * 4);
    hi = qtest_readl(qts, RES_PHYS + USER_SLOT * 4 + 4);
    if (ux) {
        g_assert_cmphex(user_cause, ==, EXC_SYS);
        g_assert_cmphex(lo, ==, (uint32_t)-3);
        g_assert_cmphex(hi, ==, (uint32_t)-1);
    } else {
        /* Without 64-bit operations the instruction stays refused. */
        sys_cause = qtest_readl(qts, EXC_PHYS + refused * 4 + 4) & 0x7c;
        g_assert_cmphex(sys_cause, ==, EXC_SYS);
        g_assert_cmphex(lo, ==, 0x11111111);
        g_assert_cmphex(hi, ==, 0x22222222);
        if (r10k) {
            g_assert_cmphex(user_cause, ==, EXC_FPE);
            g_assert_cmphex(qtest_readl(qts, RES_PHYS + FCSR_SLOT * 4) &
                            FCSR_CAUSE_E, ==, FCSR_CAUSE_E);
        }
    }
    qtest_quit(qts);
    unlink(path);
}

static void test_cpu(gconstpointer cpu)
{
    run(cpu, true);
    run(cpu, false);
}

int main(int argc, char **argv)
{
    static const char * const cpus[] = {
        "R4000", "R5000,x-r5000-ec=3,x-r5000-ep=5",
        "RM5271,x-r5000-ec=3,x-r5000-ep=5",
        "RM7000A,rm7000a-ep=5,rm7000a-se=0,rm7000a-te=0,rm7000a-si=1",
        "R10000",
        "R12000,r12000-prid=0xe35,r12000-fpu-id=0x900,reset-mode=0x1aa682",
        "R14000", "R16000,reset-mode=0x009bad85",
    };

    g_test_init(&argc, &argv, NULL);
    if (qtest_has_accel("tcg") && qtest_has_machine("malta")) {
        for (unsigned int i = 0; i < ARRAY_SIZE(cpus); i++) {
            g_autofree char *name = g_strdup_printf("fpu-l-format/%.*s",
                (int)strcspn(cpus[i], ","), cpus[i]);

            qtest_add_data_func(name, cpus[i], test_cpu);
        }
    }
    return g_test_run();
}
