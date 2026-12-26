/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Cobalt system chip on the x-cobalt-test machine.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "hw/core/registerfields.h"
#include "../../hw/i386/sgi/cobalt.h"
#include "../../hw/i386/sgi/cobalt_mc.h"

#define CPU ((uint64_t)COBALT_CPU_PHYS)
#define PB_REVISION (CPU + A_COBALT_CPU_REV)
#define PB_CONTROL (CPU + A_COBALT_CPU_CTRL)
#define PB_RESET (CPU + A_COBALT_CPU_RESET)
#define PB_STATUS (CPU + A_COBALT_CPU_STAT)
#define PB_RELOAD (CPU + A_COBALT_CPU_TIMEVAL)
#define PB_COUNT (CPU + A_COBALT_CPU_TIMECUR)
#define PB_CACHEOP (CPU + A_COBALT_CPU_CACHEOP_CTL)
#define PB_CACHEOP_ADDR (CPU + A_COBALT_CPU_CACHEOP_ADDR)
#define PB_CACHEOP_BUSY (CPU + A_COBALT_CPU_CACHEOP_BUSY)
#define CTL_RUN R_COBALT_CPU_CTRL_TIMER_RUN_MASK
#define CTL_MASK R_COBALT_CPU_CTRL_TIMER_MASK_MASK
#define STATUS_TIMER R_COBALT_CPU_STAT_TIMER_INTR_MASK
#define MC 0xc6000000ULL
#define MC_ECC (MC + A_COBALT_MC_ECC_CONTROL)
#define MC_PERIOD (MC + A_COBALT_MC_DELAY_PERIOD)
#define MC_COUNTER (MC + A_COBALT_MC_DELAY_COUNTER)
#define MC_ERROR (MC + A_COBALT_MC_ERROR_STATUS)
#define MC_ADDRESS (MC + A_COBALT_MC_ERROR_ADDRESS)
#define MC_SYNDROME (MC + A_COBALT_MC_ERROR_SYNDROME)
#define MC_SPEED (MC + A_COBALT_MC_DIMM_SPEED_CHECK)
#define BANK(i) (MC + A_COBALT_MC_BANK + COBALT_MC_BANK_STRIDE * (i))
#define IC ((uint64_t)COBALT_APIC_PHYS)
#define IC_ID (IC + A_COBALT_APIC_ID)
#define LO(n) (IC + A_COBALT_APIC_LO + COBALT_APIC_LO_STRIDE * (n))
#define HI(n) (IC + A_COBALT_APIC_HI + COBALT_APIC_HI_STRIDE * (n))
#define MASKED R_COBALT_APIC_LO_MASK_MASK
#define LEVEL R_COBALT_APIC_LO_LEVEL_MASK
#define LOGICAL R_COBALT_APIC_LO_DEST_MODE_MASK
#define ID_ENABLE R_COBALT_APIC_ID_ENABLE_MASK
#define ID_FIELD R_COBALT_APIC_ID_ID_MASK
#define COBALT "/machine/cobalt"
/* The model's least time between two messages of one line. */
#define RISE_SPACING_NS 50000

static char *tmp_dir;
static char *log_path;
static unsigned serial;
static unsigned log_seen;

static QTestState *start(const char *args)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    log_seen = 0;
    return qtest_initf("-machine x-cobalt-test -d unimp,guest_errors -D %s "
                       "%s", log_path, args);
}

/* The bytes of the interrupt request register of one local APIC. */
static char *irr(QTestState *qts, unsigned apic)
{
    g_autofree char *out = qtest_hmp(qts, "info lapic %u", apic);
    char *line = strstr(out, "IRR\t");
    char *end;

    g_assert_nonnull(line);
    end = strchr(line, '\n');
    g_assert_nonnull(end);
    return g_strstrip(g_strndup(line + 4, end - line - 4));
}

static void assert_irr(QTestState *qts, unsigned apic, const char *expect)
{
    g_autofree char *got = irr(qts, apic);

    g_assert_cmpstr(got, ==, expect);
}

static void line(QTestState *qts, unsigned n, int level)
{
    qtest_set_irq_in(qts, COBALT, "unnamed-gpio-in", n, level);
}

static void enable(QTestState *qts)
{
    qtest_writel(qts, IC_ID, ID_ENABLE);
}

/* Start a line the way a kernel does: level and vector, destination 0. */
static void start_line(QTestState *qts, unsigned n, unsigned vector)
{
    qtest_writel(qts, LO(n), LEVEL | vector);
    qtest_writel(qts, HI(n), 0);
}

static unsigned log_count(void)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(log_path, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, "sgi-cobalt:")); p++) {
            n++;
        }
    }
    return n;
}

/* A refused or unmodelled access is logged, once, and the VM keeps running. */
static void assert_logged(void)
{
    for (unsigned i = 0; i < 100 && log_count() <= log_seen; i++) {
        g_usleep(100000);
    }
    g_assert_cmpuint(log_count(), ==, log_seen + 1);
    log_seen++;
}

static void ic_reset_state(void)
{
    QTestState *qts = start("");

    for (unsigned n = 0; n < COBALT_APIC_LO_COUNT; n++) {
        g_assert_cmphex(qtest_readl(qts, LO(n)), ==, MASKED);
        g_assert_cmphex(qtest_readl(qts, HI(n)), ==, 0);
    }
    g_assert_cmphex(qtest_readl(qts, IC_ID), ==, 0);
    qtest_quit(qts);
}

static void ic_entry_words(void)
{
    QTestState *qts = start("");

    /* Vector, mode, destination mode, level and mask are kept. */
    qtest_writel(qts, LO(5), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, LO(5)), ==, 0x18fff);
    qtest_writel(qts, LO(5), 0x42c00 | 0x2c);
    g_assert_cmphex(qtest_readl(qts, LO(5)), ==, 0x2c | 0x400 | 0x800);
    qtest_writel(qts, HI(5), 0xdeadbeef);
    g_assert_cmphex(qtest_readl(qts, HI(5)), ==, 0xdeadbeef);
    /* The neighbouring entries are untouched. */
    g_assert_cmphex(qtest_readl(qts, LO(4)), ==, MASKED);
    g_assert_cmphex(qtest_readl(qts, LO(6)), ==, MASKED);
    qtest_quit(qts);
}

/* The firmware's order: low word, high word, then the high word read back. */
static void ic_programming_order(void)
{
    QTestState *qts = start("-smp 2");

    enable(qts);
    qtest_writel(qts, LO(7), MASKED);
    line(qts, 7, 1);
    qtest_writel(qts, LO(7), LEVEL | 0x70);
    assert_irr(qts, 0, "112(level)");
    qtest_writel(qts, HI(7), 0);
    g_assert_cmphex(qtest_readl(qts, HI(7)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, LO(7)), ==, LEVEL | 0x70);
    /* A move to another destination takes effect on the next rise. */
    line(qts, 7, 0);
    qtest_writel(qts, HI(7), 1 << 24);
    g_assert_cmphex(qtest_readl(qts, HI(7)), ==, 1 << 24);
    /* The firmware also tests a byte of the high word. */
    qtest_writel(qts, HI(7), 0x04030201);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readb(qts, HI(7) + i), ==, i + 1);
    }
    qtest_writel(qts, HI(7), 1 << 24);
    assert_irr(qts, 1, "(none)");
    qtest_clock_step(qts, RISE_SPACING_NS);
    line(qts, 7, 1);
    assert_irr(qts, 1, "112(level)");
    qtest_quit(qts);
}

static void ic_identification(void)
{
    QTestState *qts = start("");

    qtest_writel(qts, IC_ID, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, IC_ID), ==, ID_ENABLE | ID_FIELD);
    qtest_writel(qts, IC_ID, 0x04000000 | ID_ENABLE);
    g_assert_cmphex(qtest_readl(qts, IC_ID), ==, 0x04000100);
    qtest_writel(qts, IC_ID, 0x04000000);
    g_assert_cmphex(qtest_readl(qts, IC_ID), ==, 0x04000000);
    qtest_quit(qts);
}

static void ic_delivery(void)
{
    static const unsigned lines[] = { 0, 12, 17, COBALT_APIC_CPU,
        COBALT_APIC_NMI };
    QTestState *qts = start("");

    enable(qts);
    for (unsigned i = 0; i < G_N_ELEMENTS(lines); i++) {
        unsigned vector = 0x30 + i;
        g_autofree char *want = g_strdup_printf("%u(level)", vector);

        start_line(qts, lines[i], vector);
        assert_irr(qts, 0, "(none)");
        line(qts, lines[i], 1);
        assert_irr(qts, 0, want);
        line(qts, lines[i], 0);
        qtest_system_reset(qts);
        enable(qts);
    }
    qtest_quit(qts);
}

static void ic_mask(void)
{
    QTestState *qts = start("");

    enable(qts);
    qtest_writel(qts, LO(12), MASKED | LEVEL | 0x30);
    line(qts, 12, 1);
    assert_irr(qts, 0, "(none)");
    /* A masked line whose source is still asserted delivers when unmasked. */
    qtest_writel(qts, LO(12), LEVEL | 0x30);
    assert_irr(qts, 0, "48(level)");
    /* Mask, restart with another vector, and it delivers again. */
    qtest_writel(qts, LO(12), MASKED);
    qtest_clock_step(qts, RISE_SPACING_NS);
    qtest_writel(qts, LO(12), LEVEL | 0x31);
    assert_irr(qts, 0, "48(level) 49(level)");
    qtest_quit(qts);
}

static void ic_no_in_service_state(void)
{
    QTestState *qts = start("");

    enable(qts);
    start_line(qts, 3, 0x40);
    line(qts, 3, 1);
    assert_irr(qts, 0, "64(level)");
    /* A rewrite while the line is on is not a new rise. */
    qtest_writel(qts, LO(3), LEVEL | 0x41);
    assert_irr(qts, 0, "64(level)");
    /* A fall and a rise is, once the spacing has passed. */
    line(qts, 3, 0);
    line(qts, 3, 1);
    qtest_clock_step(qts, RISE_SPACING_NS);
    assert_irr(qts, 0, "64(level) 65(level)");
    qtest_quit(qts);
}

/* A polled 8259 drops its output and raises it again while the line is up. */
static void ic_repeat_rise_held(void)
{
    QTestState *qts = start("");

    enable(qts);
    start_line(qts, 12, 0x30);
    line(qts, 12, 1);
    assert_irr(qts, 0, "48(level)");
    /* A new vector each time shows how many messages leave. */
    for (unsigned v = 0x31; v <= 0x33; v++) {
        qtest_writel(qts, LO(12), LEVEL | v);
        line(qts, 12, 0);
        line(qts, 12, 1);
    }
    assert_irr(qts, 0, "48(level)");
    /* Another line's lower vector, queued meanwhile, is not overtaken. */
    start_line(qts, 14, 0x2f);
    line(qts, 14, 1);
    assert_irr(qts, 0, "47(level) 48(level)");
    qtest_clock_step(qts, RISE_SPACING_NS - 1);
    assert_irr(qts, 0, "47(level) 48(level)");
    /* The three rises send one message, with the vector then written. */
    qtest_clock_step(qts, 1);
    assert_irr(qts, 0, "47(level) 48(level) 51(level)");
    qtest_clock_step(qts, 10 * RISE_SPACING_NS);
    assert_irr(qts, 0, "47(level) 48(level) 51(level)");
    /* After a quiet spacing the next rise leaves at once. */
    qtest_writel(qts, LO(12), LEVEL | 0x34);
    line(qts, 12, 0);
    line(qts, 12, 1);
    assert_irr(qts, 0, "47(level) 48(level) 51(level) 52(level)");
    qtest_quit(qts);
}

/* The spacing is per line, and a rise that ends before it passes is lost. */
static void ic_repeat_rise_ends(void)
{
    QTestState *qts = start("");

    enable(qts);
    start_line(qts, 12, 0x30);
    start_line(qts, 13, 0x40);
    line(qts, 12, 1);
    line(qts, 12, 0);
    line(qts, 12, 1);
    line(qts, 13, 1);
    assert_irr(qts, 0, "48(level) 64(level)");
    qtest_writel(qts, LO(12), LEVEL | 0x31);
    line(qts, 12, 0);
    qtest_clock_step(qts, 10 * RISE_SPACING_NS);
    assert_irr(qts, 0, "48(level) 64(level)");
    qtest_quit(qts);
}

/* Each held line leaves at its own time, not the later line's. */
static void ic_repeat_rise_two_lines(void)
{
    QTestState *qts = start("");

    enable(qts);
    start_line(qts, 12, 0x30);
    start_line(qts, 14, 0x40);
    line(qts, 12, 1);
    qtest_clock_step(qts, 20000);
    line(qts, 14, 1);
    qtest_clock_step(qts, 5000);
    qtest_writel(qts, LO(12), LEVEL | 0x31);
    qtest_writel(qts, LO(14), LEVEL | 0x41);
    line(qts, 12, 0);
    line(qts, 12, 1);
    line(qts, 14, 0);
    line(qts, 14, 1);
    assert_irr(qts, 0, "48(level) 64(level)");
    /* Line 12 is due 50 us after its message, line 14 20 us later. */
    qtest_clock_step(qts, RISE_SPACING_NS - 25000 - 1);
    assert_irr(qts, 0, "48(level) 64(level)");
    qtest_clock_step(qts, 1);
    assert_irr(qts, 0, "48(level) 49(level) 64(level)");
    qtest_clock_step(qts, 20000 - 1);
    assert_irr(qts, 0, "48(level) 49(level) 64(level)");
    qtest_clock_step(qts, 1);
    assert_irr(qts, 0, "48(level) 49(level) 64(level) 65(level)");
    qtest_quit(qts);
}

static void ic_enable_bit(void)
{
    QTestState *qts = start("");

    start_line(qts, 8, 0x50);
    line(qts, 8, 1);
    assert_irr(qts, 0, "(none)");
    enable(qts);
    assert_irr(qts, 0, "80(level)");
    qtest_quit(qts);
}

static void ic_destination(void)
{
    QTestState *qts = start("-smp 2");

    enable(qts);
    /* Destination 0 is the boot processor, physical or not. */
    start_line(qts, 1, 0x60);
    line(qts, 1, 1);
    assert_irr(qts, 0, "96(level)");
    assert_irr(qts, 1, "(none)");
    line(qts, 1, 0);
    qtest_writel(qts, LO(1), LEVEL | LOGICAL | 0x61);
    qtest_clock_step(qts, RISE_SPACING_NS);
    line(qts, 1, 1);
    assert_irr(qts, 0, "96(level) 97(level)");
    assert_irr(qts, 1, "(none)");
    line(qts, 1, 0);
    /* Destination 1 in physical mode is the processor with that APIC id. */
    qtest_writel(qts, LO(2), LEVEL | 0x62);
    qtest_writel(qts, HI(2), 1 << 24);
    line(qts, 2, 1);
    assert_irr(qts, 0, "96(level) 97(level)");
    assert_irr(qts, 1, "98(level)");
    /* Logical mode matches the logical id, which is 0 at reset: nobody. */
    qtest_writel(qts, LO(4), LEVEL | LOGICAL | 0x64);
    qtest_writel(qts, HI(4), 1 << 24);
    line(qts, 4, 1);
    assert_irr(qts, 0, "96(level) 97(level)");
    assert_irr(qts, 1, "98(level)");
    qtest_quit(qts);
}

static void ic_reset(void)
{
    QTestState *qts = start("");

    enable(qts);
    start_line(qts, 12, 0x30);
    line(qts, 12, 1);
    assert_irr(qts, 0, "48(level)");
    qtest_writel(qts, HI(12), 0x01000000);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, LO(12)), ==, MASKED);
    g_assert_cmphex(qtest_readl(qts, HI(12)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, IC_ID), ==, 0);
    /* The wire stays asserted, but the reset controller is disabled. */
    assert_irr(qts, 0, "(none)");
    enable(qts);
    qtest_writel(qts, LO(12), LEVEL | 0x31);
    assert_irr(qts, 0, "49(level)");
    qtest_quit(qts);
}

static void ic_unmodelled(void)
{
    QTestState *qts = start("");

    /* Only whole 32-bit words are modelled. */
    g_assert_cmphex(qtest_readb(qts, IC_ID), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readw(qts, HI(1)), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readb(qts, LO(1)), ==, 0);
    assert_logged();
    qtest_writeb(qts, LO(1), 0x30);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, LO(1)), ==, MASKED);
    g_assert_cmphex(qtest_readq(qts, LO(1)), ==, 0);
    assert_logged();
    /* The words between entries, and the entries after the last. */
    g_assert_cmphex(qtest_readl(qts, LO(0) + 8), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, LO(COBALT_APIC_LO_COUNT)), ==, 0);
    assert_logged();
    qtest_writel(qts, LO(COBALT_APIC_LO_COUNT), 0xffffffff);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, IC_ID - 4), ==, 0);
    assert_logged();
    qtest_quit(qts);
}

static void cpu_block_registers(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readl(qts, PB_REVISION), ==, 0xa4);
    g_assert_cmphex(qtest_readl(qts, PB_CONTROL), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_RESET), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_RELOAD), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_COUNT), ==, 0);

    /* Control keeps every bit; none of these runs the timer. */
    qtest_writel(qts, PB_CONTROL, 0xfffffffb);
    g_assert_cmphex(qtest_readl(qts, PB_CONTROL), ==, 0xfffffffb);
    qtest_writel(qts, PB_CONTROL, 0);
    qtest_writel(qts, PB_RELOAD, 1000000);
    g_assert_cmphex(qtest_readl(qts, PB_RELOAD), ==, 1000000);
    /* The self-test stores 3, then 1; the model keeps them and carries on. */
    qtest_writel(qts, LO(5), 0x2c);
    qtest_writel(qts, PB_RESET, 3);
    g_assert_cmphex(qtest_readl(qts, PB_RESET), ==, 3);
    qtest_writel(qts, PB_RESET, 1);
    g_assert_cmphex(qtest_readl(qts, PB_RESET), ==, 1);
    g_assert_cmphex(qtest_readl(qts, LO(5)), ==, 0x2c);
    g_assert_cmphex(qtest_readl(qts, PB_RELOAD), ==, 1000000);
    g_assert_cmphex(qtest_readl(qts, PB_REVISION), ==, 0xa4);

    /* Revision and the current count are read only. */
    qtest_writel(qts, PB_REVISION, 0);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, PB_REVISION), ==, 0xa4);
    qtest_writel(qts, PB_COUNT, 5);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, PB_COUNT), ==, 0);
    /* Other offsets and widths are not modelled. */
    g_assert_cmphex(qtest_readl(qts, CPU + 0x28), ==, 0);
    assert_logged();
    qtest_writel(qts, CPU, 1);
    assert_logged();
    g_assert_cmphex(qtest_readq(qts, PB_REVISION), ==, 0);
    assert_logged();
    qtest_quit(qts);
}

/* The PROM reads the revision as a byte, and the HAL as a word. */
static void revision_narrow_reads(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readb(qts, PB_REVISION), ==, 0xa4);
    g_assert_cmphex(qtest_readb(qts, PB_REVISION + 1), ==, 0);
    g_assert_cmphex(qtest_readb(qts, PB_REVISION + 3), ==, 0);
    g_assert_cmphex(qtest_readw(qts, PB_REVISION), ==, 0xa4);
    g_assert_cmphex(qtest_readw(qts, PB_REVISION + 2), ==, 0);
    qtest_quit(qts);
}

/* The HAL's cache flush: wait for bit 16, write the address, then the count. */
static void cache_operation(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readl(qts, PB_CACHEOP) &
                    R_COBALT_CPU_CACHEOP_CTL_START_MASK, ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_CACHEOP_BUSY) &
                    R_COBALT_CPU_CACHEOP_BUSY_BUSY_MASK, ==, 0);
    qtest_writel(qts, PB_CACHEOP_ADDR, 0x123460);
    qtest_writel(qts, PB_CACHEOP, R_COBALT_CPU_CACHEOP_CTL_START_MASK |
                 R_COBALT_CPU_CACHEOP_CTL_INVALIDATE_MASK | 0x80);
    g_assert_cmphex(qtest_readl(qts, PB_CACHEOP_ADDR), ==, 0x123460);
    g_assert_cmphex(qtest_readl(qts, PB_CACHEOP), ==, 0x40080);
    g_assert_cmphex(qtest_readl(qts, PB_CACHEOP_BUSY), ==, 0);
    qtest_writel(qts, PB_CACHEOP_BUSY, R_COBALT_CPU_CACHEOP_BUSY_BUSY_MASK);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, PB_CACHEOP_BUSY), ==, 0);
    qtest_quit(qts);
}

static void timer_count(void)
{
    QTestState *qts = start("");

    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 1000);
    /* Down at 100 MHz: one count per 10 ns of guest time. */
    qtest_clock_step(qts, 10);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 999);
    qtest_clock_step(qts, 4990);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 500);
    /* Stopped, it holds. */
    qtest_writel(qts, PB_CONTROL, CTL_MASK);
    qtest_clock_step(qts, 2000);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 500);
    /* Started again, it loads the reload value. */
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 1000);
    qtest_quit(qts);
}

/* The HAL's calibration: all ones into a running timer, read a second on. */
static void timer_restart_on_write(void)
{
    QTestState *qts = start("");

    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    qtest_clock_step(qts, 12345);
    qtest_writel(qts, PB_RELOAD, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PB_COUNT), ==, 0xffffffff);
    qtest_clock_step(qts, 1000000000);
    g_assert_cmphex(qtest_readl(qts, PB_COUNT), ==,
                    0xffffffff - COBALT_TIME_HZ);
    /* A write mid-count restarts it, and the period is the new value. */
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_clock_step(qts, 5000);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 500);
    qtest_clock_step(qts, 5000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 1000);
    qtest_quit(qts);
}

static void timer_pending(void)
{
    QTestState *qts = start("");

    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    qtest_clock_step(qts, 9999);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    /* A write of 1 changes nothing, a write of 0 clears it. */
    qtest_writel(qts, PB_STATUS, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, PB_STATUS, 0xfffffffd);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    /* It never clears itself, and it reloads and expires again. */
    qtest_clock_step(qts, 9999);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, PB_STATUS, 0);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);
}

static void timer_interrupt(void)
{
    QTestState *qts = start("");

    enable(qts);
    start_line(qts, COBALT_APIC_CPU, 0x20);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    /* The timer mask bit holds the line low; the pending bit still sets. */
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    assert_irr(qts, 0, "(none)");
    qtest_writel(qts, PB_CONTROL, CTL_RUN);
    assert_irr(qts, 0, "32(level)");
    /* Delivery leaves the status bit for a handler or a poll to see. */
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, LO(COBALT_APIC_CPU), LEVEL | 0x21);
    assert_irr(qts, 0, "32(level)");
    qtest_clock_step(qts, 10000);
    assert_irr(qts, 0, "32(level) 33(level)");
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    /* Masked at the controller, it stays pending without piling up. */
    qtest_writel(qts, LO(COBALT_APIC_CPU), MASKED);
    qtest_clock_step(qts, 30000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, LO(COBALT_APIC_CPU), LEVEL | 0x22);
    assert_irr(qts, 0, "32(level) 33(level) 34(level)");
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    /* A written 0 clears the bit, and a delivered tick is not repeated. */
    qtest_writel(qts, PB_STATUS, 0xfffffffd);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_quit(qts);
}

/* The HAL's tick: read the status, write 0xfffffffd, read it back. */
static void timer_tick_sequence(void)
{
    QTestState *qts = start("");

    enable(qts);
    qtest_writel(qts, LO(COBALT_APIC_CPU), MASKED | LEVEL | 0x30);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, PB_STATUS, 0xfffffffd);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    /* The unmasked controller then sees the next tick. */
    qtest_writel(qts, LO(COBALT_APIC_CPU), LEVEL | 0x30);
    qtest_clock_step(qts, 10000);
    assert_irr(qts, 0, "48(level)");
    qtest_quit(qts);
}

/* A 10 us timer on an unmasked entry, whose callback runs late. */
static void late_timer(QTestState *qts, uint32_t ctl, int64_t late_ns)
{
    enable(qts);
    start_line(qts, COBALT_APIC_CPU, 0x20);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, ctl);
    qtest_clock_timers(qts, false);
    qtest_clock_step(qts, late_ns);
    qtest_clock_timers(qts, true);
}

static void ack(QTestState *qts)
{
    qtest_writel(qts, PB_STATUS, 0xfffffffd);
}

/* A callback five periods late is five ticks, one per acknowledgement. */
static void timer_late_ticks(void)
{
    QTestState *qts = start("-smp 2");

    late_timer(qts, CTL_RUN, 50000);
    assert_irr(qts, 0, "32(level)");
    /* An acknowledgement that finds a period owed raises the line again. */
    assert_irr(qts, 1, "(none)");
    qtest_writel(qts, HI(COBALT_APIC_CPU), 1 << 24);
    ack(qts);
    assert_irr(qts, 1, "32(level)");
    for (int i = 0; i < 3; i++) {
        g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
        ack(qts);
    }
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    ack(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    /* The count is spent: the next tick is the next period. */
    qtest_clock_step(qts, 5000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_clock_step(qts, 5000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_quit(qts);
}

/* An on-time expiry while ticks are owed leaves them owed. */
static void timer_late_ticks_kept(void)
{
    QTestState *qts = start("");

    late_timer(qts, CTL_RUN, 50000);
    qtest_clock_step(qts, 10000);
    for (int i = 0; i < 5; i++) {
        g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
        ack(qts);
    }
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);
}

/* A stall of 100000 periods owes 10000 ticks beyond the first, no more. */
static void timer_late_ticks_cap(void)
{
    QTestState *qts = start("");

    late_timer(qts, CTL_RUN, 1000000000);
    for (int i = 0; i < 10000; i++) {
        g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
        ack(qts);
    }
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    ack(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);
}

/* Nothing is owed to a timer that no processor could take an interrupt from. */
static void timer_late_ticks_masked(void)
{
    QTestState *qts = start("");

    late_timer(qts, CTL_RUN | CTL_MASK, 50000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    ack(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);

    qts = start("");
    qtest_writel(qts, LO(COBALT_APIC_CPU), MASKED | LEVEL | 0x20);
    qtest_writel(qts, IC_ID, ID_ENABLE);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN);
    qtest_clock_timers(qts, false);
    qtest_clock_step(qts, 50000);
    qtest_clock_timers(qts, true);
    ack(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);

    /* The controller is off. */
    qts = start("");
    qtest_writel(qts, LO(COBALT_APIC_CPU), LEVEL | 0x20);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN);
    qtest_clock_timers(qts, false);
    qtest_clock_step(qts, 50000);
    qtest_clock_timers(qts, true);
    ack(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);

    /* Owed while it could be taken, masked before the guest acknowledges. */
    qts = start("");
    late_timer(qts, CTL_RUN, 50000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    ack(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);
}

/* Stopping, restarting and resetting the timer each forget what it owed. */
static void timer_late_ticks_forgotten(void)
{
    for (int how = 0; how < 3; how++) {
        QTestState *qts = start("");

        late_timer(qts, CTL_RUN, 50000);
        if (how == 0) {
            qtest_writel(qts, PB_CONTROL, 0);
        } else if (how == 1) {
            qtest_writel(qts, PB_RELOAD, 1000);
        } else {
            qtest_system_reset(qts);
            enable(qts);
            start_line(qts, COBALT_APIC_CPU, 0x20);
        }
        ack(qts);
        g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
        qtest_quit(qts);
    }
}

static void timer_reset(void)
{
    QTestState *qts = start("");

    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_CONTROL), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_RELOAD), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PB_RESET), ==, 0);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);
}

static void timer_migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    enable(from);
    start_line(from, COBALT_APIC_CPU, 0x20);
    qtest_writel(from, PB_RELOAD, 1000000);
    qtest_writel(from, PB_CONTROL, CTL_RUN);
    /* The qtest clock is not part of the migration stream. */
    qtest_clock_set(to, qtest_clock_step(from, 4000000));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmpuint(qtest_readl(to, PB_COUNT), ==, 600000);
    g_assert_cmphex(qtest_readl(to, PB_CONTROL), ==, CTL_RUN);
    g_assert_cmpuint(qtest_readl(to, PB_RELOAD), ==, 1000000);
    assert_irr(to, 0, "(none)");
    qtest_clock_step(to, 5999990);
    assert_irr(to, 0, "(none)");
    qtest_clock_step(to, 10);
    assert_irr(to, 0, "32(level)");
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

static void timer_late_ticks_migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    late_timer(from, CTL_RUN, 50000);
    qtest_clock_set(to, qtest_clock_step(from, 1));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    for (int i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readl(to, PB_STATUS), ==, STATUS_TIMER);
        ack(to);
    }
    g_assert_cmphex(qtest_readl(to, PB_STATUS), ==, STATUS_TIMER);
    ack(to);
    g_assert_cmphex(qtest_readl(to, PB_STATUS), ==, 0);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

/* A stream that owes more than the cap is held to the cap. */
static void timer_late_ticks_clamped(void)
{
    g_autofree char *path = g_strdup_printf("%s/owed-stream", tmp_dir);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    static const char name[] = "sgi-cobalt/owed";
    g_autofree char *stream = NULL;
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    gsize len;
    uint8_t *field;

    late_timer(from, CTL_RUN, 50000);
    sgi_migrate_stopped(from, uri);
    g_assert_true(g_file_get_contents(path, &stream, &len, NULL));
    /* After the name come the subsection's version and the owed count. */
    field = memmem(stream, len, name, sizeof(name) - 1);
    g_assert_nonnull(field);
    field += sizeof(name) - 1;
    g_assert_cmpuint(ldl_be_p(field), ==, 1);
    g_assert_cmpuint(ldl_be_p(field + 4), ==, 4);
    stl_be_p(field + 4, 20000);
    g_assert_true(g_file_set_contents(path, stream, len, NULL));

    qtest_clock_set(to, qtest_clock_step(from, 1));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_resume(to);
    for (int i = 0; i < 10000; i++) {
        g_assert_cmphex(qtest_readl(to, PB_STATUS), ==, STATUS_TIMER);
        ack(to);
    }
    g_assert_cmphex(qtest_readl(to, PB_STATUS), ==, STATUS_TIMER);
    ack(to);
    g_assert_cmphex(qtest_readl(to, PB_STATUS), ==, 0);
    qtest_quit(from);
    qtest_quit(to);
    unlink(path);
}

static void mc_registers(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readl(qts, MC_ECC), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_ERROR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_ADDRESS), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_SYNDROME), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_PERIOD), ==, 0x00100000);

    /* ECC and error status are plain storage; the model never errs. */
    qtest_writel(qts, MC_ECC, 1);
    g_assert_cmphex(qtest_readl(qts, MC_ECC), ==, 1);
    qtest_writel(qts, MC_ERROR, 0x30001);
    g_assert_cmphex(qtest_readl(qts, MC_ERROR), ==, 0x30001);
    /* Soft ECC is bit 16, hard ECC bit 17 and multiple errors bit 18. */
    qtest_writel(qts, MC_ERROR,
                 R_COBALT_MC_ERROR_STATUS_SOFT_ECC_MASK |
                 R_COBALT_MC_ERROR_STATUS_HARD_ECC_MASK |
                 R_COBALT_MC_ERROR_STATUS_MULTIPLE_MASK);
    g_assert_cmphex(qtest_readl(qts, MC_ERROR), ==, 0x70000);
    qtest_writel(qts, MC_ERROR, 0);
    g_assert_cmphex(qtest_readl(qts, MC_ERROR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_ADDRESS), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_SYNDROME), ==, 0);

    /* The rest are read only. */
    qtest_writel(qts, MC_PERIOD, 1);
    assert_logged();
    qtest_writel(qts, MC_COUNTER, 1);
    assert_logged();
    qtest_writel(qts, MC_ADDRESS, 1);
    assert_logged();
    qtest_writel(qts, MC_SYNDROME, 1);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, MC_PERIOD), ==, 0x00100000);
    g_assert_cmphex(qtest_readl(qts, MC_ADDRESS), ==, 0);

    /* The DIMM speed register passes the PROM's test with bit 16. */
    g_assert_cmphex(qtest_readl(qts, MC_SPEED), ==,
                    R_COBALT_MC_DIMM_SPEED_CHECK_SPEED_OK_MASK);
    /* Other offsets and widths are not modelled. */
    g_assert_cmphex(qtest_readl(qts, MC + 0x20), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, BANK(COBALT_MC_BANK_SLOTS)), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, BANK(0) + 4), ==, 0);
    assert_logged();
    qtest_writel(qts, MC_SPEED, 3);
    assert_logged();
    g_assert_cmphex(qtest_readw(qts, MC_ECC), ==, 0);
    assert_logged();
    qtest_quit(qts);
}

static void mc_counter(void)
{
    QTestState *qts = start("");
    uint32_t first = qtest_readl(qts, MC_COUNTER);

    g_assert_cmpuint(first, <=, 0x00100000);
    g_assert_cmpuint(first, >, 0);
    /* Down at 100 MHz, and back to the period after reaching zero. */
    qtest_clock_step(qts, 10);
    g_assert_cmpuint(qtest_readl(qts, MC_COUNTER), ==, first - 1);
    qtest_clock_step(qts, (int64_t)(first - 1) * 10);
    g_assert_cmpuint(qtest_readl(qts, MC_COUNTER), ==, 0x00100000);
    qtest_clock_step(qts, 10);
    g_assert_cmpuint(qtest_readl(qts, MC_COUNTER), ==, 0x000fffff);
    qtest_quit(qts);
}

/* The self-test compares the counter and half the period as signed words. */
static void mc_counter_signed(void)
{
    QTestState *qts = start("");
    int32_t half = (int32_t)qtest_readl(qts, MC_PERIOD) / 2;
    bool below = false, above_after = false;

    g_assert_cmpint(half, >, 0);
    for (unsigned i = 0; i < 40; i++) {
        int32_t count = (int32_t)qtest_readl(qts, MC_COUNTER);

        g_assert_cmpint(count, >, 0);
        g_assert_cmpint(count, <=, 2 * half);
        below |= count <= half;
        above_after |= below && count >= half;
        qtest_clock_step(qts, 1000000);     /* 1 ms, 10 % of the period */
    }
    /* A wait for at-or-below, then at-or-above, finishes in one period. */
    g_assert_true(above_after);
    qtest_quit(qts);
}

static void mc_banks(void)
{
    static const struct {
        const char *args;
        unsigned populated;
    } sizes[] = {
        { "", 1 }, { "-m 256M", 2 }, { "-m 640M", 5 }, { "-m 2G", 16 },
    };

    for (unsigned s = 0; s < G_N_ELEMENTS(sizes); s++) {
        QTestState *qts = start(sizes[s].args);

        /* Reset presets a bank to 3 while RAM covers its 128 MiB slot. */
        for (unsigned i = 0; i < COBALT_MC_BANK_SLOTS; i++) {
            g_assert_cmphex(qtest_readl(qts, BANK(i)), ==,
                            i < sizes[s].populated ?
                            COBALT_MC_BANK_FULL : COBALT_MC_BANK_ABSENT);
        }
        qtest_quit(qts);
    }
}

static void mc_bank_writes(void)
{
    QTestState *qts = start("");

    /* Software overwrites the presets with its own probe results. */
    qtest_writel(qts, BANK(0), 2);
    qtest_writel(qts, BANK(5), 0xffffffff);
    qtest_writel(qts, BANK(15), 1);
    g_assert_cmphex(qtest_readl(qts, BANK(0)), ==, 2);
    g_assert_cmphex(qtest_readl(qts, BANK(5)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, BANK(15)), ==, 1);
    g_assert_cmphex(qtest_readl(qts, BANK(1)), ==, 0);
    qtest_writel(qts, MC_ECC, 1);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, BANK(0)), ==, 3);
    g_assert_cmphex(qtest_readl(qts, BANK(5)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BANK(15)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MC_ECC), ==, 0);
    qtest_quit(qts);
}

/* Memory the model cannot describe as 128 MiB banks refuses to start. */
static void mc_bad_ram_size(void)
{
    static const char *sizes[] = { "64M", "192M", "2176M" };
    const char *qemu = getenv("QTEST_QEMU_BINARY");

    g_assert_nonnull(qemu);
    for (unsigned i = 0; i < G_N_ELEMENTS(sizes); i++) {
        g_autofree char *cmd = g_strdup_printf("%s -machine x-cobalt-test "
            "-m %s -display none -nodefaults -accel qtest -S", qemu,
            sizes[i]);
        g_autofree char *err = NULL;
        int status;

        g_assert_true(g_spawn_command_line_sync(cmd, NULL, &err, &status,
                                                NULL));
        g_assert_cmpint(status, !=, 0);
        g_assert_nonnull(strstr(err, "ram-size"));
    }
}

static void mc_migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("-m 256M");
    QTestState *to = start("-m 256M -incoming defer");
    uint32_t counter;

    qtest_writel(from, MC_ECC, 1);
    qtest_writel(from, MC_ERROR, 0x20000);
    qtest_writel(from, BANK(1), 2);
    qtest_clock_set(to, qtest_clock_step(from, 123450));
    counter = qtest_readl(from, MC_COUNTER);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(qtest_readl(to, MC_ECC), ==, 1);
    g_assert_cmphex(qtest_readl(to, MC_ERROR), ==, 0x20000);
    g_assert_cmphex(qtest_readl(to, BANK(0)), ==, 3);
    g_assert_cmphex(qtest_readl(to, BANK(1)), ==, 2);
    g_assert_cmphex(qtest_readl(to, BANK(2)), ==, 0);
    g_assert_cmpuint(qtest_readl(to, MC_COUNTER), ==, counter);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

static void ic_migration(const void *data)
{
    unsigned n = GPOINTER_TO_UINT(data);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    qtest_writel(from, IC_ID, 0x04000000 | ID_ENABLE);
    start_line(from, n, 0x30);
    qtest_writel(from, HI(n), 0x00123456);
    line(from, n, 1);
    /* A second rise is held at the save. */
    qtest_writel(from, LO(n), LEVEL | 0x31);
    line(from, n, 0);
    line(from, n, 1);
    qtest_clock_set(to, qtest_clock_step(from, 10000));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(qtest_readl(to, IC_ID), ==, 0x04000100);
    g_assert_cmphex(qtest_readl(to, LO(n)), ==, LEVEL | 0x31);
    g_assert_cmphex(qtest_readl(to, HI(n)), ==, 0x00123456);
    /* The held rise leaves from the saved timer, with no register write. */
    assert_irr(to, 0, "48(level)");
    qtest_clock_step(to, RISE_SPACING_NS - 10000);
    assert_irr(to, 0, "48(level) 49(level)");
    qtest_writel(to, LO(n), LEVEL | 0x32);
    line(to, n, 0);
    line(to, n, 1);
    assert_irr(to, 0, "48(level) 49(level)");
    qtest_clock_step(to, RISE_SPACING_NS);
    assert_irr(to, 0, "48(level) 49(level) 50(level)");
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

/* A line on and delivered at the save is not delivered again by a rewrite. */
static void ic_migration_delivered(const void *data)
{
    unsigned n = GPOINTER_TO_UINT(data);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    enable(from);
    start_line(from, n, 0x30);
    line(from, n, 1);
    qtest_clock_set(to, qtest_clock_step(from, 10 * RISE_SPACING_NS));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    assert_irr(to, 0, "48(level)");
    qtest_writel(to, LO(n), LEVEL | 0x31);
    qtest_clock_step(to, 10 * RISE_SPACING_NS);
    assert_irr(to, 0, "48(level)");
    line(to, n, 0);
    line(to, n, 1);
    assert_irr(to, 0, "48(level) 49(level)");
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-cobalt-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-cobalt/cpu/revision-narrow-reads",
                   revision_narrow_reads);
    qtest_add_func("/sgi-cobalt/cpu/cache-operation", cache_operation);
    qtest_add_func("/sgi-cobalt/mc/counter-signed", mc_counter_signed);
    qtest_add_func("/sgi-cobalt/ic/reset-state", ic_reset_state);
    qtest_add_func("/sgi-cobalt/ic/entry-words", ic_entry_words);
    qtest_add_func("/sgi-cobalt/ic/programming-order", ic_programming_order);
    qtest_add_func("/sgi-cobalt/ic/identification", ic_identification);
    qtest_add_func("/sgi-cobalt/ic/delivery", ic_delivery);
    qtest_add_func("/sgi-cobalt/ic/mask", ic_mask);
    qtest_add_func("/sgi-cobalt/ic/no-in-service-state",
                   ic_no_in_service_state);
    qtest_add_func("/sgi-cobalt/ic/repeat-rise-held", ic_repeat_rise_held);
    qtest_add_func("/sgi-cobalt/ic/repeat-rise-ends", ic_repeat_rise_ends);
    qtest_add_func("/sgi-cobalt/ic/repeat-rise-two-lines",
                   ic_repeat_rise_two_lines);
    qtest_add_func("/sgi-cobalt/ic/enable-bit", ic_enable_bit);
    qtest_add_func("/sgi-cobalt/ic/destination", ic_destination);
    qtest_add_func("/sgi-cobalt/ic/reset", ic_reset);
    qtest_add_func("/sgi-cobalt/ic/unmodelled", ic_unmodelled);
    qtest_add_data_func("/sgi-cobalt/ic/migration", GUINT_TO_POINTER(12),
                        ic_migration);
    qtest_add_data_func("/sgi-cobalt/ic/migration-delivered",
                        GUINT_TO_POINTER(12), ic_migration_delivered);
    /* The engine's entry has its own state, saved in the same fields. */
    qtest_add_data_func("/sgi-cobalt/ic/migration-engine-line",
                        GUINT_TO_POINTER(25), ic_migration);
    qtest_add_data_func("/sgi-cobalt/ic/migration-delivered-engine-line",
                        GUINT_TO_POINTER(25), ic_migration_delivered);
    qtest_add_func("/sgi-cobalt/mc/registers", mc_registers);
    qtest_add_func("/sgi-cobalt/mc/counter", mc_counter);
    qtest_add_func("/sgi-cobalt/mc/banks", mc_banks);
    qtest_add_func("/sgi-cobalt/mc/bank-writes", mc_bank_writes);
    qtest_add_func("/sgi-cobalt/mc/bad-ram-size", mc_bad_ram_size);
    qtest_add_func("/sgi-cobalt/mc/migration", mc_migration);
    qtest_add_func("/sgi-cobalt/cpu/registers", cpu_block_registers);
    qtest_add_func("/sgi-cobalt/cpu/timer-count", timer_count);
    qtest_add_func("/sgi-cobalt/cpu/timer-restart-on-write",
                   timer_restart_on_write);
    qtest_add_func("/sgi-cobalt/cpu/timer-pending", timer_pending);
    qtest_add_func("/sgi-cobalt/cpu/timer-interrupt", timer_interrupt);
    qtest_add_func("/sgi-cobalt/cpu/timer-tick-sequence", timer_tick_sequence);
    qtest_add_func("/sgi-cobalt/cpu/timer-reset", timer_reset);
    qtest_add_func("/sgi-cobalt/cpu/timer-migration", timer_migration);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks", timer_late_ticks);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks-kept",
                   timer_late_ticks_kept);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks-cap",
                   timer_late_ticks_cap);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks-masked",
                   timer_late_ticks_masked);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks-forgotten",
                   timer_late_ticks_forgotten);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks-migration",
                   timer_late_ticks_migration);
    qtest_add_func("/sgi-cobalt/cpu/timer-late-ticks-clamped",
                   timer_late_ticks_clamped);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
