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

/* The first PROM word, j 0xbfc00200, and where the program starts. */
#define RESET_JUMP  0x0bf00080u
#define ENTRY       0x200

/* Register numbers. */
enum { ZERO = 0, T0 = 8, T1 = 9, T2 = 10, T3 = 11, T4 = 12, T5 = 13,
       T8 = 24, T9 = 25 };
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

static uint32_t program[128];
static unsigned int length;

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
    g_autofree char *args = g_strdup_printf("-M indigo-r3000 -bios %s "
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

/* +0x194 counts virtual time, 30030 ps a count, in 24 bits. */
static void test_hpc1_counter(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = NULL;
    g_autofree char *args = NULL;
    QTestState *qts;

    begin();
    prom = write_prom(dir);
    args = g_strdup_printf("-M indigo-r3000 -bios %s", prom);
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
    args = g_strdup_printf("-M indigo-r3000 -bios %s", prom);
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

/* A launch the board cannot take is refused with a reason. */
static void test_refusals(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r3000-XXXXXX", NULL);
    g_autofree char *prom = g_build_filename(dir, "prom.bin", NULL);
    g_autofree char *small = g_build_filename(dir, "small.bin", NULL);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    const char *none[] = {
        qtest_qemu_binary(NULL), "-M", "indigo-r3000", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *wrong[] = {
        qtest_qemu_binary(NULL), "-M", "indigo-r3000", "-bios", small,
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *kernel[] = {
        qtest_qemu_binary(NULL), "-M", "indigo-r3000", "-bios", prom, "-kernel",
        prom, "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    /* 60 MiB needs four banks, and the board has three sockets. */
    const char *memory[] = {
        qtest_qemu_binary(NULL), "-M", "indigo-r3000", "-bios", prom, "-m",
        "60M", "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    g_assert_true(g_file_set_contents(small, (char *)image, PROM_SIZE / 2,
                                      NULL));
    assert_qtest_launch_rejected(none,
                                 "indigo-r3000: no boot PROM: pass -bios");
    assert_qtest_launch_rejected(wrong, "indigo-r3000: the boot PROM must be "
                                 "262144 bytes");
    assert_qtest_launch_rejected(kernel,
                                 "indigo-r3000 does not support -kernel");
    assert_qtest_launch_rejected(memory, "indigo-r3000: memory must be one of "
                                 "4, 8, 12, 16");
    unlink(prom);
    unlink(small);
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
    qtest_add_func("/sgi-indigo-r3000/pic1-interrupt", test_pic1_interrupt);
    qtest_add_func("/sgi-indigo-r3000/hpc1-endian-absent",
                   test_hpc1_endian_absent);
    qtest_add_func("/sgi-indigo-r3000/hpc1-counter", test_hpc1_counter);
    qtest_add_func("/sgi-indigo-r3000/hpc1-counter-reset",
                   test_hpc1_counter_reset);
    qtest_add_func("/sgi-indigo-r3000/ram-sizing", test_ram_sizing);
    qtest_add_func("/sgi-indigo-r3000/refusals", test_refusals);
    return g_test_run();
}
