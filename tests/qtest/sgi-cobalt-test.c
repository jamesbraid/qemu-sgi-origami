/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Cobalt system chip on the x-cobalt-test machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-migrate.h"

#define CPU 0xc2000000ULL
#define PB_REVISION (CPU + 0x08)
#define PB_CONTROL (CPU + 0x10)
#define PB_RESET (CPU + 0x18)
#define PB_STATUS (CPU + 0x20)
#define PB_RELOAD (CPU + 0x30)
#define PB_COUNT (CPU + 0x38)
#define CTL_RUN 0x4
#define CTL_MASK 0x8
#define STATUS_TIMER 0x2
#define IC 0xc4000000ULL
#define IC_ID (IC + 0xffc)
#define LO(n) (IC + 0x10 * (n))
#define HI(n) (LO(n) + 4)
#define MASKED 0x10000
#define LEVEL 0x8000
#define LOGICAL 0x800
#define ID_ENABLE 0x100
#define ID_FIELD 0x0f000000
#define COBALT "/machine/cobalt"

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

    for (unsigned n = 0; n < 30; n++) {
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
    static const unsigned lines[] = { 0, 12, 17, 28, 29 };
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
    /* A fall and a rise is. */
    line(qts, 3, 0);
    line(qts, 3, 1);
    assert_irr(qts, 0, "64(level) 65(level)");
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
    g_assert_cmphex(qtest_readl(qts, LO(30)), ==, 0);
    assert_logged();
    qtest_writel(qts, LO(30), 0xffffffff);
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
    /* The reset bit is stored and the machine carries on. */
    qtest_writel(qts, PB_RESET, 1);
    g_assert_cmphex(qtest_readl(qts, PB_RESET), ==, 1);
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
    g_assert_cmphex(qtest_readb(qts, PB_REVISION), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readq(qts, PB_REVISION), ==, 0);
    assert_logged();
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
    /* A new reload value waits for the next reload. */
    qtest_writel(qts, PB_RELOAD, 2000);
    qtest_clock_step(qts, 5000);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 500);
    qtest_clock_step(qts, 5000);
    g_assert_cmpuint(qtest_readl(qts, PB_COUNT), ==, 2000);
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
    start_line(qts, 28, 0x20);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN | CTL_MASK);
    /* The timer mask bit holds the line low; the pending bit still sets. */
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    assert_irr(qts, 0, "(none)");
    qtest_writel(qts, PB_CONTROL, CTL_RUN);
    assert_irr(qts, 0, "32(level)");
    /* Delivery clears the pending bit, so a kernel that never does is fine. */
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_writel(qts, LO(28), LEVEL | 0x21);
    assert_irr(qts, 0, "32(level)");
    qtest_clock_step(qts, 10000);
    assert_irr(qts, 0, "32(level) 33(level)");
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    /* Masked at the controller, it stays pending without piling up. */
    qtest_writel(qts, LO(28), MASKED);
    qtest_clock_step(qts, 30000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, LO(28), LEVEL | 0x22);
    assert_irr(qts, 0, "32(level) 33(level) 34(level)");
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    qtest_quit(qts);
}

/* The HAL's tick: read the status, write 0xfffffffd, read it back. */
static void timer_tick_sequence(void)
{
    QTestState *qts = start("");

    enable(qts);
    qtest_writel(qts, LO(28), MASKED | LEVEL | 0x30);
    qtest_writel(qts, PB_RELOAD, 1000);
    qtest_writel(qts, PB_CONTROL, CTL_RUN);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, STATUS_TIMER);
    qtest_writel(qts, PB_STATUS, 0xfffffffd);
    g_assert_cmphex(qtest_readl(qts, PB_STATUS), ==, 0);
    /* The unmasked controller then sees the next tick. */
    qtest_writel(qts, LO(28), LEVEL | 0x30);
    qtest_clock_step(qts, 10000);
    assert_irr(qts, 0, "48(level)");
    qtest_quit(qts);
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
    start_line(from, 28, 0x20);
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

static void ic_migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    qtest_writel(from, IC_ID, 0x04000000 | ID_ENABLE);
    start_line(from, 12, 0x30);
    qtest_writel(from, HI(12), 0x00123456);
    line(from, 12, 1);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(qtest_readl(to, IC_ID), ==, 0x04000100);
    g_assert_cmphex(qtest_readl(to, LO(12)), ==, LEVEL | 0x30);
    g_assert_cmphex(qtest_readl(to, HI(12)), ==, 0x00123456);
    /* Delivered before the save: a rewrite while on must not repeat it. */
    assert_irr(to, 0, "48(level)");
    qtest_writel(to, LO(12), LEVEL | 0x31);
    assert_irr(to, 0, "48(level)");
    line(to, 12, 0);
    line(to, 12, 1);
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
    qtest_add_func("/sgi-cobalt/ic/reset-state", ic_reset_state);
    qtest_add_func("/sgi-cobalt/ic/entry-words", ic_entry_words);
    qtest_add_func("/sgi-cobalt/ic/programming-order", ic_programming_order);
    qtest_add_func("/sgi-cobalt/ic/identification", ic_identification);
    qtest_add_func("/sgi-cobalt/ic/delivery", ic_delivery);
    qtest_add_func("/sgi-cobalt/ic/mask", ic_mask);
    qtest_add_func("/sgi-cobalt/ic/no-in-service-state",
                   ic_no_in_service_state);
    qtest_add_func("/sgi-cobalt/ic/enable-bit", ic_enable_bit);
    qtest_add_func("/sgi-cobalt/ic/destination", ic_destination);
    qtest_add_func("/sgi-cobalt/ic/reset", ic_reset);
    qtest_add_func("/sgi-cobalt/ic/unmodelled", ic_unmodelled);
    qtest_add_func("/sgi-cobalt/ic/migration", ic_migration);
    qtest_add_func("/sgi-cobalt/cpu/registers", cpu_block_registers);
    qtest_add_func("/sgi-cobalt/cpu/timer-count", timer_count);
    qtest_add_func("/sgi-cobalt/cpu/timer-pending", timer_pending);
    qtest_add_func("/sgi-cobalt/cpu/timer-interrupt", timer_interrupt);
    qtest_add_func("/sgi-cobalt/cpu/timer-tick-sequence", timer_tick_sequence);
    qtest_add_func("/sgi-cobalt/cpu/timer-reset", timer_reset);
    qtest_add_func("/sgi-cobalt/cpu/timer-migration", timer_migration);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
