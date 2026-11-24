/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo's INT2 and its 8254: registers, lines, timer, migration. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-int2-regs.h"
#include "sgi-migrate.h"

#define INT2        UINT64_C(0x1fb801c0)
#define PROM_SIZE   524288
#define RAM_BASE    UINT64_C(0x08000000)
#define PATH        "/machine/int2"

/* Sysbus interrupts, as the board feeds them to the MC for IP2 to IP5. */
enum { IRQ_LOCAL0, IRQ_LOCAL1, IRQ_TIMER0, IRQ_TIMER1 };
enum { SRC_LOCAL0, SRC_LOCAL1, SRC_VME };

/* Control words: counter, then LSB-then-MSB, mode, binary. */
#define CTRL_C0_M2  0x34
#define CTRL_C1_M2  0x74
#define CTRL_C2_M2  0xb4
#define CTRL_C2_M4  0xb8
#define CTRL_C0_M1  0x32
#define CTRL_C1_M0  0x70
#define CTRL_C2_LATCH 0x80

#define VR_LATCH    INT2_PORT_CONFIG_VR_INTERRUPT_LATCH_INPLACE

#define US          1000
#define MS          (1000 * US)

static char *tmpdir;

static const uint32_t spin_code[] = {
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* The general exception vector: store a marker and spin. */
static const uint32_t vector_code[] = {
    0x3c0ea800,     /* lui   t6, 0xa800 */
    0x3c0fe0e0,     /* lui   t7, 0xe0e0 */
    0x35efe0e0,     /* ori   t7, t7, 0xe0e0 */
    0xadcf0020,     /* sw    t7, 0x20(t6) */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

static char *write_prom(const char *name, const uint32_t *code, size_t words)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(tmpdir, name, NULL);

    for (size_t i = 0; i < words; i++) {
        stl_be_p(image + 4 * i, code[i]);
    }
    for (size_t i = 0; i < ARRAY_SIZE(vector_code); i++) {
        stl_be_p(image + 0x380 + 4 * i, vector_code[i]);
    }
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

/* Under the qtest accelerator the virtual clock moves only when we step it. */
/* Read the SCSI chip's reset interrupt away: this test drives INT2 alone. */
static void scsi_quiet(QTestState *qts)
{
    qtest_writeb(qts, INT2 - 0x1c0 + 0x122, 0x17);
    qtest_readb(qts, INT2 - 0x1c0 + 0x126);
}

static QTestState *start(const char *extra)
{
    g_autofree char *prom = write_prom("spin.bin", spin_code,
                                       ARRAY_SIZE(spin_code));
    QTestState *qts = qtest_initf("-M indigo-r4000 -bios %s %s", prom, extra);

    qtest_irq_intercept_out_named(qts, PATH, "sysbus-irq");
    scsi_quiet(qts);
    return qts;
}

static uint8_t rd(QTestState *qts, unsigned off)
{
    return qtest_readb(qts, INT2 + off);
}

static void wr(QTestState *qts, unsigned off, uint8_t value)
{
    qtest_writeb(qts, INT2 + off, value);
}

static void source(QTestState *qts, int group, int bit, int level)
{
    qtest_set_irq_in(qts, PATH, NULL, group * 8 + bit, level);
}

/* Program a counter: control word, then LSB and MSB of the divisor. */
static void program(QTestState *qts, unsigned counter_offset, uint8_t control,
                    uint16_t divisor)
{
    wr(qts, INT2_TIMER_CONTROL_OFFSET, control);
    wr(qts, counter_offset, divisor & 0xff);
    wr(qts, counter_offset, divisor >> 8);
}

static uint16_t latch_counter2(QTestState *qts)
{
    uint16_t count;

    wr(qts, INT2_TIMER_CONTROL_OFFSET, CTRL_C2_LATCH);
    count = rd(qts, INT2_TIMER2_OFFSET);
    return count | rd(qts, INT2_TIMER2_OFFSET) << 8;
}

static void test_registers(void)
{
    static const uint8_t patterns[] = { 0xaa, 0x55, 0xff, 0x00, 0x5a };
    static const unsigned masks[] = {
        INT2_LOCAL0_MASK_OFFSET, INT2_LOCAL1_MASK_OFFSET,
        INT2_VME0_MASK_OFFSET, INT2_VME1_MASK_OFFSET,
    };
    QTestState *qts = start("");

    for (size_t r = 0; r < ARRAY_SIZE(masks); r++) {
        g_assert_cmphex(rd(qts, masks[r]), ==, 0);
        for (size_t p = 0; p < ARRAY_SIZE(patterns); p++) {
            wr(qts, masks[r], patterns[p]);
            g_assert_cmphex(rd(qts, masks[r]), ==, patterns[p]);
        }
    }
    /* The control port keeps five bits. */
    wr(qts, INT2_PORT_CONFIG_OFFSET, 0xff);
    g_assert_cmphex(rd(qts, INT2_PORT_CONFIG_OFFSET), ==, 0x1f);
    /* Status registers ignore writes and follow their sources. */
    wr(qts, INT2_LOCAL0_STATUS_OFFSET, 0xff);
    wr(qts, INT2_LOCAL1_STATUS_OFFSET, 0xff);
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, INT2_LOCAL1_STATUS_OFFSET), ==, 0);
    /* No VME requester and no retrace in progress. */
    g_assert_cmphex(rd(qts, INT2_VME_STATUS_OFFSET), ==, 0x01);
    source(qts, SRC_VME, 0, 0);
    g_assert_cmphex(rd(qts, INT2_VME_STATUS_OFFSET), ==, 0);

    /* Reset clears the registers; source levels belong to their devices. */
    source(qts, SRC_LOCAL0, 5, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    scsi_quiet(qts);
    g_assert_cmphex(rd(qts, INT2_LOCAL0_MASK_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, INT2_VME1_MASK_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, INT2_PORT_CONFIG_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, INT2_LOCAL0_DUART);
    qtest_quit(qts);
}

static void test_cpu_lines(void)
{
    QTestState *qts = start("");

    /* Status is raw: a source shows through a clear mask, the line waits. */
    source(qts, SRC_LOCAL0, 5, 1);
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, INT2_LOCAL0_DUART);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));
    wr(qts, INT2_LOCAL0_MASK_OFFSET, INT2_LOCAL0_DUART);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL0));
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL1));
    /* The line follows the source down; the mask stays. */
    source(qts, SRC_LOCAL0, 5, 0);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));
    g_assert_cmphex(rd(qts, INT2_LOCAL0_MASK_OFFSET), ==, INT2_LOCAL0_DUART);
    /* A masked source does not raise the line. */
    source(qts, SRC_LOCAL0, 3, 1);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));
    wr(qts, INT2_LOCAL0_MASK_OFFSET, INT2_LOCAL0_DUART | INT2_LOCAL0_ENET);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL0));
    wr(qts, INT2_LOCAL0_MASK_OFFSET, 0);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));

    source(qts, SRC_LOCAL1, 4, 1);
    wr(qts, INT2_LOCAL1_MASK_OFFSET, INT2_LOCAL1_DSP);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL1));
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));
    source(qts, SRC_LOCAL1, 4, 0);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL1));

    /* VME masks gate nothing in the model: bit 7 follows its source. */
    source(qts, SRC_LOCAL0, 7, 1);
    wr(qts, INT2_LOCAL0_MASK_OFFSET, INT2_LOCAL0_VME0);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL0));
    g_assert_cmphex(rd(qts, INT2_VME0_MASK_OFFSET), ==, 0);
    qtest_quit(qts);
}

/* FIFO-full (local 0 bit 0) asserts the line but is not in status. */
static void test_fifo_full_is_not_in_status(void)
{
    QTestState *qts = start("");

    source(qts, SRC_LOCAL0, 0, 1);
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, 0);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));
    wr(qts, INT2_LOCAL0_MASK_OFFSET, INT2_LOCAL0_FIFO);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL0));
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, 0);
    wr(qts, INT2_LOCAL0_MASK_OFFSET, 0);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL0));
    qtest_quit(qts);
}

static void test_retrace_latch(void)
{
    QTestState *qts = start("");

    wr(qts, INT2_LOCAL1_MASK_OFFSET, INT2_LOCAL1_GIO2);
    /* With the control bit low, a retrace edge is not latched. */
    source(qts, SRC_LOCAL1, 7, 1);
    g_assert_cmphex(rd(qts, INT2_LOCAL1_STATUS_OFFSET), ==, 0);
    source(qts, SRC_LOCAL1, 7, 0);

    wr(qts, INT2_PORT_CONFIG_OFFSET, VR_LATCH);
    source(qts, SRC_LOCAL1, 7, 1);
    g_assert_cmphex(rd(qts, INT2_LOCAL1_STATUS_OFFSET), ==, INT2_LOCAL1_GIO2);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL1));
    /* The source dropping does not clear the latch. */
    source(qts, SRC_LOCAL1, 7, 0);
    g_assert_true(qtest_get_irq(qts, IRQ_LOCAL1));
    /* Clear then set the control bit, as the graphics driver does. */
    wr(qts, INT2_PORT_CONFIG_OFFSET, 0);
    g_assert_cmphex(rd(qts, INT2_LOCAL1_STATUS_OFFSET), ==, 0);
    g_assert_false(qtest_get_irq(qts, IRQ_LOCAL1));
    wr(qts, INT2_PORT_CONFIG_OFFSET, VR_LATCH);
    g_assert_cmphex(rd(qts, INT2_LOCAL1_STATUS_OFFSET), ==, 0);
    qtest_quit(qts);
}

/* The kernel's set-up: counter 2 by 200, counter 0 by 50, counter 1 by 25. */
static void test_timer_cascade(void)
{
    QTestState *qts = start("");

    program(qts, INT2_TIMER0_OFFSET, CTRL_C0_M2, 50);
    program(qts, INT2_TIMER1_OFFSET, CTRL_C1_M2, 25);
    program(qts, INT2_TIMER2_OFFSET, CTRL_C2_M2, 200);

    /* Counter 2 divides 1 MHz by 200: 150 left after 50 clocks. */
    qtest_clock_step(qts, 50 * US);
    g_assert_cmphex(latch_counter2(qts), ==, 150);

    /* Counter 1 rises after 26 counter 2 edges, counter 0 after 51. */
    qtest_clock_step(qts, 5200 * US - 50 * US - 1);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER1));
    qtest_clock_step(qts, 1);
    g_assert_true(qtest_get_irq(qts, IRQ_TIMER1));
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER0));
    qtest_clock_step(qts, 10200 * US - 5200 * US - 1);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER0));
    qtest_clock_step(qts, 1);
    g_assert_true(qtest_get_irq(qts, IRQ_TIMER0));

    /* The strobe clears the timer it names; writing zero changes nothing. */
    wr(qts, INT2_TIMER_ACK_OFFSET, 0);
    g_assert_true(qtest_get_irq(qts, IRQ_TIMER0));
    wr(qts, INT2_TIMER_ACK_OFFSET, INT2_ACK_TIMER0);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER0));
    g_assert_true(qtest_get_irq(qts, IRQ_TIMER1));
    wr(qts, INT2_TIMER_ACK_OFFSET, INT2_ACK_TIMER1);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER1));

    /* Counter 0 repeats every 50 counter 2 edges: 100 Hz. */
    qtest_clock_step(qts, 10 * MS - 1);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER0));
    qtest_clock_step(qts, 1);
    g_assert_true(qtest_get_irq(qts, IRQ_TIMER0));
    wr(qts, INT2_TIMER_ACK_OFFSET, INT2_ACK_TIMER0);

    /* Mode 1 holds a counter's output: the kernel's way to stop a clock. */
    wr(qts, INT2_TIMER_CONTROL_OFFSET, CTRL_C0_M1);
    qtest_clock_step(qts, 100 * MS);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER0));
    qtest_quit(qts);
}

static void test_timer_modes(void)
{
    QTestState *qts = start("");

    /* The PROM's delay: counter 2 in mode 4, counted down and read back. */
    program(qts, INT2_TIMER2_OFFSET, CTRL_C2_M4, 10000);
    qtest_clock_step(qts, 5 * MS);
    g_assert_cmphex(latch_counter2(qts), ==, 5000);
    /* It keeps counting past zero. */
    qtest_clock_step(qts, 5 * MS + US);
    g_assert_cmphex(latch_counter2(qts), ==, 0xffff);

    /* Mode 0 on counter 1 fires once, after 3 edges of counter 2 by 10. */
    program(qts, INT2_TIMER1_OFFSET, CTRL_C1_M0, 3);
    program(qts, INT2_TIMER2_OFFSET, CTRL_C2_M2, 10);
    qtest_clock_step(qts, 30 * US - 1);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER1));
    qtest_clock_step(qts, 1);
    g_assert_true(qtest_get_irq(qts, IRQ_TIMER1));
    wr(qts, INT2_TIMER_ACK_OFFSET, INT2_ACK_TIMER1);
    qtest_clock_step(qts, MS);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER1));

    /* Reprogramming counter 2 to mode 1 stops what it clocks. */
    program(qts, INT2_TIMER1_OFFSET, CTRL_C1_M2, 5);
    wr(qts, INT2_TIMER_CONTROL_OFFSET, 0xb2);
    qtest_clock_step(qts, MS);
    g_assert_false(qtest_get_irq(qts, IRQ_TIMER1));
    qtest_quit(qts);
}

static void test_refused_accesses(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "refused.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);
    g_autofree char *text = NULL;
    QTestState *qts = start(extra);
    static const char *want[] = {
        "read at 0x27 refused: Unknown",
        "read at 0x23 refused: WriteOnly",
        "write at 0xb refused: ReadOnly",
        "write at 0x30 refused: OffLane",
        "read at 0x2b refused: Unknown",
        "write at 0x1f refused: ReservedBits",
        "read at 0x33 refused: Timer(Unprogrammed)",
        "write at 0x3f refused: Timer(ReadBack)",
        "write at 0x3f refused: Timer(Bcd)",
    };

    rd(qts, INT2_ERROR_STATUS_OFFSET);
    rd(qts, INT2_TIMER_ACK_OFFSET);
    wr(qts, INT2_LOCAL1_STATUS_OFFSET, 1);
    wr(qts, 0x30, 2);
    rd(qts, 0x2b);
    wr(qts, INT2_PORT_CONFIG_OFFSET, 0xe0);
    rd(qts, INT2_TIMER0_OFFSET);
    wr(qts, INT2_TIMER_CONTROL_OFFSET, 0xc2);
    wr(qts, INT2_TIMER_CONTROL_OFFSET, 0x35);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
        g_assert_nonnull(strstr(text, want[i]));
    }
}

/* The kernel reads local 0 status and writes it back with bit 4 cleared. */
static void test_local0_status_write_back(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "refused.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);
    g_autofree char *text = NULL;
    QTestState *qts = start(extra);

    source(qts, SRC_LOCAL0, 4, 1);
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, INT2_LOCAL0_GDMA);
    wr(qts, INT2_LOCAL0_STATUS_OFFSET,
       rd(qts, INT2_LOCAL0_STATUS_OFFSET) & ~INT2_LOCAL0_GDMA);
    /* The effect is unknown, so the level stays with its source. */
    g_assert_cmphex(rd(qts, INT2_LOCAL0_STATUS_OFFSET), ==, INT2_LOCAL0_GDMA);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "write at 0x3 refused: Unknown"));
    g_assert_null(strstr(text, "ReadOnly"));
}

/* Run @code on the processor; return the marker the guest left in memory. */
static uint32_t run_guest(const uint32_t *code, size_t words)
{
    g_autofree char *prom = write_prom("guest.bin", code, words);
    QTestState *qts = qtest_initf("-M indigo-r4000 -bios %s -accel tcg", prom);
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    uint32_t marker = 0;

    while (g_get_monotonic_time() < deadline) {
        if (qtest_readl(qts, RAM_BASE) == 0x600df00d) {
            marker = 0x600df00d;
            break;
        }
        if (qtest_readl(qts, RAM_BASE + 0x20) == 0xe0e0e0e0) {
            marker = 0xe0e0e0e0;
            break;
        }
        g_usleep(1000);
    }
    qtest_quit(qts);
    return marker;
}

/* Map RAM, make one access to the INT2 window, then mark if it survived. */
static uint32_t access_outcome(uint32_t insn)
{
    const uint32_t code[] = {
        0x3c18bfa0,     /* lui   t8, 0xbfa0      the memory controller */
        0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
        0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
        0x3c08bfb8,     /* lui   t0, 0xbfb8      INT2's HPC1 window */
        insn,
        0x3c0aa800,     /* lui   t2, 0xa800      kseg1 view of RAM_BASE */
        0x3c0b600d,     /* lui   t3, 0x600d */
        0x356bf00d,     /* ori   t3, t3, 0xf00d */
        0xad4b0000,     /* sw    t3, 0(t2) */
        0x1000ffff,     /* b     . */
        0x00000000,     /* nop */
    };

    return run_guest(code, ARRAY_SIZE(code));
}

static void test_bus_errors(void)
{
    /* An off-lane write is logged and dropped: the processor goes on. */
    g_assert_cmphex(access_outcome(0xa10001f0), ==, 0x600df00d);  /* sb 0x1f0 */
    /* A byte write to a register and a read of one do not fault either. */
    g_assert_cmphex(access_outcome(0xa10001c7), ==, 0x600df00d);  /* sb 0x1c7 */
    g_assert_cmphex(access_outcome(0x910901c7), ==, 0x600df00d);  /* lbu 1c7 */
    /* A read of an unmodelled register and a word access bus-error. */
    g_assert_cmphex(access_outcome(0x910901e7), ==, 0xe0e0e0e0);  /* lbu 1e7 */
    g_assert_cmphex(access_outcome(0x910901f0), ==, 0xe0e0e0e0);  /* lbu 1f0 */
    g_assert_cmphex(access_outcome(0x8d0901c4), ==, 0xe0e0e0e0);  /* lw 0x1c4 */
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "int2.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    int64_t now;

    program(from, INT2_TIMER0_OFFSET, CTRL_C0_M2, 50);
    program(from, INT2_TIMER2_OFFSET, CTRL_C2_M2, 200);
    wr(from, INT2_LOCAL0_MASK_OFFSET, 0x5a);
    wr(from, INT2_PORT_CONFIG_OFFSET, 0x16);
    source(from, SRC_LOCAL0, 1, 1);
    /* Part of the way to the first counter 0 interrupt. */
    now = qtest_clock_step(from, 4 * MS + 50 * US);

    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    /* The qtest clock is not part of the stream; give the target the same. */
    qtest_clock_set(to, now);
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    g_assert_cmphex(rd(to, INT2_LOCAL0_MASK_OFFSET), ==, 0x5a);
    g_assert_cmphex(rd(to, INT2_PORT_CONFIG_OFFSET), ==, 0x16);
    g_assert_cmphex(rd(to, INT2_LOCAL0_STATUS_OFFSET), ==, 0x02);
    g_assert_cmphex(latch_counter2(to), ==, 150);
    qtest_clock_step(to, 10200 * US - 4 * MS - 50 * US - 1);
    g_assert_false(qtest_get_irq(to, IRQ_TIMER0));
    qtest_clock_step(to, 1);
    g_assert_true(qtest_get_irq(to, IRQ_TIMER0));
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = {
        "spin.bin", "guest.bin", "refused.log", "int2.sock",
    };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-int2-XXXXXX", NULL);
    qtest_add_func("/sgi-int2/registers", test_registers);
    qtest_add_func("/sgi-int2/cpu-lines", test_cpu_lines);
    qtest_add_func("/sgi-int2/fifo-full-is-not-in-status",
                   test_fifo_full_is_not_in_status);
    qtest_add_func("/sgi-int2/retrace-latch", test_retrace_latch);
    qtest_add_func("/sgi-int2/timer-cascade", test_timer_cascade);
    qtest_add_func("/sgi-int2/timer-modes", test_timer_modes);
    qtest_add_func("/sgi-int2/refused-accesses", test_refused_accesses);
    qtest_add_func("/sgi-int2/local0-status-write-back",
                   test_local0_status_write_back);
    qtest_add_func("/sgi-int2/bus-errors", test_bus_errors);
    qtest_add_func("/sgi-int2/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
