/* SPDX-License-Identifier: BSD-3-Clause */
/* The R3000 Indigo's memory map, reset fetch and interrupt wiring. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-int2-regs.h"
#include "sgi-launch.h"
#include "sgi-wait.h"
#include "sgi-mips-emit.h"

#define PROM_BASE   UINT64_C(0x1fc00000)
#define PROM_SIZE   262144
#define MIB         UINT64_C(0x100000)
#define HPC1_BASE   UINT64_C(0x1fb80000)
#define INT2_BASE   UINT64_C(0x1fb801c0)
#define CONSOLE_CTRL UINT64_C(0xbfb80d13)
#define CONSOLE_DATA UINT64_C(0xbfb80d17)
#define PIC1_KSEG1  UINT32_C(0xbfa10000)
#define HPC1_KSEG1  UINT32_C(0xbfb80000)
#define HPC1_ENDIAN 0xc0
#define HPC1_COUNTER 0x194
#define PRID_R3000A 0x230
#define PIC1_BASE   UINT64_C(0x1fa00000)
#define PIC1_CPUCTRL_GFX_RESET_N 0x8000
/* The Entry board's two heads and the registers its probe uses. */
#define LG1_HEAD0   UINT64_C(0x1f3f0000)
#define LG1_HEAD1   UINT64_C(0x1f3f8000)
#define LG1_COMMAND 0x00
#define LG1_XSTARTI 0x0c
#define LG1_XSTART  0x14
#define LG1_XENDF   0x18
#define LG1_XENDI   0x84
#define LG1_GO      0x800
#define LG1_PROBE   0x033c0000
/* The Express board fills the window; its probe word and two registers. */
#define GR2         UINT64_C(0x1f000000)
#define GR2_NUMGE   0x6a044
#define GR2_PROBE   0x6a07c

/* The first PROM word, j 0xbfc00200, and where the program starts. */
#define RESET_JUMP  0x0bf00080u
#define ENTRY       0x200

/* Register numbers. */
enum { ZERO = 0, T0 = 8, T1 = 9, T2 = 10, T3 = 11, T4 = 12, T5 = 13,
       S0 = 16, T8 = 24, T9 = 25 };
#define C0_STATUS   12
#define C0_CAUSE    13
#define C0_PRID     15

/* Cause bits of INT0 to INT5. */
#define CAUSE_INT0  (1u << 10)
#define CAUSE_INT1  (1u << 11)
#define CAUSE_INT2  (1u << 12)
#define CAUSE_INT3  (1u << 13)
#define CAUSE_INT4  (1u << 14)
#define CAUSE_INT5  (1u << 15)

/* Where the program leaves its results, as offsets from RAM at 0xa0000000. */
#define MARKER      0x10
#define PRID        0x14
#define BOARD_ID    0x18
#define CAUSE_LOOP  0x20
#define CAUSE_BEFORE 0x24
#define CAUSE_AFTER 0x28
#define ENDIAN_WORD 0x2c
#define PROBE_WORD  0x30
#define CAUSE_CLEAR 0x34
#define DABR_BYTE   0x40
#define DABR_WORD   0x44
#define SYSID_WORD  0x48
#define TRAP_WORD   0x4c
#define CAUSE_END   0x50

#define SR_CU1      0x20000000u
#define SR_BEV      0x00400000u
#define FCSR_DIV0_ENABLE 0x400
/* mtc1 rt, fs; ctc1 rt, fcr31; div.s fd, fs, ft. */
#define MTC1(rt, fs)  (0x44800000u | (rt) << 16 | (fs) << 11)
#define CTC1_FCSR(rt) (0x44c00000u | (rt) << 16 | 31 << 11)
#define DIV_S(fd, fs, ft) (0x46000003u | (ft) << 16 | (fs) << 11 | (fd) << 6)

static uint32_t program[1024];
static unsigned int length;
/* The general exception vector at 0xbfc00180, when a test wants to see one. */
static uint32_t trap[8];
static unsigned int trap_length;

static void emit(uint32_t word)
{
    g_assert_cmpuint(length, <, ARRAY_SIZE(program));
    program[length++] = word;
}

static void constant(unsigned int reg, uint32_t value)
{
    emit(mips_lui(reg, value >> 16));
    emit(mips_ori(reg, reg, value & 0xffff));
}

static void sb(unsigned int rt, unsigned int base, uint16_t off)
{
    emit(mips_itype(0x28, base, rt, off));
}

/* Program the bank words and keep the RAM base, kseg1, in t0. */
static void program_banks(uint32_t memcfg0, uint32_t memcfg1)
{
    constant(T8, PIC1_KSEG1);
    constant(T9, memcfg0);
    emit(mips_sw(T9, T8, 0));
    constant(T9, memcfg1);
    emit(mips_sw(T9, T8, 4));
    emit(mips_lui(T0, 0xa000));
}

static void spin(void)
{
    emit(0x1000ffff);   /* b . */
    emit(mips_nop());
}

/* A word stored to RAM says the program got that far. */
static void done(void)
{
    constant(T1, 0x600df00d);
    emit(mips_sw(T1, T0, MARKER));
    spin();
}

static void begin(void)
{
    length = 0;
    trap_length = 0;
}

/* Any exception stores a word to RAM and stops. */
static void trap_on_exception(void)
{
    trap[trap_length++] = mips_lui(T0, 0xa000);
    trap[trap_length++] = mips_lui(T1, 0x0bad);
    trap[trap_length++] = mips_sw(T1, T0, TRAP_WORD);
    trap[trap_length++] = 0x1000ffff;       /* b . */
    trap[trap_length++] = mips_nop();
}

static char *write_prom(const char *dir)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(dir, "prom.bin", NULL);

    stl_be_p(image, RESET_JUMP);
    stl_be_p(image + 4, mips_nop());
    for (unsigned int i = 0; i < length; i++) {
        stl_be_p(image + ENTRY + 4 * i, program[i]);
    }
    for (unsigned int i = 0; i < trap_length; i++) {
        stl_be_p(image + 0x180 + 4 * i, trap[i]);
    }
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

static void poll_word(QTestState *qts, uint64_t addr, uint32_t want)
{
    int64_t deadline = g_get_monotonic_time() + SGI_WAIT_S * G_TIME_SPAN_SECOND;

    while (qtest_readl(qts, addr) != want &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, addr), ==, want);
}

/* The Cause the program last stored, once it holds @bits. */
static void poll_cause(QTestState *qts, uint32_t bits)
{
    int64_t deadline = g_get_monotonic_time() + SGI_WAIT_S * G_TIME_SPAN_SECOND;

    while ((qtest_readl(qts, CAUSE_LOOP) & bits) != bits &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, CAUSE_LOOP) & bits, ==, bits);
}

static QTestState *run(const char *prom, const char *extra, int *sock)
{
    g_autofree char *args = g_strdup_printf("-M indigo -cpu R3000A -bios %s "
                                            "-accel tcg %s", prom, extra);

    return sock ? qtest_init_with_serial(args, sock) : qtest_init(args);
}

/* The reset fetch jumps to 0xbfc00200, which uses RAM and the console. */
static void test_reset_fetch(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    uint8_t byte = 0;
    QTestState *qts;
    int sock;

    begin();
    /* One 32 MiB bank at physical zero (size code 7), the others absent. */
    program_banks(0x0700003f, 0x003f003f);
    emit(mips_mfc0(T2, C0_PRID));
    emit(mips_sw(T2, T0, PRID));
    constant(T3, 0xbfbd0000);
    emit(mips_lw(T3, T3, 0));
    emit(mips_nop());
    emit(mips_sw(T3, T0, BOARD_ID));
    /* Open the console channel as the PROM does, then send a byte. */
    constant(T4, CONSOLE_CTRL);
    emit(mips_addiu(T5, ZERO, 3));
    sb(T5, T4, 0);
    emit(mips_addiu(T5, ZERO, 0xc1));
    sb(T5, T4, 0);
    emit(mips_addiu(T5, ZERO, 5));
    sb(T5, T4, 0);
    emit(mips_addiu(T5, ZERO, 0x68));
    sb(T5, T4, 0);
    emit(mips_addiu(T5, ZERO, 'Z'));
    sb(T5, T4, 4);
    done();
    prom = write_prom(dir);

    qts = run(prom, "", &sock);
    g_assert_cmphex(qtest_readl(qts, PROM_BASE), ==, RESET_JUMP);
    poll_word(qts, MARKER, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, PRID), ==, PRID_R3000A);
    /* Bit 15 marks an Indigo; the revision is not inverted. */
    g_assert_cmphex(qtest_readl(qts, BOARD_ID), ==, 0x8000);
    /* RAM is there from zero, and not again at the R4000 board's 128 MiB. */
    g_assert_cmphex(qtest_readl(qts, 0x08000000 + MARKER), ==, 0);
    g_assert_cmphex(qtest_readl(qts, 0x1fa10000), ==, 0x0700003f);
    g_assert_cmpint(read(sock, &byte, 1), ==, 1);
    g_assert_cmphex(byte, ==, 'Z');
    close(sock);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* The program stores Cause over and over; a test moves a line and watches. */
static char *cause_loop_prom(const char *dir)
{
    uint32_t top;

    begin();
    program_banks(0x0700003f, 0x003f003f);
    top = length;
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_LOOP));
    emit(mips_branch(MIPS_OPC_BEQ, ZERO, ZERO, top - (length + 1)));
    emit(mips_nop());
    return write_prom(dir);
}

/* A local source raises INT2's output, and the output reaches INT1 or INT2. */
static void test_int2_local_lines(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = cause_loop_prom(dir);
    QTestState *qts = run(prom, "", NULL);

    poll_cause(qts, 0);
    g_assert_cmphex(qtest_readl(qts, CAUSE_LOOP) & 0xfc00, ==, 0);
    /* Local 0 bit 0 and local 1 bit 0, each unmasked then asserted. */
    qtest_writeb(qts, INT2_BASE + 0x07, 0x01);
    qtest_writeb(qts, INT2_BASE + 0x0f, 0x01);
    qtest_set_irq_in(qts, "/machine/int2", NULL, 0, 1);
    poll_cause(qts, CAUSE_INT1);
    g_assert_cmphex(qtest_readl(qts, CAUSE_LOOP) & 0xfc00, ==, CAUSE_INT1);
    qtest_set_irq_in(qts, "/machine/int2", NULL, 8, 1);
    poll_cause(qts, CAUSE_INT1 | CAUSE_INT2);
    g_assert_cmphex(qtest_readl(qts, CAUSE_LOOP) & 0xfc00, ==,
                    CAUSE_INT1 | CAUSE_INT2);
    qtest_set_irq_in(qts, "/machine/int2", NULL, 0, 0);
    qtest_set_irq_in(qts, "/machine/int2", NULL, 8, 0);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/*
 * A counted loop takes the R3000A's two cycles a pass, not the host's. With
 * @page_end its branch ends a page, so the delay slot has its own block.
 */
static void timed_loop(bool page_end)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;
    uint32_t left;
    unsigned int top;

    begin();
    program_banks(0x0700003f, 0x003f003f);
    constant(T8, HPC1_KSEG1);
    while (page_end && ENTRY + 4 * (length + 13) < 0xffc) {
        emit(mips_nop());
    }
    emit(mips_addiu(S0, ZERO, 1));          /* time it twice, keep the second */
    top = length;
    /* Time outside the loop is not time in its next run. */
    constant(T4, 100000);
    emit(mips_nop());
    emit(mips_branch(MIPS_OPC_BNE, T4, ZERO, -2));
    emit(mips_addiu(T4, T4, -1));
    emit(mips_addiu(T5, ZERO, 512));
    emit(mips_addiu(T1, ZERO, 0xb4));
    sb(T1, T8, 0x1ff);                      /* counter 2, mode 2 */
    emit(mips_addiu(T1, ZERO, 10000 & 0xff));
    sb(T1, T8, 0x1fb);
    emit(mips_addiu(T1, ZERO, 10000 >> 8));
    sb(T1, T8, 0x1fb);
    g_assert_true(!page_end || ENTRY + 4 * length == 0xffc);
    emit(mips_itype(0x07, T5, 0, 0xffff));  /* bgtz t5, . */
    emit(mips_addiu(T5, T5, -1));
    emit(mips_addiu(T1, ZERO, 0x80));
    sb(T1, T8, 0x1ff);                      /* latch counter 2 */
    emit(mips_itype(0x24, T8, T2, 0x1fb));  /* lbu */
    emit(mips_itype(0x24, T8, T3, 0x1fb));
    emit(mips_branch(MIPS_OPC_BNE, S0, ZERO, top - (length + 1)));
    emit(mips_addiu(S0, S0, -1));
    emit(mips_sw(T2, T0, 0x60));
    emit(mips_sw(T3, T0, 0x64));
    done();
    prom = write_prom(dir);
    qts = run(prom, "", NULL);
    poll_word(qts, MARKER, 0x600df00d);
    left = qtest_readl(qts, 0x60) | qtest_readl(qts, 0x64) << 8;
    /* 512 passes of 60 ns at 33 MHz. */
    g_assert_cmpuint(10000 - left, >=, 30);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static void test_timed_loop(void)
{
    timed_loop(false);
}

static void test_timed_loop_page_end(void)
{
    /* A host stall can hide a run that is too short, so take five. */
    for (int i = 0; i < 5; i++) {
        timed_loop(true);
    }
}

/* Counters 0 and 1 of the 8254 are INT3 and INT4. */
static void test_int2_counter_lines(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = cause_loop_prom(dir);
    QTestState *qts = run(prom, "", NULL);
    const uint64_t control = INT2_BASE + INT2_TIMER_CONTROL_OFFSET;

    /* Counter 2 divides the 1 MHz clock; counters 0 and 1 count its edges. */
    qtest_writeb(qts, control, 0xb4);
    qtest_writeb(qts, INT2_BASE + INT2_TIMER2_OFFSET, 10);
    qtest_writeb(qts, INT2_BASE + INT2_TIMER2_OFFSET, 0);
    qtest_writeb(qts, control, 0x34);
    qtest_writeb(qts, INT2_BASE + INT2_TIMER0_OFFSET, 2);
    qtest_writeb(qts, INT2_BASE + INT2_TIMER0_OFFSET, 0);
    poll_cause(qts, CAUSE_INT3);
    g_assert_cmphex(qtest_readl(qts, CAUSE_LOOP) & CAUSE_INT4, ==, 0);
    qtest_writeb(qts, control, 0x74);
    qtest_writeb(qts, INT2_BASE + INT2_TIMER1_OFFSET, 2);
    qtest_writeb(qts, INT2_BASE + INT2_TIMER1_OFFSET, 0);
    poll_cause(qts, CAUSE_INT3 | CAUSE_INT4);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* An absent GIO address raises INT5; a write to parity_clear drops it. */
static void test_pic1_interrupt(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;

    begin();
    program_banks(0x0700003f, 0x003f003f);
    emit(mips_sw(ZERO, T8, 0x210));         /* parity_clear */
    constant(T4, 0xbf400000);               /* the first option slot */
    emit(mips_lw(T2, T4, 0));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_BEFORE));
    emit(mips_sw(ZERO, T8, 0x210));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_AFTER));
    done();
    prom = write_prom(dir);

    qts = run(prom, "", NULL);
    poll_word(qts, MARKER, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, CAUSE_BEFORE) & 0xfc00, ==, CAUSE_INT5);
    g_assert_cmphex(qtest_readl(qts, CAUSE_AFTER) & 0xfc00, ==, 0);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* A store to the absent endian register, +0xc3, raises INT5. */
static void test_hpc1_endian_absent(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;

    begin();
    program_banks(0x0700003f, 0x003f003f);
    constant(T4, HPC1_KSEG1);
    emit(mips_sw(ZERO, T8, 0x210));         /* parity_clear */
    emit(mips_addiu(T5, ZERO, 0x1e));
    sb(T5, T4, HPC1_ENDIAN + 3);
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_BEFORE));
    emit(mips_sw(ZERO, T8, 0x210));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_AFTER));
    emit(mips_lw(T2, T4, HPC1_ENDIAN));
    emit(mips_nop());
    emit(mips_sw(T2, T0, ENDIAN_WORD));
    done();
    prom = write_prom(dir);

    qts = run(prom, "", NULL);
    poll_word(qts, MARKER, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, CAUSE_BEFORE) & 0xfc00, ==, CAUSE_INT5);
    g_assert_cmphex(qtest_readl(qts, CAUSE_AFTER) & 0xfc00, ==, 0);
    g_assert_cmphex(qtest_readl(qts, ENDIAN_WORD), ==, 0);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

#define PIC1_CPUCTRL_KSEG1 0xbfa00000u
#define PIC1_DABR_KSEG1    0xbfaa0000u
#define PIC1_SYSID_OFFSET  8
#define PIC1_SYSID_REV     (7u << 6)

/* The orders in which the stock PROMs first touch the PIC1. */
enum { PATH_DABR_PROBE, PATH_PARITY_FIRST, PATH_CPUCTRL_FIRST };

/* The stock PROMs' first PIC1 accesses: what they need, not a reset value. */
static void run_prom_path(unsigned int path)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;

    begin();
    trap_on_exception();
    constant(T8, PIC1_DABR_KSEG1);
    constant(T9, PIC1_CPUCTRL_KSEG1);
    constant(T3, PIC1_CPUCTRL_KSEG1 + 0x10000);
    emit(mips_nop());
    switch (path) {
    case PATH_DABR_PROBE:
        /* Rev C 4.0.1: 0xbfc00214 to 0xbfc00264. */
        emit(mips_addiu(T1, ZERO, 0xf));
        emit(mips_sw(T1, T8, 0));
        emit(mips_itype(0x24, T8, S0, 0));          /* lbu */
        emit(mips_lw(T4, T8, 0));
        emit(mips_sw(ZERO, T3, 0x210));             /* parity_clear */
        emit(mips_lw(T2, T9, 0));                   /* cpuctrl, discarded */
        emit(mips_nop());
        emit(mips_addiu(T1, ZERO, 0x0c00));
        emit(mips_sw(T1, T9, 0));
        emit(mips_lw(T2, T9, 0));
        emit(mips_lw(T2, T9, 0));
        emit(mips_sw(ZERO, T3, 0x210));
        break;
    case PATH_PARITY_FIRST:
        /* 070-8086-002: parity_clear, a flush load, the 0xc00 store. */
        emit(mips_sw(ZERO, T3, 0x210));
        emit(mips_lw(T2, T9, 0));
        emit(mips_nop());
        emit(mips_addiu(T1, ZERO, 0x0c00));
        emit(mips_sw(T1, T9, 0));
        emit(mips_lw(T2, T9, 0));
        /* Its first dabr access is a store of a descriptor address. */
        constant(T1, 0x1000);
        emit(mips_sw(T1, T8, 0));
        emit(mips_lw(T4, T8, 0));
        emit(mips_addiu(S0, ZERO, 0));
        break;
    case PATH_CPUCTRL_FIRST:
        /* The path that follows a non-zero dabr byte: cpuctrl load first. */
        emit(mips_lw(T2, T9, 0));
        emit(mips_nop());
        emit(mips_addiu(S0, ZERO, 0));
        break;
    }
    emit(mips_lw(T5, T9, PIC1_SYSID_OFFSET));
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_lui(T0, 0xa000));
    emit(mips_sw(S0, T0, DABR_BYTE));
    emit(mips_sw(T4, T0, DABR_WORD));
    emit(mips_sw(T5, T0, SYSID_WORD));
    emit(mips_sw(T2, T0, CAUSE_END));
    done();
    prom = write_prom(dir);

    qts = run(prom, "", NULL);
    /* An exception stops the program before it leaves its marker. */
    for (int i = 0; i < 20000 && !qtest_readl(qts, MARKER) &&
                    !qtest_readl(qts, TRAP_WORD); i++) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, TRAP_WORD), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MARKER), ==, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, CAUSE_END) & CAUSE_INT5, ==, 0);
    g_assert_cmphex(qtest_readl(qts, SYSID_WORD) & PIC1_SYSID_REV, !=, 0);
    if (path == PATH_DABR_PROBE) {
        g_assert_cmphex(qtest_readl(qts, DABR_BYTE), ==, 0);
        g_assert_cmphex(qtest_readl(qts, DABR_WORD), ==, 0xf);
    } else if (path == PATH_PARITY_FIRST) {
        g_assert_cmphex(qtest_readl(qts, DABR_WORD), ==, 0x1000);
    }
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static void test_prom_path_dabr_probe(void)
{
    run_prom_path(PATH_DABR_PROBE);
}

static void test_prom_path_parity_first(void)
{
    run_prom_path(PATH_PARITY_FIRST);
}

static void test_prom_path_cpuctrl_first(void)
{
    run_prom_path(PATH_CPUCTRL_FIRST);
}

/* FPINT reaches INT0 (Cause bit 10) only; clearing FCSR's enable drops it. */
static void test_fpu_interrupt(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;

    begin();
    program_banks(0x0700003f, 0x003f003f);
    constant(T2, SR_CU1 | SR_BEV);
    emit(mips_mtc0(T2, C0_STATUS));
    constant(T1, 0x3f800000);               /* 1.0 over 0.0 */
    emit(MTC1(T1, 0));
    emit(MTC1(ZERO, 2));
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_BEFORE));
    constant(T2, FCSR_DIV0_ENABLE);
    emit(CTC1_FCSR(T2));
    emit(DIV_S(4, 0, 2));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_AFTER));
    emit(CTC1_FCSR(ZERO));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_CLEAR));
    done();
    prom = write_prom(dir);

    qts = run(prom, "", NULL);
    poll_word(qts, MARKER, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, CAUSE_BEFORE) & 0xfc00, ==, 0);
    g_assert_cmphex(qtest_readl(qts, CAUSE_AFTER) & 0xfc00, ==, CAUSE_INT0);
    g_assert_cmphex(qtest_readl(qts, CAUSE_CLEAR) & 0xfc00, ==, 0);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* +0x194 counts virtual time, 30030 ps a count, in 24 bits. */
static void test_hpc1_counter(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    g_autofree char *args = NULL;
    QTestState *qts;

    begin();
    prom = write_prom(dir);
    args = g_strdup_printf("-M indigo -cpu R3000A -bios %s", prom);
    qts = qtest_init(args);

    g_assert_cmphex(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), ==, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), ==, 33300);
    g_assert_cmpuint(qtest_readb(qts, HPC1_BASE + HPC1_COUNTER + 3), ==,
                     33300 & 0xff);
    /* 600 ms is past the 24-bit wrap at about 503.8 ms. */
    qtest_clock_step(qts, 600000000);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), ==,
                     (601000000ULL * 1000 / 30030) & 0xffffff);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* The counter is derived from the clock, so a reset does not restart it. */
static void test_hpc1_counter_reset(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    g_autofree char *args = NULL;
    QTestState *qts;

    begin();
    prom = write_prom(dir);
    args = g_strdup_printf("-M indigo -cpu R3000A -bios %s", prom);
    qts = qtest_init(args);

    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), ==, 33300);
    qtest_system_reset(qts);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), >=, 33300);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), >=, 66600);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static QTestState *start_idle(const char *extra, char **dir)
{
    g_autofree char *prom = NULL;

    *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    begin();
    prom = write_prom(*dir);
    return qtest_initf("-M indigo -cpu R3000A -bios %s %s", prom, extra);
}

static void stop_idle(QTestState *qts, char *dir)
{
    g_autofree char *prom = g_build_filename(dir, "prom.bin", NULL);

    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
    g_free(dir);
}

/* The PROM's probe: XSTARTI, a no-op command, its GO alias, then XSTART. */
static uint32_t lg1_probe(QTestState *qts, uint64_t head)
{
    qtest_writel(qts, head + LG1_XSTARTI, 0x12345678);
    qtest_writel(qts, head + LG1_COMMAND, 0);
    qtest_readl(qts, head + LG1_COMMAND + LG1_GO);
    return qtest_readl(qts, head + LG1_XSTART);
}

/* An Entry board answers at its head, and a head with none stays empty. */
static void test_lg1_heads(void)
{
    char *dir;
    QTestState *qts = start_idle("-device sgi-lg1", &dir);

    g_assert_cmphex(lg1_probe(qts, LG1_HEAD0), ==, LG1_PROBE);
    g_assert_cmphex(lg1_probe(qts, LG1_HEAD1), ==, 0);
    stop_idle(qts, dir);

    qts = start_idle("-device sgi-lg1,slot=head-1,product=entry", &dir);
    g_assert_cmphex(lg1_probe(qts, LG1_HEAD0), ==, 0);
    g_assert_cmphex(lg1_probe(qts, LG1_HEAD1), ==, LG1_PROBE);
    stop_idle(qts, dir);

    qts = start_idle("-device sgi-lg1 -device sgi-lg1", &dir);
    g_assert_cmphex(lg1_probe(qts, LG1_HEAD0), ==, LG1_PROBE);
    g_assert_cmphex(lg1_probe(qts, LG1_HEAD1), ==, LG1_PROBE);
    stop_idle(qts, dir);
}

/* An empty head leaves INT5 clear; an option slot's access raises it. */
static void test_gfx_window_silent(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;

    begin();
    program_banks(0x0700003f, 0x003f003f);
    /* The PROM's probe of the first head, which holds a board. */
    constant(T4, 0xbf3f0000);
    constant(T5, 0x12345678);
    emit(mips_sw(T5, T4, LG1_XSTARTI));
    emit(mips_sw(ZERO, T4, 0));
    emit(mips_lw(T2, T4, LG1_GO));
    emit(mips_lw(T2, T4, LG1_XSTART));
    emit(mips_nop());
    emit(mips_sw(T2, T0, PROBE_WORD));
    /* The empty second head and the further slots; no clear follows. */
    emit(mips_sw(ZERO, T8, 0x210));         /* parity_clear */
    constant(T4, 0xbf3f8000);
    emit(mips_sw(T5, T4, LG1_XSTARTI));
    emit(mips_lw(T2, T4, LG1_XSTART));
    constant(T4, 0xbf3e0000);
    emit(mips_lw(T2, T4, 0));
    constant(T4, 0xbf3e8000);
    emit(mips_lw(T2, T4, 0));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_BEFORE));
    /* The first option slot raises INT5. */
    constant(T4, 0xbf400000);
    emit(mips_lw(T2, T4, 0));
    emit(mips_nop());
    emit(mips_mfc0(T2, C0_CAUSE));
    emit(mips_nop());
    emit(mips_sw(T2, T0, CAUSE_AFTER));
    done();
    prom = write_prom(dir);

    qts = run(prom, "-device sgi-lg1", NULL);
    poll_word(qts, MARKER, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, PROBE_WORD), ==, LG1_PROBE);
    g_assert_cmphex(qtest_readl(qts, CAUSE_BEFORE) & 0xfc00, ==, 0);
    g_assert_cmphex(qtest_readl(qts, CAUSE_AFTER) & 0xfc00, ==, CAUSE_INT5);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* PIC1's graphics reset, cpuctrl bit 15 clear, reaches the board. */
static void test_lg1_graphics_reset(void)
{
    char *dir;
    QTestState *qts = start_idle("-device sgi-lg1", &dir);

    qtest_writel(qts, PIC1_BASE, PIC1_CPUCTRL_GFX_RESET_N);
    qtest_writel(qts, LG1_HEAD0 + LG1_XENDI, 0xf234);
    g_assert_cmphex(qtest_readl(qts, LG1_HEAD0 + LG1_XENDF), ==, 0x234 << 11);
    qtest_writel(qts, PIC1_BASE, 0);
    g_assert_cmphex(qtest_readl(qts, LG1_HEAD0 + LG1_XENDF), ==, 0);
    stop_idle(qts, dir);
}

/* The counter's GIO clock is 33.3 MHz with one Entry board, 25 MHz with two. */
static void test_hpc1_counter_boards(void)
{
    char *dir;
    QTestState *qts = start_idle("-device sgi-lg1", &dir);

    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), ==, 33300);
    stop_idle(qts, dir);

    qts = start_idle("-device sgi-lg1 -device sgi-lg1", &dir);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, HPC1_BASE + HPC1_COUNTER), ==, 25000);
    stop_idle(qts, dir);
}

/* The catalogue's two heads place an Entry board. */
static void test_lg1_refusals(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    const char *head2[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", NULL,
        "-device", "sgi-lg1,slot=head-2", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *twice[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", NULL,
        "-device", "sgi-lg1,slot=head-1", "-device", "sgi-lg1,slot=head-1",
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *third[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", NULL,
        "-device", "sgi-lg1", "-device", "sgi-lg1", "-device", "sgi-lg1",
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    begin();
    prom = write_prom(dir);
    head2[6] = twice[6] = third[6] = prom;
    assert_qtest_launch_rejected(head2, "has no graphics slot head-2");
    assert_qtest_launch_rejected(twice, "already holds");
    assert_qtest_launch_rejected(third, "takes at most 2 Entry boards");
    unlink(prom);
    rmdir(dir);
}

/* Each Express product answers the probe at the window's base. */
static void test_gr2_probe(void)
{
    static const char *const products[] = { "xs24", "xz", "elan", "xs" };

    for (int i = 0; i < ARRAY_SIZE(products); i++) {
        g_autofree char *dev = g_strdup_printf(
            "-device sgi-gr2,slot=head-0,product=%s", products[i]);
        char *dir;
        QTestState *qts = start_idle(dev, &dir);

        g_assert_cmphex(qtest_readl(qts, GR2 + GR2_PROBE), ==, 0xdeadbeef);
        /* It owns the Entry heads' addresses, which no longer probe. */
        g_assert_cmphex(lg1_probe(qts, LG1_HEAD0), ==, 0);
        stop_idle(qts, dir);
    }
    /* No board: the probe word reads zero, as the PROM expects. */
    {
        char *dir;
        QTestState *qts = start_idle("", &dir);

        g_assert_cmphex(qtest_readl(qts, GR2 + GR2_PROBE), ==, 0);
        stop_idle(qts, dir);
    }
}

/* PIC1's graphics reset, cpuctrl bit 15 clear, reaches the Express board. */
static void test_gr2_graphics_reset(void)
{
    char *dir;
    QTestState *qts = start_idle("-device sgi-gr2", &dir);

    qtest_writel(qts, PIC1_BASE, PIC1_CPUCTRL_GFX_RESET_N);
    qtest_writel(qts, GR2 + GR2_NUMGE, 2);
    g_assert_cmpuint(qtest_readl(qts, GR2 + GR2_NUMGE), ==, 2);
    qtest_writel(qts, PIC1_BASE, 0);
    g_assert_cmpuint(qtest_readl(qts, GR2 + GR2_NUMGE), ==, 0);
    stop_idle(qts, dir);
}

/* Refused: head-1, an unknown product, and a window an Entry board holds. */
static void test_gr2_refusals(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    const char *head1[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", NULL,
        "-device", "sgi-gr2,slot=head-1", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *product[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", NULL,
        "-device", "sgi-gr2,product=other", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *entry_before[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", NULL,
        "-device", "sgi-lg1,slot=head-1", "-device", "sgi-gr2", "-display",
        "none", "-S", "-qmp", "stdio", NULL,
    };

    begin();
    prom = write_prom(dir);
    head1[6] = product[6] = entry_before[6] = prom;
    assert_qtest_launch_rejected(head1, "takes sgi-lg1, not sgi-gr2");
    assert_qtest_launch_rejected(product,
                                 "does not offer sgi-gr2 product=other");
    assert_qtest_launch_rejected(entry_before, "fills the graphics window");
    unlink(prom);
    rmdir(dir);
}

/* The PROM's bank placement leaves 48 MiB as 32 MiB then 16 MiB. */
static void test_ram_sizing(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;

    begin();
    program_banks(0x07000308, 0x003f003f);
    constant(T1, 0xa2fffffc);               /* the last word of the 48 MiB */
    constant(T2, 0x4848c0de);
    emit(mips_sw(T2, T1, 0));
    done();
    prom = write_prom(dir);

    qts = run(prom, "-m 48M", NULL);
    poll_word(qts, MARKER, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, 0x02fffffc), ==, 0x4848c0de);
    g_assert_cmphex(qtest_readl(qts, 0x1fa10000), ==, 0x07000308);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* The serial EEPROM through the HPC1's auxiliary byte, pin by pin. */
#define AUX_BYTE    (HPC1_BASE + 0x1bf)
#define AUX_CS      0x02
#define AUX_SK      0x04
#define AUX_DI      0x08
#define AUX_DO      0x10
#define EEPROM_READ 0xc000

static void ee_pins(QTestState *qts, unsigned value)
{
    qtest_writeb(qts, AUX_BYTE, value);
}

static uint16_t ee_read(QTestState *qts, unsigned word)
{
    uint16_t value = 0;

    ee_pins(qts, 0);
    ee_pins(qts, AUX_CS);
    ee_pins(qts, AUX_CS | AUX_SK);
    /* The start bit, two opcode bits and the 8-bit address, MSB first. */
    for (int i = 15; i >= 5; i--) {
        unsigned di = ((EEPROM_READ | word << 5) >> i & 1) ? AUX_DI : 0;

        ee_pins(qts, AUX_CS | AUX_SK | di);
        ee_pins(qts, AUX_CS | di);
        ee_pins(qts, AUX_CS | AUX_SK | di);
    }
    for (int i = 0; i < 16; i++) {
        ee_pins(qts, AUX_CS);
        ee_pins(qts, AUX_CS | AUX_SK);
        value = value << 1 | !!(qtest_readb(qts, AUX_BYTE) & AUX_DO);
    }
    ee_pins(qts, 0);
    return value;
}

/* The six bytes at EEPROM byte @offset. */
static void ee_bytes(QTestState *qts, unsigned offset, uint8_t out[6])
{
    for (unsigned i = 0; i < 3; i++) {
        uint16_t word = ee_read(qts, offset / 2 + i);

        out[2 * i] = word >> 8;
        out[2 * i + 1] = word;
    }
}

/* The address is at EEPROM bytes 122 to 127, not the R4000 board's 250. */
static void test_eaddr_seeded(void)
{
    static const uint8_t ones[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    static const uint8_t given[6] = { 0x08, 0x00, 0x69, 0x12, 0x34, 0x56 };
    uint8_t bytes[6];
    QTestState *qts;
    char *dir;

    qts = start_idle("-machine mac=08:00:69:12:34:56", &dir);
    ee_bytes(qts, 122, bytes);
    g_assert_cmpmem(bytes, 6, given, 6);
    ee_bytes(qts, 250, bytes);
    g_assert_cmpmem(bytes, 6, ones, 6);
    stop_idle(qts, dir);

    /* Without mac= the derived default is in the 08:00:69 block. */
    qts = start_idle("", &dir);
    ee_bytes(qts, 122, bytes);
    g_assert_cmphex(bytes[0], ==, 0x08);
    g_assert_cmphex(bytes[1], ==, 0x00);
    g_assert_cmphex(bytes[2], ==, 0x69);
    stop_idle(qts, dir);
}

/* A PROM-written image; its own `eaddr 08:00:69:12:34:56` made byte 49 0xd0. */
static const uint8_t prom_image[128] = {
    0x63, 0x56, 0x31, 0x39, 0x32, 0x2e, 0x30, 0x2e, 0x32, 0x2e, 0x31, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x39, 0x36, 0x30, 0x30, 0x00, 0x31,
    0x32, 0x30, 0x30, 0x00, 0x67, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64,
    0x00, 0xb9, 0x30, 0x00, 0x64, 0x6b, 0x73, 0x63, 0x28, 0x30, 0x2c, 0x31,
    0x2c, 0x38, 0x29, 0x73, 0x61, 0x73, 0x68, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31,
    0x32, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static char *write_store(const char *dir, const uint8_t *image, size_t len)
{
    char *path = g_build_filename(dir, "nvram.bin", NULL);
    g_autofree uint8_t *store = g_malloc0(256);

    memcpy(store, image, len);
    g_assert_true(g_file_set_contents(path, (char *)store, 256, NULL));
    return path;
}

static void read_store(const char *path, uint8_t *out)
{
    g_autofree char *data = NULL;
    gsize len;

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, 256);
    memcpy(out, data, 256);
}

static QTestState *start_store(const char *dir, const char *path,
                               const char *extra)
{
    g_autofree char *prom = NULL;

    begin();
    prom = write_prom(dir);
    return qtest_initf("-M indigo,nvram0=nv -cpu R3000A -bios %s -blockdev "
                       "driver=file,node-name=nv,filename=%s %s", prom, path,
                       extra);
}

/* Seeding keeps a valid image valid, or the PROM resets it. */
static void test_eaddr_store(void)
{
    static const uint8_t given[6] = { 0x08, 0x00, 0x69, 0x12, 0x34, 0x56 };
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *path = write_store(dir, prom_image, sizeof(prom_image));
    uint8_t file[256];
    QTestState *qts;

    qts = start_store(dir, path, "-machine mac=08:00:69:12:34:56");
    qtest_quit(qts);
    read_store(path, file);
    g_assert_cmpmem(file + 122, 6, given, 6);
    g_assert_cmphex(file[1], ==, 0x56);
    g_assert_cmphex(file[49], ==, 0xd0);
    g_assert_cmpmem(file + 2, 47, prom_image + 2, 47);

    /* The next start finds the address held, and the image still valid. */
    qts = start_store(dir, path, "");
    qtest_quit(qts);
    read_store(path, file);
    g_assert_cmpmem(file + 122, 6, given, 6);
    g_assert_cmphex(file[49], ==, 0xd0);
    unlink(path);

    /* A blank store is not made to look valid. */
    g_free(path);
    path = write_store(dir, prom_image, 0);
    qts = start_store(dir, path, "-machine mac=08:00:69:12:34:56");
    qtest_quit(qts);
    read_store(path, file);
    g_assert_cmpmem(file + 122, 6, given, 6);
    g_assert_cmphex(file[1], ==, 0);
    g_assert_cmphex(file[49], ==, 0);
    unlink(path);
    rmdir(dir);
}


/* A launch the board cannot take is refused with a reason. */
static void test_refusals(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = g_build_filename(dir, "prom.bin", NULL);
    g_autofree char *small = g_build_filename(dir, "small.bin", NULL);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    const char *none[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *wrong[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", small,
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *kernel[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", prom, "-kernel",
        prom, "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    /* 60 MiB needs four banks, and the board has three sockets. */
    const char *memory[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-cpu", "R3000A",
        "-bios", prom, "-m",
        "60M", "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    /* topology= must agree with -cpu, and the IP20 board's test device
     * stays off this board outside qtest. */
    const char *cpu_clash[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,topology=indigo-ip12",
        "-bios", prom, "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *topology_clash[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,topology=indigo-ip20",
        "-cpu", "R3000A", "-bios", prom, "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *no_topology[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,topology=indigo-ip99",
        "-cpu", "R3000A", "-bios", prom, "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *mc_test_device[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,topology=indigo-ip12",
        "-cpu", "R3000A", "-bios", prom, "-device", "sgi-mc-gdma-test",
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    g_assert_true(g_file_set_contents(small, (char *)image, PROM_SIZE / 2,
                                      NULL));
    assert_qtest_launch_rejected(cpu_clash,
                                 "indigo: topology=indigo-ip12 takes -cpu "
                                 "R3000A");
    assert_qtest_launch_rejected(topology_clash,
                                 "indigo: topology=indigo-ip20 takes -cpu "
                                 "R4000");
    assert_qtest_launch_rejected(no_topology,
                                 "indigo has no topology 'indigo-ip99': it "
                                 "has indigo-ip20, indigo-ip12");
    assert_launch_rejected(mc_test_device,
                           "indigo: sgi-mc-gdma-test is a qtest device on "
                           "the -cpu R3000A board");
    assert_qtest_launch_rejected(none,
                                 "indigo: no boot PROM: pass -bios");
    assert_qtest_launch_rejected(wrong, "indigo: the boot PROM must be "
                                 "262144 bytes");
    assert_qtest_launch_rejected(kernel,
                                 "indigo does not support -kernel");
    assert_qtest_launch_rejected(memory, "indigo: memory must be one of "
                                 "4, 8, 12, 16");
    unlink(prom);
    unlink(small);
    rmdir(dir);
}

/* topology= names the board the catalogue lists for -cpu R3000A. */
static void test_topology_names_the_board(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    QTestState *qts;
    QDict *rsp;

    begin();
    prom = write_prom(dir);
    qts = qtest_initf("-M indigo,topology=indigo-ip12 -cpu R3000A -bios %s "
                      "-S", prom);
    rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                    "{'path': '/machine', 'property': 'topology'}}");
    g_assert_cmpstr(qdict_get_str(rsp, "return"), ==, "indigo-ip12");
    qobject_unref(rsp);
    g_assert_cmphex(qtest_readl(qts, PROM_BASE), ==, RESET_JUMP);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-indigo-r3000/reset-fetch", test_reset_fetch);
    qtest_add_func("/sgi-indigo-r3000/int2-local-lines",
                   test_int2_local_lines);
    qtest_add_func("/sgi-indigo-r3000/int2-counter-lines",
                   test_int2_counter_lines);
    qtest_add_func("/sgi-indigo-r3000/timed-loop", test_timed_loop);
    qtest_add_func("/sgi-indigo-r3000/timed-loop-page-end",
                   test_timed_loop_page_end);
    qtest_add_func("/sgi-indigo-r3000/pic1-interrupt", test_pic1_interrupt);
    qtest_add_func("/sgi-indigo-r3000/hpc1-endian-absent",
                   test_hpc1_endian_absent);
    qtest_add_func("/sgi-indigo-r3000/prom-path-dabr-probe",
                   test_prom_path_dabr_probe);
    qtest_add_func("/sgi-indigo-r3000/prom-path-parity-first",
                   test_prom_path_parity_first);
    qtest_add_func("/sgi-indigo-r3000/prom-path-cpuctrl-first",
                   test_prom_path_cpuctrl_first);
    qtest_add_func("/sgi-indigo-r3000/fpu-interrupt", test_fpu_interrupt);
    qtest_add_func("/sgi-indigo-r3000/hpc1-counter", test_hpc1_counter);
    qtest_add_func("/sgi-indigo-r3000/hpc1-counter-reset",
                   test_hpc1_counter_reset);
    qtest_add_func("/sgi-indigo-r3000/lg1-heads", test_lg1_heads);
    qtest_add_func("/sgi-indigo-r3000/gfx-window-silent",
                   test_gfx_window_silent);
    qtest_add_func("/sgi-indigo-r3000/lg1-graphics-reset",
                   test_lg1_graphics_reset);
    qtest_add_func("/sgi-indigo-r3000/hpc1-counter-boards",
                   test_hpc1_counter_boards);
    qtest_add_func("/sgi-indigo-r3000/lg1-refusals", test_lg1_refusals);
    qtest_add_func("/sgi-indigo-r3000/gr2-probe", test_gr2_probe);
    qtest_add_func("/sgi-indigo-r3000/gr2-graphics-reset",
                   test_gr2_graphics_reset);
    qtest_add_func("/sgi-indigo-r3000/gr2-refusals", test_gr2_refusals);
    qtest_add_func("/sgi-indigo-r3000/eaddr-seeded", test_eaddr_seeded);
    qtest_add_func("/sgi-indigo-r3000/eaddr-store", test_eaddr_store);
    qtest_add_func("/sgi-indigo-r3000/ram-sizing", test_ram_sizing);
    qtest_add_func("/sgi-indigo-r3000/refusals", test_refusals);
    qtest_add_func("/sgi-indigo-r3000/topology", test_topology_names_the_board);
    return g_test_run();
}
