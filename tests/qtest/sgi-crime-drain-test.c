/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Each CRIME renderer drain point is reached, read from the sgi_crime_drain
 * trace. Nothing is queued, so a drain does no work and its order is untested.
 */
#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "libqtest.h"
#include "memtx.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"

#define CRIME_PATH "/machine/peripheral/crime"
#define BASE 0x14000000ULL
#define CRIME_ID (BASE + 0x00)
#define CRIME_CONTROL (BASE + 0x08)
#define CRIME_STATUS (BASE + 0x10)
#define CRIME_ENABLE (BASE + 0x18)
#define CRIME_MEM_CONTROL (BASE + 0x200)
#define CRIME_BANK(i) (BASE + 0x208 + 8 * (i))
#define RENDER (BASE + 0x1000000ULL)
#define RENDER_STATUS (RENDER + 0x4000)
#define RENDER_PARAMETER (RENDER + 0x2800)
#define GBE_PATH "/machine/peripheral/gbe"
#define GBE_BASE 0x16000000ULL
#define GBE_VT(n) (GBE_BASE + 0x10000 + (n) * 4)

/* Offsets of the translation banks the trace requires a drain on. */
static const unsigned tlb_banks[] = {
    0x1000, 0x1200, 0x1400, 0x1600, 0x16e0, 0x1700, 0x1780,
};

typedef struct Drain {
    QTestState *qts;
    char *trace;
} Drain;

static Drain start_with(const char *extra)
{
    Drain d = { 0 };

    d.trace = g_strdup_printf("sgi-crime-drain-%u-%u.trace",
                              (unsigned)getpid(), g_random_int());
    d.qts = qtest_initf("-M none -cpu R10000 -S "
        "-object memory-backend-ram,id=fit,size=1G "
        "-device memory-transaction-test,id=memtx "
        "-device sgi-crime,id=crime,ram=/objects/fit/fit[0],"
        "crime-profile=legacy-software,functional-memory-transfer=on,"
        "eight-128m-banks=on,reset-low-ram-approx=on "
        "-trace enable=sgi_crime_drain*,file=%s %s", d.trace, extra);
    qtest_sysbus_mmio_map(d.qts, CRIME_PATH, 0, BASE);
    return d;
}

static Drain start(void)
{
    return start_with("");
}

static unsigned count(const char *trace, const char *needle)
{
    unsigned n = 0;

    while ((trace = strstr(trace, needle))) {
        n++;
        trace += strlen(needle);
    }
    return n;
}

/* Quit, then count the drains of each reason; nothing else may drain. */
static void finish(Drain *d, unsigned reads, unsigned tlb, unsigned bank,
                   unsigned reset, unsigned migration, unsigned scan_out)
{
    g_autofree char *trace = NULL;
    unsigned expected[] = { reads, tlb, bank, 0, reset, migration, 0,
                            scan_out };
    const char *names[] = {
        "register-read", "tlb-write", "bank-write", "cpu-takeover", "reset",
        "migration", "deadline", "scan-out",
    };
    unsigned total = 0;

    qtest_quit(d->qts);
    g_assert_true(g_file_get_contents(d->trace, &trace, NULL, NULL));
    for (unsigned i = 0; i < ARRAY_SIZE(names); i++) {
        g_autofree char *needle =
            g_strdup_printf("reason %s pending 0", names[i]);

        g_test_message("%s: %u", names[i], count(trace, needle));
        g_assert_cmpuint(count(trace, needle), ==, expected[i]);
        total += expected[i];
    }
    /* pending() is false while every START completes before it returns. */
    g_assert_null(strstr(trace, "pending 1"));
    g_assert_null(strstr(trace, "sgi_crime_drain_arm"));
    /* The blank looks CRIME up once, however many blanks there are. */
    g_assert_cmpuint(count(trace, "sgi_crime_drain_resolve found 1"), ==,
                     scan_out ? 1 : 0);
    g_assert_cmpuint(count(trace, "sgi_crime_drain "), ==, total);
    g_assert_cmpint(g_unlink(d->trace), ==, 0);
    g_free(d->trace);
}

/* Machine start resets the device once. */
#define BOOT_RESET 1

static void test_register_read(void)
{
    Drain d = start();

    qtest_readq(d.qts, CRIME_ID);
    qtest_readq(d.qts, CRIME_CONTROL);
    qtest_readq(d.qts, CRIME_STATUS);
    /* The renderer window, at 0x15000000, is a CRIME register read too. */
    qtest_readl(d.qts, RENDER_STATUS);
    qtest_writeq(d.qts, CRIME_ENABLE, 0);
    finish(&d, 4, 0, 0, BOOT_RESET, 0, 0);
}

static void test_tlb_write(void)
{
    Drain d = start();

    for (unsigned i = 0; i < ARRAY_SIZE(tlb_banks); i++) {
        qtest_writeq(d.qts, RENDER + tlb_banks[i], 0);
    }
    /* A parameter register is not a translation bank. */
    qtest_writel(d.qts, RENDER_PARAMETER, 0);
    finish(&d, 0, ARRAY_SIZE(tlb_banks), 0, BOOT_RESET, 0, 0);
}

static void test_bank_write(void)
{
    Drain d = start();

    qtest_writeq(d.qts, CRIME_BANK(1), 0x104);
    qtest_writeq(d.qts, CRIME_MEM_CONTROL, 0);
    qtest_writeq(d.qts, CRIME_ENABLE, 0);
    finish(&d, 0, 0, 2, BOOT_RESET, 0, 0);
}

static void test_reset(void)
{
    Drain d = start();

    qtest_system_reset(d.qts);
    qtest_system_reset(d.qts);
    finish(&d, 0, 0, 0, BOOT_RESET + 2, 0, 0);
}

static void test_migration(void)
{
    g_autofree char *directory = g_dir_make_tmp("crime-drain-XXXXXX", NULL);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    Drain from, to;

    g_assert_nonnull(directory);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start();
    to = start_with("-incoming defer");
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    /* The save drains once, and the load, which has no queue to fill, never. */
    finish(&from, 0, 0, 0, BOOT_RESET, 1, 0);
    finish(&to, 0, 0, 0, BOOT_RESET, 0, 0);
    g_rmdir(directory);
}

/* The deadline is armed only by queued work, so it never fires today. */
static void test_deadline_dormant(void)
{
    Drain d = start();

    qtest_writeq(d.qts, RENDER + tlb_banks[0], 0);
    /* The virtual clock, and so its timers, stand still while stopped. */
    qtest_qmp_assert_success(d.qts, "{'execute':'cont'}");
    qtest_clock_step(d.qts, 10 * 1000000000LL);
    qtest_clock_step(d.qts, 10 * 1000000000LL);
    qtest_readl(d.qts, RENDER_STATUS);
    finish(&d, 1, 1, 0, BOOT_RESET, 0, 0);
}

/* Each vertical blank drains before it reads RAM. */
static void test_scan_out(void)
{
    g_autoptr(QDict) frames = NULL;
    Drain d = start_with("-device sgi-o2-gbe,id=gbe,functional-display=on,"
                         "ram=/objects/fit/fit[0] -display none");

    qtest_sysbus_mmio_map(d.qts, GBE_PATH, 0, GBE_BASE);
    /* A 97x67 dot frame at 10 MHz: the same timing sgi-gbe-test starts. */
    qtest_writel(d.qts, GBE_VT(1), 97 | 67 << 12);
    qtest_writel(d.qts, GBE_VT(4), 4 | 5 << 12);
    qtest_writel(d.qts, GBE_VT(15), 31 << 12);
    qtest_writel(d.qts, GBE_VT(16), 4 << 12);
    qtest_writel(d.qts, GBE_VT(13), 10 | 78 << 12);
    qtest_writel(d.qts, GBE_VT(14), 4);
    qtest_writel(d.qts, GBE_VT(17), 77 | (uint32_t)(-63 & 4095) << 12);
    qtest_writel(d.qts, GBE_VT(18), 43 | (uint32_t)(-62 & 4095) << 12);
    qtest_writel(d.qts, GBE_BASE, 3u << 28);
    qtest_writel(d.qts, GBE_BASE + 4, 3 | 3u << 14 | 1u << 20);
    qtest_writel(d.qts, GBE_VT(0), 0);
    qtest_clock_step(d.qts, 5 * 1000000LL);
    /* The timing catches up when the registers are next touched. */
    qtest_readl(d.qts, GBE_VT(0));
    frames = qtest_qmp(d.qts, "{'execute':'qom-get','arguments':"
                       "{'path':%s,'property':'x-test-frame-count'}}",
                       GBE_PATH);
    g_assert_cmpint(qdict_get_int(frames, "return"), >, 1);
    /* A late pass counts every frame and runs only the last two blanks. */
    finish(&d, 0, 0, 0, BOOT_RESET, 0, 2);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi/crime/drain/register-read", test_register_read);
    qtest_add_func("/sgi/crime/drain/tlb-write", test_tlb_write);
    qtest_add_func("/sgi/crime/drain/bank-write", test_bank_write);
    qtest_add_func("/sgi/crime/drain/reset", test_reset);
    qtest_add_func("/sgi/crime/drain/migration", test_migration);
    qtest_add_func("/sgi/crime/drain/scan-out", test_scan_out);
    qtest_add_func("/sgi/crime/drain/deadline-dormant",
                   test_deadline_dormant);
    return g_test_run();
}
