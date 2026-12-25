/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Express (GR2) board through its GIO graphics window, against
 * the real engine.
 */
#include "qemu/osdep.h"
#ifdef CONFIG_LINUX
#include <sched.h>
#endif
#include "qemu/bswap.h"
#include "qemu/sockets.h"
#include "libqtest.h"
#include "libqmp.h"
#include "qobject/qdict.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"
#include "sgi-mc-regs.h"
#include "display-shm-viewer.h"

#define GR2         UINT64_C(0x1f000000)
#define MC_BASE     UINT64_C(0x1fa00000)
#define INT2_BASE   UINT64_C(0x1fb801c0)
#define RAM_BASE    UINT64_C(0x08000000)
#define PROM_SIZE   524288
#define PROM_SIZE_R3000 262144
#define PIC1_BASE   UINT64_C(0x1fa00000)
#define PIC1_SYSID  0x00008
#define PIC1_DABR   0xa0000
#define PIC1_START  0xa0100
#define PIC1_DONE   (1u << 3)
#define PIC1_ERR    (1u << 2)
#define DESC_LAST   0x8000
#define DESC_GTOH   0x2000

#define SHRAM       0x00000
#define UCODE_READY 0x1fffc
#define FIFO        0x40000
#define DATA        0x4077c
#define INIT        0x40644
#define COLOR       0x40648
#define RECTI2D     0x40654
#define CTX_SAVE    0x40784
#define CTX_RESTORE 0x40788
#define CTX_SWITCH  0x407c0
#define FAST_LINE   0x40588
#define SYNC        0x40554
#define PRIM_END    0x407a8
#define PIXEL_XFER  0x40684
#define GE_WINDOW   0x68000
#define GE_REV      0x683f4
#define HQ          0x6a000
#define STATUS      (HQ + 0x40)
#define NUMGE       (HQ + 0x44)
#define FIN1        (HQ + 0x48)
#define FIN2        (HQ + 0x4c)
#define DMASYNC     (HQ + 0x50)
#define FULL_TMO    (HQ + 0x54)
#define EMPTY_TMO   (HQ + 0x58)
#define FIFO_FULL   (HQ + 0x5c)
#define FIFO_EMPTY  (HQ + 0x60)
#define GEDMA       (HQ + 0x68)
#define HQ_GEPC     (HQ + 0x6c)
#define GEPC        (HQ + 0x70)
#define UNSTALL     (HQ + 0x78)
#define PROBE_WORD  (HQ + 0x7c)
#define REFRESH     (HQ + 0x80)
#define FIN3        0x6b000
#define FIN3_ALIAS  (HQ + 0x100)
#define PORT0       0x6c000
#define PORT1       0x6c004
#define PORT2       0x6c008
#define PORT3       0x6c00c

#define FIN3_BIT    (1u << 0)
#define FIN2_BIT    (1u << 1)
#define FIN1_BIT    (1u << 2)
#define LOWATER     (1u << 13)
#define CTX_MAGIC   0x474c4358

static char *tmpdir;

static QTestState *start(const char *board, const char *extra)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);

    return qtest_initf("-M indigo -bios %s -accel tcg -S -display none "
                       "%s %s", prom, board, extra);
}

/* The engine's threads run only while the machine does. */
static void run(QTestState *q)
{
    qtest_qmp_assert_success(q, "{'execute': 'cont'}");
}

static void wr(QTestState *q, unsigned off, uint32_t v)
{
    qtest_writel(q, GR2 + off, v);
}

static uint32_t rd(QTestState *q, unsigned off)
{
    return qtest_readl(q, GR2 + off);
}

/* Wait for status bit @bit to be @set; the engine's threads run on. */
static void wait_status(QTestState *q, uint32_t bit, bool set)
{
    for (int i = 0; i < 5000; i++) {
        if (!!(rd(q, STATUS) & bit) == set) {
            return;
        }
        g_usleep(1000);
    }
    g_assert_not_reached();
}

/* The kernel's microcode start: the program counters, fin2, the class word. */
static void ucode_start(QTestState *q, uint32_t class)
{
    wr(q, GEPC, 0);
    wr(q, UNSTALL, 0);
    wr(q, FIN2, 0);
    wr(q, DATA, class);
}

static void test_probe(void)
{
    static const struct {
        const char *product;
        unsigned ges;
        unsigned port3;
    } boards[] = {
        { "xs24", 1, 0x15 }, { "xz", 2, 0x15 }, { "elan", 4, 0x15 },
        { "xs", 1, 0x3d },
    };

    for (int b = 0; b < ARRAY_SIZE(boards); b++) {
        g_autofree char *dev = g_strdup_printf("-device sgi-gr2,product=%s",
                                               boards[b].product);
        QTestState *q = start(dev, "");
        unsigned found = 0;

        g_assert_cmphex(rd(q, PROBE_WORD), ==, 0xdeadbeef);
        /* The kernel's byte loads, whatever the lane. */
        g_assert_cmphex(qtest_readb(q, GR2 + PORT0), ==, 0xdd);
        g_assert_cmphex(qtest_readb(q, GR2 + PORT0 + 1), ==, 0xdd);
        g_assert_cmphex(qtest_readb(q, GR2 + PORT1), ==, 0x04);
        g_assert_cmphex(qtest_readb(q, GR2 + PORT2), ==, 0x34);
        g_assert_cmphex(qtest_readb(q, GR2 + PORT3), ==, boards[b].port3);
        g_assert_cmphex(rd(q, PORT0), ==, 0xdd);
        /* The kernel's five-word write and read-back in each GE slot. */
        for (int slot = 0; slot < 8; slot++) {
            static const unsigned words[] = { 0x0, 0x7c, 0xfc, 0x17c, 0x1fc };
            bool answers = true;

            for (int i = 0; i < ARRAY_SIZE(words); i++) {
                wr(q, GE_WINDOW + 0x400 * slot + words[i],
                   0x5a000000 + 0x100 * slot + i);
            }
            for (int i = 0; i < ARRAY_SIZE(words); i++) {
                answers &= rd(q, GE_WINDOW + 0x400 * slot + words[i]) ==
                           0x5a000000 + 0x100 * slot + i;
            }
            found += answers;
            if (!answers) {
                g_assert_cmphex(rd(q, GE_WINDOW + 0x400 * slot), ==, 0);
            }
        }
        g_assert_cmpuint(found, ==, boards[b].ges);
        /* Revision bits 7:5 of the word at +0x683f4. */
        wr(q, GE_REV, 0);
        g_assert_cmphex(rd(q, GE_REV) >> 5 & 7, ==, 1);
        qtest_quit(q);
    }
}

static void test_monitor_ports(void)
{
    QTestState *q = start("-device sgi-gr2,monitor-type=5", "");

    g_assert_cmphex(qtest_readb(q, GR2 + PORT1), ==, 0x05);
    g_assert_cmphex(qtest_readb(q, GR2 + PORT2), ==, 0x34 | 0x02);
    qtest_quit(q);
}

static void test_status_and_finish_flags(void)
{
    QTestState *q = start("-device sgi-gr2", "");

    /* Revision 0, no flags, and the low-water bit. */
    g_assert_cmphex(rd(q, STATUS), ==, LOWATER);
    g_assert_cmphex(rd(q, HQ_GEPC) >> 16, ==, 0);
    wr(q, FIN1, 1);
    g_assert_cmphex(rd(q, STATUS), ==, LOWATER | FIN1_BIT);
    wr(q, FIN2, 1);
    wr(q, FIN3, 1);
    g_assert_cmphex(rd(q, STATUS), ==,
                    LOWATER | FIN1_BIT | FIN2_BIT | FIN3_BIT);
    /* NetBSD's address for the same flag. */
    g_assert_cmphex(rd(q, FIN3_ALIAS), ==, 1);
    wr(q, FIN3_ALIAS, 0);
    g_assert_cmphex(rd(q, STATUS), ==, LOWATER | FIN1_BIT | FIN2_BIT);
    wr(q, FIN1, 0);
    wr(q, FIN2, 0);
    wr(q, FIN3, 0);
    g_assert_cmphex(rd(q, STATUS), ==, LOWATER);
    qtest_quit(q);
}

/* The kernel's six HQ2 initialisation stores, which the engine takes twice. */
static void test_hq2_init_stores(void)
{
    QTestState *q = start("-device sgi-gr2,product=xz", "");

    for (int pass = 0; pass < 2; pass++) {
        wr(q, NUMGE, 2);
        wr(q, REFRESH, 0x10);
        wr(q, FULL_TMO, 100);
        wr(q, EMPTY_TMO, 255);
        wr(q, FIFO_FULL, 40);
        wr(q, FIFO_EMPTY, 1);
        g_assert_cmpuint(rd(q, NUMGE), ==, 2);
        g_assert_cmpuint(rd(q, REFRESH), ==, 0x10);
        g_assert_cmpuint(rd(q, FULL_TMO), ==, 100);
        g_assert_cmpuint(rd(q, EMPTY_TMO), ==, 255);
        g_assert_cmpuint(rd(q, FIFO_FULL), ==, 40);
        g_assert_cmpuint(rd(q, FIFO_EMPTY), ==, 1);
    }
    /* The microcode-ready flag is plain shared RAM, 0 at power-on. */
    g_assert_cmpuint(rd(q, UCODE_READY), ==, 0);
    wr(q, UCODE_READY, 1);
    wr(q, SHRAM + 0x10, 0x12345678);
    g_assert_cmpuint(rd(q, UCODE_READY), ==, 1);
    g_assert_cmphex(rd(q, SHRAM + 0x10), ==, 0x12345678);
    qtest_quit(q);
}

/* The text port's first commands are consumed and leave the board quiet. */
static void test_text_port_setup(void)
{
    QTestState *q = start("-device sgi-gr2", "");

    wr(q, GEPC, 0);
    wr(q, UNSTALL, 0);
    wr(q, INIT, 0);
    wr(q, COLOR, 0);
    wr(q, RECTI2D, 0);
    wr(q, DATA, 0);
    wr(q, DATA, 0);
    wr(q, DATA, 1279);
    wr(q, DATA, 1023);
    wr(q, UCODE_READY, 1);
    /* Nothing sets a finish flag but the start sequence. */
    g_assert_cmphex(rd(q, STATUS) & (FIN1_BIT | FIN2_BIT | FIN3_BIT), ==, 0);
    qtest_quit(q);
}

/* The kernel's start: the class word after unstall lets the poll finish. */
static void test_ucode_start(void)
{
    QTestState *q = start("-device sgi-gr2", "");

    run(q);
    wr(q, FIN2, 0);
    g_assert_cmphex(rd(q, STATUS) & FIN2_BIT, ==, 0);
    ucode_start(q, 0);
    wait_status(q, FIN2_BIT, true);
    wr(q, FIN2, 0);
    g_assert_cmphex(rd(q, STATUS) & FIN2_BIT, ==, 0);
    /* A second start, as a second run of the sequence makes. */
    ucode_start(q, 0);
    wait_status(q, FIN2_BIT, true);
    qtest_quit(q);
}

static void test_widths(void)
{
    QTestState *q = start("-device sgi-gr2", "");

    wr(q, SHRAM + 0x20, 0x11223344);
    g_assert_cmphex(qtest_readw(q, GR2 + SHRAM + 0x20), ==, 0x3344);
    g_assert_cmphex(qtest_readb(q, GR2 + SHRAM + 0x20), ==, 0x44);
    qtest_writeb(q, GR2 + SHRAM + 0x24, 0xab);
    g_assert_cmphex(rd(q, SHRAM + 0x24), ==, 0xab);
    qtest_writew(q, GR2 + SHRAM + 0x28, 0xbeef);
    g_assert_cmphex(rd(q, SHRAM + 0x28), ==, 0xbeef);
    /* A doubleword store is two words, the first at the lower address. */
    qtest_writeq(q, GR2 + SHRAM + 0x30, UINT64_C(0xdeadbeef01234567));
    g_assert_cmphex(rd(q, SHRAM + 0x30), ==, 0xdeadbeef);
    g_assert_cmphex(rd(q, SHRAM + 0x34), ==, 0x01234567);
    g_assert_cmphex(qtest_readq(q, GR2 + SHRAM + 0x30), ==,
                    UINT64_C(0xdeadbeef01234567));
    /* An offset no region decodes reads zero. */
    wr(q, 0x3c0000, 0x12345678);
    g_assert_cmphex(rd(q, 0x3c0000), ==, 0);
    g_assert_cmphex(rd(q, 0x3f8004), ==, 0);
    qtest_quit(q);
}

/* The window covers the Entry's probes; empty option slots time out. */
static void test_window_and_option_slots(void)
{
    const uint64_t gio_err_stat = MC_BASE + MC_GIO_ERR_STAT_OFFSET;
    QTestState *q = start("-device sgi-gr2", "");

    g_assert_cmphex(qtest_readl(q, GR2 + 0x3f0000 + 0x14), ==, 0);
    g_assert_cmphex(qtest_readl(q, gio_err_stat), ==, 0);
    qtest_readl(q, 0x1f400000);
    g_assert_cmphex(qtest_readl(q, gio_err_stat), ==,
                    MC_GIO_ERR_STAT_TIME_INPLACE);
    qtest_quit(q);
}

#define INT2_STATUS1 (INT2_BASE + 0x0b)
#define INT2_MASK0   (INT2_BASE + 0x07)
#define INT2_PORT    (INT2_BASE + 0x1f)

/* Line 2, the retrace, reaches INT2 local 1 bit 7; line 0: test_fifo_line. */
static void test_gio_interrupts(void)
{
    QTestState *q = start("-device sgi-gr2", "-icount shift=0");
    unsigned tries;

    qtest_irq_intercept_out_named(q, "/machine/int2", "sysbus-irq");
    qtest_writeb(q, INT2_MASK0, 0x01);
    /* With the power-on threshold of 0, commands do not raise the FIFO line. */
    for (int i = 0; i < 100; i++) {
        wr(q, COLOR, 0);
        wr(q, 0x40650, 0);
        wr(q, DATA, 0);
        wr(q, DATA, 0);
    }
    g_assert_false(qtest_get_irq(q, 0));
    qtest_qmp_assert_success(q, "{'execute': 'cont'}");
    qtest_writeb(q, INT2_PORT, 0x08);
    for (tries = 0; !(qtest_readb(q, INT2_STATUS1) & 0x80); tries++) {
        g_assert_cmpuint(tries, <, 5000);
        g_usleep(1000);
    }
    /* The kernel's acknowledge: clear and set bit 3; the next frame latches. */
    qtest_writeb(q, INT2_PORT, 0);
    g_assert_cmphex(qtest_readb(q, INT2_STATUS1) & 0x80, ==, 0);
    qtest_writeb(q, INT2_PORT, 0x08);
    for (tries = 0; !(qtest_readb(q, INT2_STATUS1) & 0x80); tries++) {
        g_assert_cmpuint(tries, <, 5000);
        g_usleep(1000);
    }
    g_assert_false(qtest_get_irq(q, 0));
    qtest_quit(q);
}

/* The FIFO count in status bits 12:6, in words. */
static unsigned fifo_count(QTestState *q)
{
    return (rd(q, STATUS) >> 6) & 0x7f;
}

/* INT2's local 0 output: status hides the FIFO level, so look at the line. */
static unsigned line0(QTestState *q)
{
    return qtest_get_irq(q, 0);
}

/* GIO line 0 rises at the FIFO threshold and falls as time drains the count. */
static void test_fifo_line(void)
{
    const unsigned drain_ns = 121;
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-gr2", prom);

    run(q);
    qtest_clock_timers(q, true);
    qtest_irq_intercept_out_named(q, "/machine/int2", "sysbus-irq");
    qtest_writeb(q, INT2_MASK0, 0x01);
    g_assert_cmpuint(line0(q), ==, 0);
    wr(q, FIFO_FULL, 40);
    for (int i = 0; i < 39; i++) {
        wr(q, COLOR, 0);
    }
    g_assert_cmpuint(fifo_count(q), ==, 39);
    g_assert_cmpuint(line0(q), ==, 0);
    wr(q, COLOR, 0);
    g_assert_cmpuint(fifo_count(q), ==, 40);
    g_assert_cmpuint(line0(q), ==, 1);

    /* One drained word puts the count under the threshold. */
    qtest_clock_step(q, drain_ns - 1);
    g_assert_cmpuint(line0(q), ==, 1);
    g_assert_cmpuint(fifo_count(q), ==, 40);
    /* The line falls on the engine's deadline, before anything reads status. */
    qtest_clock_step(q, 1);
    g_assert_cmpuint(line0(q), ==, 0);
    g_assert_cmpuint(fifo_count(q), ==, 39);

    /* The handler's way out: a threshold above the count lowers the line. */
    wr(q, COLOR, 0);
    g_assert_cmpuint(line0(q), ==, 1);
    wr(q, FIFO_FULL, 41);
    g_assert_cmpuint(line0(q), ==, 0);

    /* The count stops at 63 and a full drain empties it. */
    for (int i = 0; i < 100; i++) {
        wr(q, COLOR, 0);
    }
    g_assert_cmpuint(fifo_count(q), ==, 63);
    g_assert_cmpuint(line0(q), ==, 1);
    qtest_clock_step(q, 63 * drain_ns);
    g_assert_cmpuint(line0(q), ==, 0);
    g_assert_cmpuint(fifo_count(q), ==, 0);
    qtest_quit(q);
}

/* One CPU for both processes defers the main loop, so a stale timer shows. */
static void test_fifo_line_timer_shared_cpu(void)
{
    const unsigned drain_ns = 121;
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-gr2", prom);

#ifdef CONFIG_LINUX
    cpu_set_t cpu, all;

    g_assert_cmpint(sched_getaffinity(0, sizeof(all), &all), ==, 0);
    CPU_ZERO(&cpu);
    CPU_SET(sched_getcpu(), &cpu);
    g_assert_cmpint(sched_setaffinity(0, sizeof(cpu), &cpu), ==, 0);
    g_assert_cmpint(sched_setaffinity(qtest_pid(q), sizeof(cpu), &cpu), ==, 0);
#endif
    run(q);
    qtest_clock_timers(q, true);
    qtest_irq_intercept_out_named(q, "/machine/int2", "sysbus-irq");
    qtest_writeb(q, INT2_MASK0, 0x01);
    for (int i = 0; i < 150; i++) {
        wr(q, FIFO_FULL, 40);
        for (int j = 0; j < 45; j++) {
            wr(q, COLOR, 0);
        }
        wr(q, FIFO_FULL, 44);
        qtest_clock_step(q, 2 * drain_ns);
        g_assert_cmpuint(line0(q), ==, 0);
        qtest_clock_step(q, 63 * drain_ns);
    }
    qtest_quit(q);
#ifdef CONFIG_LINUX
    sched_setaffinity(0, sizeof(all), &all);
#endif
}

static uint64_t tap_frames(QTestState *q)
{
    QDict *rsp = qtest_qmp(q, "{'execute': 'qom-get', 'arguments': "
                           "{'path': '/machine/peripheral/gr2', "
                           "'property': 'x-test-tap-frames'}}");
    uint64_t frames = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return frames;
}

/* A VC1 programmed for 1280 by 1024, the way the init sequences do. */
static void program_vc1(QTestState *q)
{
    static const struct { unsigned reg; bool sram; uint32_t val; } w[] = {
        { 0x9f0, true, 0 }, { 0x9f2, true, 1280 },
        { 0x40, false, 0xb00 }, { 0x42, false, 0xb00 + 2 * 1024 },
        { 0x14, false, 0 },
    };

    for (int i = 0; i < ARRAY_SIZE(w); i++) {
        wr(q, 0x6c050, w[i].reg & 0xff);
        wr(q, 0x6c054, w[i].reg >> 8);
        wr(q, w[i].sram ? 0x6c048 : 0x6c040, w[i].val);
    }
}

/* Frames the retrace delivers over one second of virtual time. */
static uint64_t frames_in_a_second(QTestState *q)
{
    uint64_t before = tap_frames(q);

    qtest_clock_step(q, 1000000000);
    return tap_frames(q) - before;
}

/* The line falls on the engine's deadline with no register access at all. */
static void test_fifo_line_timer(void)
{
    const unsigned drain_ns = 121;
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-gr2", prom);

    run(q);
    qtest_clock_timers(q, true);
    qtest_irq_intercept_out_named(q, "/machine/int2", "sysbus-irq");
    qtest_writeb(q, INT2_MASK0, 0x01);
    wr(q, FIFO_FULL, 40);
    for (int i = 0; i < 40; i++) {
        wr(q, COLOR, 0);
    }
    /* Only the clock moves from here: no status read arms or pumps. */
    g_assert_cmpuint(line0(q), ==, 1);
    qtest_clock_step(q, drain_ns - 1);
    g_assert_cmpuint(line0(q), ==, 1);
    qtest_clock_step(q, 1);
    g_assert_cmpuint(line0(q), ==, 0);

    /* A threshold store that leaves the line up moves the deadline in. */
    for (int i = 0; i < 6; i++) {
        wr(q, COLOR, 0);
    }
    g_assert_cmpuint(line0(q), ==, 1);
    wr(q, FIFO_FULL, 44);
    g_assert_cmpuint(line0(q), ==, 1);
    qtest_clock_step(q, 2 * drain_ns);
    g_assert_cmpuint(line0(q), ==, 0);
    qtest_quit(q);
}

/* The retrace is 60 Hz until the VC1 is programmed, then the monitor's. */
static void test_retrace_period(void)
{
    static const struct { const char *args; unsigned hz; } modes[] = {
        { "monitor-type=0", 60 }, { "monitor-type=1", 72 },
    };
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);

    for (int i = 0; i < ARRAY_SIZE(modes); i++) {
        QTestState *q = qtest_initf("-M indigo -bios %s -S -display "
                                    "none -device sgi-gr2,id=gr2,%s", prom,
                                    modes[i].args);

        run(q);
        qtest_clock_timers(q, true);
        qtest_qmp_assert_success(q, "{'execute': 'qom-set', 'arguments': "
            "{'path': '/machine/peripheral/gr2', 'property': 'x-test-tap', "
            "'value': true}}");
        g_assert_cmpuint(frames_in_a_second(q), ==, 60);
        program_vc1(q);
        /* The first frame after the store takes the new period. */
        qtest_clock_step(q, 100000000);
        g_assert_cmpuint(frames_in_a_second(q), ==, modes[i].hz);
        qtest_quit(q);
    }
}

/* INT2's VME status bit 0 reads 1 for the blanking share after a retrace. */
static void test_retrace_status(void)
{
    const uint64_t vme_status = INT2_BASE + 0x13;
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-gr2", prom);
    unsigned high = 0, edges = 0, last = qtest_readb(q, vme_status) & 1;

    run(q);
    qtest_clock_timers(q, true);
    /* Scan-out until the first retrace. */
    g_assert_cmpuint(last, ==, 0);
    for (int i = 0; i < 400; i++) {
        unsigned now;

        qtest_clock_step(q, 100000);
        now = qtest_readb(q, vme_status) & 1;
        high += now;
        edges += now != last;
        last = now;
    }
    /* 40 ms is 2.4 frames: a rise and a fall each, blank well under 1 ms. */
    g_assert_cmpuint(edges, >=, 4);
    g_assert_cmpuint(high, >=, 6);
    g_assert_cmpuint(high, <=, 30);
    qtest_quit(q);
}

static void test_graphics_reset(void)
{
    const uint64_t cpuctrl0 = MC_BASE + 4;
    QTestState *q = start("-device sgi-gr2", "");

    wr(q, NUMGE, 2);
    wr(q, UCODE_READY, 1);
    wr(q, FIN1, 1);
    /* Deasserting the line leaves the board alone. */
    qtest_writel(q, cpuctrl0, 0x100412);
    g_assert_cmpuint(rd(q, NUMGE), ==, 2);
    qtest_writel(q, cpuctrl0, 0x100012);
    g_assert_cmpuint(rd(q, NUMGE), ==, 0);
    g_assert_cmpuint(rd(q, UCODE_READY), ==, 0);
    g_assert_cmphex(rd(q, STATUS), ==, LOWATER);
    g_assert_cmphex(rd(q, PROBE_WORD), ==, 0xdeadbeef);
    qtest_quit(q);
}

/* One graphics DMA line the way the kernel programs it, run to the end. */
static void gdma_run(QTestState *q, unsigned mode, uint32_t mem, uint32_t gio,
                     unsigned bytes)
{
    qtest_writel(q, MC_BASE + MC_DMA_CAUSE_OFFSET, 0);
    qtest_writel(q, MC_BASE + MC_DMA_CTL_OFFSET, 0);
    qtest_writel(q, MC_BASE + MC_DMA_MEMADR_OFFSET, mem);
    qtest_writel(q, MC_BASE + MC_DMA_MODE_OFFSET, mode);
    qtest_writel(q, MC_BASE + MC_DMA_SIZE_OFFSET, 1 << 16 | bytes);
    qtest_writel(q, MC_BASE + MC_DMA_STRIDE_OFFSET, 1 << 16);
    qtest_writel(q, MC_BASE + MC_DMA_GIO_ADRS_OFFSET, gio);
    for (int i = 0; i < 100; i++) {
        uint32_t run = qtest_readl(q, MC_BASE + MC_DMA_RUN_OFFSET);

        if (!(run & MC_DMA_RUN_RUNNING_INPLACE)) {
            break;
        }
        qtest_clock_step(q, 1000000);
    }
}

/* A GL context switch: the outgoing context's image waits to be saved. */
static void switch_context(QTestState *q, uint32_t id)
{
    wr(q, FIN2, 0);
    wr(q, CTX_SWITCH, id);
    wr(q, DATA, 0);
    wr(q, DATA, 0);
    wait_status(q, FIN2_BIT, true);
}

/* The kernel's context save and restore move words through the MC's DMA. */
static void test_context_dma(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    /* The qtest accelerator alone, so that the clock can be stepped. */
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-gr2", prom);
    uint8_t pattern[64], image[64];
    uint32_t words;

    run(q);
    qtest_clock_timers(q, true);
    qtest_writel(q, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    switch_context(q, 1);
    switch_context(q, 2);
    words = rd(q, SHRAM + 0xc08);
    g_assert_cmpuint(words, >=, 16);

    /* Board to host: the kernel's save, mode 0x56 on the data port. */
    memset(pattern, 0xa5, sizeof(pattern));
    qtest_memwrite(q, RAM_BASE + 0x2000, pattern, sizeof(pattern));
    wr(q, DMASYNC, 2);
    wr(q, FIN2, 0);
    wr(q, CTX_SAVE, 0);
    gdma_run(q, 0x56, RAM_BASE + 0x2000, GR2 + GEDMA, sizeof(image));
    g_assert_cmphex(qtest_readl(q, MC_BASE + MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    qtest_memread(q, RAM_BASE + 0x2000, image, sizeof(image));
    g_assert_cmphex(ldl_be_p(image), ==, CTX_MAGIC);
    wait_status(q, FIN2_BIT, true);

    /* Host to board: a restore of 16 words, which finishes on the last. */
    qtest_memwrite(q, RAM_BASE + 0x4000, image, sizeof(image));
    wr(q, DMASYNC, 2);
    wr(q, FIN2, 0);
    wr(q, CTX_RESTORE, 16);
    gdma_run(q, 0x54, RAM_BASE + 0x4000, GR2 + GEDMA, 32);
    g_assert_cmphex(qtest_readl(q, MC_BASE + MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_usleep(20000);
    g_assert_cmphex(rd(q, STATUS) & FIN2_BIT, ==, 0);
    gdma_run(q, 0x54, RAM_BASE + 0x4020, GR2 + GEDMA, 32);
    wait_status(q, FIN2_BIT, true);
    qtest_quit(q);
}

/* The R3000 Indigo's PIC1 hands the board one run for each descriptor. */
static QTestState *start_r3000(const char *extra)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom-r3000.bin", NULL);

    return qtest_initf("-M indigo -cpu R3000A -m 32M -bios %s -S -display none "
                       "-device sgi-gr2 %s", prom, extra);
}

/*
 * A chain to the data port, a descriptor for each 4092 bytes its count field
 * holds; sysid says how the chain ended.
 */
static uint32_t pic1_run(QTestState *q, uint32_t host, uint32_t bytes,
                         bool to_host)
{
    uint32_t at = 0x1000;

    while (bytes) {
        uint32_t n = MIN(bytes, 4092);
        bool last = n == bytes;
        const uint32_t w[5] = {
            host, (last ? DESC_LAST : 0) | (to_host ? DESC_GTOH : 0) | n,
            GR2 + GEDMA, 0, last ? 0 : at + 0x14,
        };

        for (int i = 0; i < 5; i++) {
            qtest_writel(q, at + 4 * i, w[i]);
        }
        host += n;
        bytes -= n;
        at += 0x14;
    }
    qtest_writel(q, PIC1_BASE + PIC1_DABR, 0x1000);
    qtest_writel(q, PIC1_BASE + PIC1_START, 0);
    return qtest_readl(q, PIC1_BASE + PIC1_SYSID) & (PIC1_DONE | PIC1_ERR);
}

/* The context save and restore of test_context_dma, through the PIC1. */
static void test_context_dma_pic1(void)
{
    QTestState *q = start_r3000("");
    uint8_t pattern[64], image[64];

    run(q);
    switch_context(q, 1);
    switch_context(q, 2);
    g_assert_cmpuint(rd(q, SHRAM + 0xc08), >=, 16);

    memset(pattern, 0xa5, sizeof(pattern));
    qtest_memwrite(q, 0x2000, pattern, sizeof(pattern));
    wr(q, DMASYNC, 2);
    wr(q, FIN2, 0);
    wr(q, CTX_SAVE, 0);
    g_assert_cmphex(pic1_run(q, 0x2000, sizeof(image), true), ==, PIC1_DONE);
    qtest_memread(q, 0x2000, image, sizeof(image));
    g_assert_cmphex(ldl_be_p(image), ==, CTX_MAGIC);
    wait_status(q, FIN2_BIT, true);

    /* A restore of 16 words finishes on the last one. */
    qtest_memwrite(q, 0x4000, image, sizeof(image));
    wr(q, DMASYNC, 2);
    wr(q, FIN2, 0);
    wr(q, CTX_RESTORE, 16);
    g_assert_cmphex(pic1_run(q, 0x4000, 32, false), ==, PIC1_DONE);
    g_usleep(20000);
    g_assert_cmphex(rd(q, STATUS) & FIN2_BIT, ==, 0);
    g_assert_cmphex(pic1_run(q, 0x4020, 32, false), ==, PIC1_DONE);
    wait_status(q, FIN2_BIT, true);
    qtest_quit(q);
}

/*
 * A context save is read out as the board produces it, so the run must wait
 * for words the HQ2 thread has yet to publish; see test_dma_read_waits.
 */
static void test_dma_read_waits_pic1(void)
{
    QTestState *q = start_r3000("");
    unsigned words, refused = 0;

    run(q);
    switch_context(q, 1);
    switch_context(q, 2);
    words = rd(q, SHRAM + 0xc08);
    for (int i = 0; i < 2000; i++) {
        wr(q, DMASYNC, 2);
        wr(q, FIN2, 0);
        wr(q, CTX_SAVE, 0);
        refused += pic1_run(q, 0x2000, words * 4, true) != PIC1_DONE;
        wait_status(q, FIN2_BIT, true);
    }
    g_assert_cmpuint(refused, ==, 0);
    qtest_quit(q);
}

/*
 * The R3000 PROM's pixel test: a ramp to two rows and back through the PIC1,
 * with fin1 down until the command's fifth word.
 */
static void test_pixel_transfer_pic1(void)
{
    QTestState *q = start_r3000("");
    uint32_t ramp[256], row[256], zero[256] = { 0 };

    for (int i = 0; i < 256; i++) {
        stl_be_p(&ramp[i], i);
    }
    run(q);
    ucode_start(q, 1);
    wait_status(q, FIN2_BIT, true);

    for (int y = 0; y < 1024; y += 1023) {
        wr(q, FIN1, 0);
        wr(q, PIXEL_XFER, 1);
        wr(q, FIFO, 0);
        wr(q, FIFO, y);
        wr(q, FIFO, 255);
        g_usleep(20000);
        g_assert_cmphex(rd(q, STATUS) & FIN1_BIT, ==, 0);
        wr(q, FIFO, y);
        qtest_memwrite(q, 0x2000, ramp, sizeof(ramp));
        g_assert_cmphex(pic1_run(q, 0x2000, sizeof(ramp), false), ==,
                        PIC1_DONE);
        wait_status(q, FIN1_BIT, true);
    }
    for (int y = 0; y < 1024; y += 1023) {
        wr(q, FIN1, 0);
        wr(q, PIXEL_XFER, 0);
        wr(q, FIFO, 0);
        wr(q, FIFO, y);
        wr(q, FIFO, 255);
        wr(q, FIFO, y);
        qtest_memwrite(q, 0x3000, zero, sizeof(zero));
        g_assert_cmphex(pic1_run(q, 0x3000, sizeof(row), true), ==, PIC1_DONE);
        wait_status(q, FIN1_BIT, true);
        qtest_memread(q, 0x3000, row, sizeof(row));
        g_assert_cmpmem(row, sizeof(row), ramp, sizeof(ramp));
    }
    qtest_quit(q);
}

/* A refused line ends the transfer with no cause bit and no GIO time-out. */
static void assert_refused(QTestState *q)
{
    g_assert_cmphex(qtest_readl(q, MC_BASE + MC_DMA_RUN_OFFSET) &
                    MC_DMA_RUN_RUNNING_INPLACE, ==, 0);
    g_assert_cmphex(qtest_readl(q, MC_BASE + MC_DMA_CAUSE_OFFSET), ==, 0);
    g_assert_cmphex(qtest_readl(q, MC_BASE + MC_GIO_ERR_STAT_OFFSET) &
                    MC_GIO_ERR_STAT_TIME_INPLACE, ==, 0);
}

/* A line at another offset or of part of a word is refused and logged. */
static void test_dma_refusals(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_autofree char *log = g_build_filename(tmpdir, "dma.log", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-d guest_errors -D %s -device sgi-gr2",
                                prom, log);
    g_autofree char *text = NULL;

    qtest_clock_timers(q, true);
    qtest_writel(q, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    gdma_run(q, 0x54, RAM_BASE + 0x2000, GR2 + GEDMA + 4, 8);
    assert_refused(q);
    gdma_run(q, 0x54, RAM_BASE + 0x2000, GR2 + GEDMA, 6);
    assert_refused(q);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text,
                            "graphics DMA of 8 bytes at 0x6a06c refused"));
    g_assert_nonnull(strstr(text,
                            "graphics DMA of 6 bytes at 0x6a068 refused"));
    g_unlink(log);
}

/* A read with nothing queued is refused rather than waited on. */
static void test_dma_empty_port(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_autofree char *log = g_build_filename(tmpdir, "empty.log", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-d guest_errors -D %s -device sgi-gr2",
                                prom, log);
    g_autofree char *text = NULL;

    run(q);
    qtest_clock_timers(q, true);
    qtest_writel(q, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    gdma_run(q, 0x56, RAM_BASE + 0x2000, GR2 + GEDMA, 32);
    assert_refused(q);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "data port stopped after 0 of 8 words"));
    g_unlink(log);
}

/*
 * A context save is read as the board produces it: the port is empty until the
 * HQ2 thread publishes, which a refusal must not cut off. Refusals are rare.
 */
static void test_dma_read_waits(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -S -display none "
                                "-device sgi-gr2", prom);
    unsigned words, refused = 0;

    run(q);
    qtest_clock_timers(q, true);
    qtest_writel(q, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    switch_context(q, 1);
    switch_context(q, 2);
    words = rd(q, SHRAM + 0xc08);
    for (int i = 0; i < 20000; i++) {
        wr(q, DMASYNC, 2);
        wr(q, FIN2, 0);
        wr(q, CTX_SAVE, 0);
        gdma_run(q, 0x56, RAM_BASE + 0x2000, GR2 + GEDMA, words * 4);
        refused += qtest_readl(q, MC_BASE + MC_DMA_CAUSE_OFFSET) !=
                   MC_DMA_CAUSE_COMPLETE_INPLACE;
        wait_status(q, FIN2_BIT, true);
    }
    g_assert_cmpuint(refused, ==, 0);
    qtest_quit(q);
}

static void test_screendump_size(void)
{
    g_autofree char *path = g_build_filename(tmpdir, "screen.ppm", NULL);
    static const struct {
        const char *args;
        const char *header;
    } modes[] = {
        { "-device sgi-gr2", "P6\n1280 1024\n255\n" },
        { "-device sgi-gr2,monitor-type=6", "P6\n1024 768\n255\n" },
    };

    for (int i = 0; i < ARRAY_SIZE(modes); i++) {
        QTestState *q = start(modes[i].args, "");
        char *file;
        gsize size;

        qtest_qmp_assert_success(q,
            "{'execute':'screendump','arguments':{'filename':%s}}", path);
        g_assert_true(g_file_get_contents(path, &file, &size, NULL));
        g_assert_cmpuint(size, >, strlen(modes[i].header));
        g_assert_cmpmem(file, strlen(modes[i].header), modes[i].header,
                        strlen(modes[i].header));
        g_free(file);
        g_unlink(path);
        qtest_quit(q);
    }
}

/* Slot 354's segments are taken and not drawn: one log line, no finish flag. */
static void test_fast_line_list(void)
{
    static const uint32_t list[][5] = {
        { 0x00ff, 10, 20, 110, 70 },
        { 0xaaaa, 300, 400, 5, 6 },
        { 0xffff, 0, 0, 0, 0 },
    };
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_autofree char *log = g_build_filename(tmpdir, "fast-line.log", NULL);
    QTestState *q = qtest_initf("-M indigo -bios %s -accel tcg -S "
                                "-display none -d unimp -D %s "
                                "-device sgi-gr2", prom, log);
    const char *note = "slot 354 (X_FAST_LINE) pixel output is unimplemented";
    g_autofree char *text = NULL;
    int seen = 0;

    run(q);
    for (int pass = 0; pass < 2; pass++) {
        wr(q, FAST_LINE, 0);
        for (int i = 0; i < ARRAY_SIZE(list); i++) {
            for (int j = 0; j < 5; j++) {
                wr(q, DATA, list[i][j]);
            }
        }
        wr(q, PRIM_END, 0);
    }
    g_assert_cmphex(rd(q, STATUS) & (FIN1_BIT | FIN2_BIT | FIN3_BIT), ==, 0);
    wr(q, SYNC, 0);
    wait_status(q, FIN3_BIT, true);
    g_assert_cmphex(rd(q, STATUS) & (FIN1_BIT | FIN2_BIT), ==, 0);
    qtest_quit(q);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    for (const char *at = text; (at = strstr(at, note)); at += strlen(note)) {
        seen++;
    }
    g_assert_cmpint(seen, ==, 1);
    g_unlink(log);
}

/* The catalogue's slot and products, and the one board of the window. */
static void test_slots(void)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    QTestState *q = start("-device sgi-gr2,slot=head-0,product=elan", "");
    const char *head1[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-gr2,slot=head-1", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *product[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-gr2,product=other", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *twice[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-gr2", "-device", "sgi-gr2", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *entry_after[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-gr2", "-device", "sgi-lg1", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *entry_before[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom,
        "-device", "sgi-lg1,slot=head-1", "-device", "sgi-gr2", "-display",
        "none", "-S", "-qmp", "stdio", NULL,
    };

    g_assert_cmphex(rd(q, PROBE_WORD), ==, 0xdeadbeef);
    qtest_quit(q);

    assert_qtest_launch_rejected(head1, "takes sgi-lg1, not sgi-gr2");
    assert_qtest_launch_rejected(product,
                                 "does not offer sgi-gr2 product=other");
    assert_qtest_launch_rejected(twice, "already holds");
    assert_qtest_launch_rejected(entry_after, "Express board");
    assert_qtest_launch_rejected(entry_before, "Express board");
}

#define VC1_ADDR_LO 0x6c050
#define VC1_ADDR_HI 0x6c054
#define VC1_CTRL    0x6c058
#define VC1_REG     0x6c040
#define VC1_SRAM    0x6c048
#define XMAP_ADDR   0x6c1b4
#define XMAP_DATA   0x6c1a8
#define XMAP_CMD    0x6c1b0
#define XMAP_MODE   0x6c1a4
#define CURSOR_ON   0x30
#define PPM_HEADER  17
#define CURSOR_RGB  0xffffff
/* Colour index 0 through the ramp map display_program sets. */
#define SCREEN_RGB  0x00ff00

static void vc1_reg(QTestState *q, unsigned reg, uint32_t val)
{
    wr(q, VC1_ADDR_LO, reg);
    wr(q, VC1_ADDR_HI, 0);
    wr(q, VC1_REG, val);
}

static void vc1_sram(QTestState *q, unsigned at, uint32_t val)
{
    wr(q, VC1_ADDR_LO, at & 0xff);
    wr(q, VC1_ADDR_HI, at >> 8);
    wr(q, VC1_SRAM, val);
}

/* Colour index 0 through a ramp map and identity DACs: a picture to show. */
static void display_program(QTestState *q)
{
    wr(q, XMAP_CMD, 0);
    wr(q, XMAP_ADDR, 0);
    wr(q, XMAP_MODE, 0x82000000);
    wr(q, XMAP_ADDR, 0x10);
    for (unsigned i = 0; i < 256; i++) {
        wr(q, XMAP_CMD, i);
        qtest_writeb(q, GR2 + XMAP_DATA, i * 3);
        qtest_writeb(q, GR2 + XMAP_DATA, 255 - i);
        qtest_writeb(q, GR2 + XMAP_DATA, i * 7);
    }
    for (int d = 0; d < 3; d++) {
        unsigned dac = 0x6c0a0 + 0x20 * d;

        wr(q, dac, 0);
        for (unsigned i = 0; i < 256; i++) {
            wr(q, dac + 4, i);
        }
        wr(q, dac, 4);
        wr(q, dac + 8, 0xff);
    }
}

/* The hardware cursor's glyph top-left is (x, y); its y register adds 35. */
static void cursor_at(QTestState *q, unsigned x, unsigned y)
{
    vc1_reg(q, 0x22, x);
    vc1_reg(q, 0x24, y + 35);
}

/* A white glyph (colour 1) at glyph address 0x1000; the cursor stays off. */
static void cursor_load(QTestState *q, unsigned x, unsigned y)
{
    for (int w = 0; w < 64; w++) {
        vc1_sram(q, 0x1000 + 2 * w, 0xffff);
    }
    vc1_reg(q, 0x20, 0x1000);
    cursor_at(q, x, y);
    wr(q, XMAP_ADDR, 0x1c);
    wr(q, XMAP_CMD, 1);
    for (int i = 0; i < 3; i++) {
        qtest_writeb(q, GR2 + XMAP_DATA, 0xff);
    }
}

/*
 * The monitor's QMP dispatcher waits for a screendump, and with it every other
 * QMP command: during one, HMP on a second socket reads and sets the device.
 */
static char *hmp_read(int fd)
{
    GString *out = g_string_new(NULL);

    while (!g_str_has_suffix(out->str, "(qemu) ")) {
        char buf[256];
        ssize_t n = recv(fd, buf, sizeof(buf), 0);

        g_assert_cmpint(n, >, 0);
        g_string_append_len(out, buf, n);
    }
    return g_string_free(out, false);
}

static char *hmp(int fd, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static char *hmp(int fd, const char *fmt, ...)
{
    g_autofree char *line = NULL;
    va_list ap;

    va_start(ap, fmt);
    line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_assert_cmpint(qemu_send_full(fd, line, strlen(line)), ==, strlen(line));
    g_assert_cmpint(qemu_send_full(fd, "\n", 1), ==, 1);
    return hmp_read(fd);
}

/* The reply is the last line before the prompt, after the command's echo. */
static uint64_t hmp_u64(int fd, const char *prop)
{
    g_autofree char *out = hmp(fd, "qom-get /machine/peripheral/gr2 %s", prop);
    g_auto(GStrv) lines = g_strsplit(out, "\r\n", 0);
    unsigned n = g_strv_length(lines);

    g_assert_cmpuint(n, >=, 2);
    return g_ascii_strtoull(lines[n - 2], NULL, 0);
}

static void hmp_set_u32(int fd, const char *prop, uint32_t v)
{
    g_free(hmp(fd, "qom-set /machine/peripheral/gr2 %s %u", prop, v));
}

static void dump_send(QTestState *q, const char *file)
{
    qtest_qmp_send(q, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s}}", file);
}

static void dump_wait(QTestState *q)
{
    for (;;) {
        QDict *rsp = qtest_qmp_receive(q);
        bool ours = qdict_haskey(rsp, "return") || qdict_haskey(rsp, "error");

        g_assert_false(qdict_haskey(rsp, "error"));
        qobject_unref(rsp);
        if (ours) {
            return;
        }
    }
}

/* Pixel (x, y) of the 1280 by 1024 picture a screendump wrote, 0xRRGGBB. */
static uint32_t dump_pixel(const char *file, unsigned x, unsigned y)
{
    g_autofree char *ppm = NULL;
    const uint8_t *p;
    gsize size;

    g_assert_true(g_file_get_contents(file, &ppm, &size, NULL));
    g_assert_cmpuint(size, ==, PPM_HEADER + 3 * 1280 * 1024);
    p = (const uint8_t *)ppm + PPM_HEADER + 3 * ((size_t)y * 1280 + x);
    return p[0] << 16 | p[1] << 8 | p[2];
}

typedef struct Gr2Rig {
    QTestState *q;
    int mon;
    char *file;
} Gr2Rig;

/* A board with a white cursor at (200, 300) shown, and its first picture. */
static Gr2Rig *rig_new(const char *args)
{
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_autofree char *sock = g_build_filename(tmpdir, "gr2-mon.sock", NULL);
    Gr2Rig *r = g_new0(Gr2Rig, 1);

    unlink(sock);
    r->q = qtest_initf("-M indigo -bios %s -S -display none "
                       "-device sgi-gr2,id=gr2 "
                       "-monitor unix:%s,server=on,wait=off %s", prom, sock,
                       args);
    r->mon = unix_connect(sock, NULL);
    g_assert_cmpint(r->mon, >=, 0);
    g_free(hmp_read(r->mon));
    r->file = g_build_filename(tmpdir, "gr2-screen.ppm", NULL);
    run(r->q);
    qtest_clock_timers(r->q, true);
    display_program(r->q);
    cursor_load(r->q, 200, 300);
    wr(r->q, VC1_CTRL, CURSOR_ON);
    /* The first look is the whole picture; later updates take rows. */
    dump_send(r->q, r->file);
    dump_wait(r->q);
    g_assert_cmphex(dump_pixel(r->file, 200, 300), ==, CURSOR_RGB);
    return r;
}

static void rig_free(Gr2Rig *r)
{
    close(r->mon);
    qtest_quit(r->q);
    g_unlink(r->file);
    g_free(r->file);
    g_free(r);
}

/*
 * Time, not a counter, to reach the hold: a slow host can miss it, and a
 * test then checks less, never more.
 */
static void settle(QTestState *q)
{
    for (int i = 0; i < 300; i++) {
        rd(q, PROBE_WORD);
    }
    g_usleep(100000);
}

/* A draw after a compose took its rows is shown by the next update. */
static void test_draw_behind_compose(void)
{
    Gr2Rig *r = rig_new("");

    cursor_at(r->q, 200, 400);
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 60000);
    dump_send(r->q, r->file);
    settle(r->q);
    cursor_at(r->q, 500, 600);
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 0);
    dump_wait(r->q);
    /* Whatever the compose took, no row it shows is the cursor's old place. */
    g_assert_cmphex(dump_pixel(r->file, 200, 300), ==, SCREEN_RGB);
    g_assert_cmphex(dump_pixel(r->file, 200, 400), ==, SCREEN_RGB);

    dump_send(r->q, r->file);
    dump_wait(r->q);
    g_assert_cmphex(dump_pixel(r->file, 500, 600), ==, CURSOR_RGB);
    g_assert_cmphex(dump_pixel(r->file, 200, 400), ==, SCREEN_RGB);
    rig_free(r);
}

/* A compose held out reaches neither a register, nor the FIFO line. */
static void test_slow_compose_holds_nothing(void)
{
    Gr2Rig *r = rig_new("");
    QTestState *q = r->q;
    uint64_t frames;

    qtest_irq_intercept_out_named(q, "/machine/int2", "sysbus-irq");
    qtest_writeb(q, INT2_MASK0, 0x01);
    cursor_at(q, 200, 400);
    frames = hmp_u64(r->mon, "x-test-cpu-frames");
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 60000);
    dump_send(q, r->file);
    settle(q);

    wr(q, FIFO_FULL, 40);
    for (int i = 0; i < 40; i++) {
        wr(q, COLOR, 0);
    }
    g_assert_cmpuint(fifo_count(q), ==, 40);
    g_assert_cmpuint(line0(q), ==, 1);
    wr(q, FIFO_FULL, 41);
    g_assert_cmpuint(line0(q), ==, 0);
    g_assert_cmphex(rd(q, PROBE_WORD), ==, 0xdeadbeef);
    g_assert_cmpuint(hmp_u64(r->mon, "x-test-cpu-frames"), ==, frames);

    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 0);
    dump_wait(q);
    g_assert_cmpuint(hmp_u64(r->mon, "x-test-cpu-frames"), ==, frames + 1);
    g_assert_cmphex(dump_pixel(r->file, 200, 400), ==, CURSOR_RGB);
    rig_free(r);
}

/* Every update is composed and shows the draw before it. */
static void test_no_update_skipped(void)
{
    Gr2Rig *r = rig_new("");

    for (unsigned i = 0; i < 5; i++) {
        unsigned x = 100 + 150 * i, y = 100 + 160 * i;
        uint64_t frames = hmp_u64(r->mon, "x-test-cpu-frames");

        cursor_at(r->q, x, y);
        dump_send(r->q, r->file);
        dump_wait(r->q);
        g_assert_cmpuint(hmp_u64(r->mon, "x-test-cpu-frames"), ==, frames + 1);
        g_assert_cmphex(dump_pixel(r->file, x, y), ==, CURSOR_RGB);
        g_assert_cmphex(dump_pixel(r->file, 200, 300), ==, SCREEN_RGB);
    }
    rig_free(r);
}

/* A stop, a reset and the end of the machine with a compose out. */
static void test_compose_at_stop(void)
{
    Gr2Rig *r = rig_new("");
    QTestState *q = r->q;
    uint64_t frames;
    int64_t t0;

    cursor_at(q, 200, 400);
    frames = hmp_u64(r->mon, "x-test-cpu-frames");
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 1000);
    dump_send(q, r->file);
    settle(q);
    g_free(hmp(r->mon, "stop"));
    /* The stop took the compose: it is shown before the stop is done. */
    g_assert_cmpuint(hmp_u64(r->mon, "x-test-cpu-frames"), ==, frames + 1);
    dump_wait(q);
    g_assert_cmphex(dump_pixel(r->file, 200, 400), ==, CURSOR_RGB);
    g_free(hmp(r->mon, "cont"));

    cursor_at(q, 700, 500);
    wr(q, UCODE_READY, 1);
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 2000);
    dump_send(q, r->file);
    settle(q);
    t0 = g_get_monotonic_time();
    g_free(hmp(r->mon, "system_reset"));
    /* The reset waits for the compose, then clears the board. */
    g_assert_cmpint(g_get_monotonic_time() - t0, >, 500000);
    for (int i = 0; i < 5000 && rd(q, UCODE_READY); i++) {
        g_usleep(1000);
    }
    g_assert_cmpuint(rd(q, UCODE_READY), ==, 0);
    dump_wait(q);
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 0);
    dump_send(q, r->file);
    dump_wait(q);
    g_assert_cmphex(dump_pixel(r->file, 700, 500), ==, 0);
    g_assert_cmphex(dump_pixel(r->file, 200, 400), ==, 0);

    /* QEMU exits without unrealizing: this shows the exit does not hang. */
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 1000);
    dump_send(q, r->file);
    settle(q);
    rig_free(r);
}

/* A tap makes the clock's retrace update synchronously, so it waits. */
static void test_tap_update_waits(void)
{
    Gr2Rig *r = rig_new("");
    QTestState *q = r->q;
    int64_t t0, dt;

    cursor_at(q, 200, 400);
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 1500);
    dump_send(q, r->file);
    settle(q);
    g_free(hmp(r->mon, "qom-set /machine/peripheral/gr2 x-test-tap true"));
    t0 = g_get_monotonic_time();
    qtest_clock_step(q, 100000000);
    dt = g_get_monotonic_time() - t0;
    hmp_set_u32(r->mon, "x-test-compose-delay-ms", 0);
    dump_wait(q);
    g_assert_cmpint(dt, >, 500000);
    g_assert_cmphex(dump_pixel(r->file, 200, 400), ==, CURSOR_RGB);
    rig_free(r);
}

/* One retrace per step with a request standing; true if a frame came. */
static bool shm_retraces(QTestState *q, Viewer *v, uint64_t *seen, unsigned n,
                         unsigned x, unsigned y, uint32_t *px)
{
    bool got = false;

    for (unsigned i = 0; i < n; i++) {
        VFrame f;

        v_request(v, 0, DSHM_REQ_FRAME, *seen, 0, 0);
        qtest_clock_step(q, 17000000);
        if (v_frame(v, &f, 50)) {
            *seen = f.serial;
            *px = v_px(v, &f, x, y);
            v_release(v, &f);
            got = true;
        }
    }
    return got;
}

/* A draw reaches a shared-memory viewer unasked; a still screen sends none. */
static void test_shm_viewer_sees_draw(void)
{
    g_autofree char *sock = g_build_filename(tmpdir, "gr2-shm.sock", NULL);
    g_autofree char *args = g_strdup_printf("-device display-shm,path=%s",
                                            sock);
    Gr2Rig *r = rig_new(args);
    Viewer *v = v_open(sock, (VOpts) { .credit = 1 });
    uint64_t seen, frames;
    uint32_t px = 0;
    VFrame f;

    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 200, 300), ==, CURSOR_RGB);
    seen = f.serial;
    v_release(v, &f);

    /* The setup's last stores may mark the picture once more. */
    shm_retraces(r->q, v, &seen, 10, 0, 0, &px);
    frames = hmp_u64(r->mon, "x-test-cpu-frames");
    g_assert_false(shm_retraces(r->q, v, &seen, 30, 0, 0, &px));
    g_assert_cmpuint(hmp_u64(r->mon, "x-test-cpu-frames"), ==, frames);

    for (unsigned i = 0; i < 3; i++) {
        unsigned x = 400 + 100 * i;

        cursor_at(r->q, x, 600);
        settle(r->q);
        g_assert_true(shm_retraces(r->q, v, &seen, 10, x, 600, &px));
        g_assert_cmphex(px, ==, CURSOR_RGB);
    }
    v_close(v);
    rig_free(r);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "gr2.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("-device sgi-gr2,product=xz", "");
    QTestState *to = start("-device sgi-gr2,product=xz", "-incoming defer");

    run(from);
    wr(from, NUMGE, 2);
    wr(from, FIFO_FULL, 40);
    wr(from, SHRAM + 0x100, 0x600df00d);
    wr(from, UCODE_READY, 1);
    ucode_start(from, 0);
    wait_status(from, FIN2_BIT, true);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    g_assert_cmpuint(rd(to, NUMGE), ==, 2);
    g_assert_cmpuint(rd(to, FIFO_FULL), ==, 40);
    g_assert_cmphex(rd(to, SHRAM + 0x100), ==, 0x600df00d);
    g_assert_cmpuint(rd(to, UCODE_READY), ==, 1);
    g_assert_cmphex(rd(to, STATUS) & FIN2_BIT, ==, FIN2_BIT);
    g_assert_cmphex(rd(to, PROBE_WORD), ==, 0xdeadbeef);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

/* The saved state holds no FIFO count: queued words do not cross. */
static void test_migration_fifo(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "gr2-fifo.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_autofree char *cmd = g_strdup_printf(
        "-M indigo -bios %s -S -display none -device sgi-gr2", prom);
    g_autofree char *cmd_to = g_strdup_printf("%s -incoming defer", cmd);
    QTestState *from = qtest_init(cmd);
    QTestState *to = qtest_init(cmd_to);

    run(from);
    qtest_clock_timers(from, true);
    qtest_irq_intercept_out_named(from, "/machine/int2", "sysbus-irq");
    qtest_irq_intercept_out_named(to, "/machine/int2", "sysbus-irq");
    qtest_writeb(from, INT2_MASK0, 0x01);
    wr(from, FIFO_FULL, 40);
    for (int i = 0; i < 41; i++) {
        wr(from, COLOR, 0);
    }
    g_assert_cmpuint(fifo_count(from), ==, 41);
    g_assert_cmpuint(line0(from), ==, 1);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    /* The words are gone, the threshold is not, and the line is unmasked. */
    g_assert_cmpuint(qtest_readb(to, INT2_MASK0), ==, 0x01);
    g_assert_cmpuint(rd(to, FIFO_FULL), ==, 40);
    g_assert_cmpuint(fifo_count(to), ==, 0);
    g_assert_cmpuint(line0(to), ==, 0);
    for (int i = 0; i < 40; i++) {
        wr(to, COLOR, 0);
    }
    g_assert_cmpuint(fifo_count(to), ==, 40);
    g_assert_cmpuint(line0(to), ==, 1);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree uint8_t *image3 = g_malloc0(PROM_SIZE_R3000);
    g_autofree char *prom = NULL;
    g_autofree char *prom3 = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-gr2-XXXXXX", NULL);
    prom = g_build_filename(tmpdir, "prom.bin", NULL);
    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    prom3 = g_build_filename(tmpdir, "prom-r3000.bin", NULL);
    g_assert_true(g_file_set_contents(prom3, (char *)image3, PROM_SIZE_R3000,
                                      NULL));
    qtest_add_func("/sgi-gr2/probe", test_probe);
    qtest_add_func("/sgi-gr2/monitor-ports", test_monitor_ports);
    qtest_add_func("/sgi-gr2/status-and-finish-flags",
                   test_status_and_finish_flags);
    qtest_add_func("/sgi-gr2/hq2-init-stores", test_hq2_init_stores);
    qtest_add_func("/sgi-gr2/text-port-setup", test_text_port_setup);
    qtest_add_func("/sgi-gr2/ucode-start", test_ucode_start);
    qtest_add_func("/sgi-gr2/widths", test_widths);
    qtest_add_func("/sgi-gr2/window-and-option-slots",
                   test_window_and_option_slots);
    qtest_add_func("/sgi-gr2/gio-interrupts", test_gio_interrupts);
    qtest_add_func("/sgi-gr2/fifo-line", test_fifo_line);
    qtest_add_func("/sgi-gr2/fifo-line-timer", test_fifo_line_timer);
    qtest_add_func("/sgi-gr2/fifo-line-timer-shared-cpu",
                   test_fifo_line_timer_shared_cpu);
    qtest_add_func("/sgi-gr2/retrace-period", test_retrace_period);
    qtest_add_func("/sgi-gr2/retrace-status", test_retrace_status);
    qtest_add_func("/sgi-gr2/graphics-reset", test_graphics_reset);
    qtest_add_func("/sgi-gr2/context-dma", test_context_dma);
    qtest_add_func("/sgi-gr2/dma-refusals", test_dma_refusals);
    qtest_add_func("/sgi-gr2/dma-empty-port", test_dma_empty_port);
    qtest_add_func("/sgi-gr2/dma-read-waits", test_dma_read_waits);
    qtest_add_func("/sgi-gr2/context-dma-pic1", test_context_dma_pic1);
    qtest_add_func("/sgi-gr2/dma-read-waits-pic1", test_dma_read_waits_pic1);
    qtest_add_func("/sgi-gr2/pixel-transfer-pic1", test_pixel_transfer_pic1);
    qtest_add_func("/sgi-gr2/screendump-size", test_screendump_size);
    qtest_add_func("/sgi-gr2/slots", test_slots);
    qtest_add_func("/sgi-gr2/fast-line-list", test_fast_line_list);
    qtest_add_func("/sgi-gr2/draw-behind-compose", test_draw_behind_compose);
    qtest_add_func("/sgi-gr2/slow-compose-holds-nothing",
                   test_slow_compose_holds_nothing);
    qtest_add_func("/sgi-gr2/no-update-skipped", test_no_update_skipped);
    qtest_add_func("/sgi-gr2/compose-at-stop", test_compose_at_stop);
    qtest_add_func("/sgi-gr2/tap-update-waits", test_tap_update_waits);
    qtest_add_func("/sgi-gr2/shm-viewer-sees-draw", test_shm_viewer_sees_draw);
    qtest_add_func("/sgi-gr2/migration", test_migration);
    qtest_add_func("/sgi-gr2/migration-fifo", test_migration_fifo);
    ret = g_test_run();
    unlink(prom);
    unlink(prom3);
    rmdir(tmpdir);
    return ret;
}
