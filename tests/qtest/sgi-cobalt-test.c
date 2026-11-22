/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Cobalt system chip on the x-cobalt-test machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-migrate.h"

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
    static const unsigned lines[] = { 0, 12, 17, 29 };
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
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
