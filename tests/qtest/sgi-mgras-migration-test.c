/*
 * MGRAS register-contract and protocol qtests: migration cases.
 *
 * Unsupported behavior remains an approximation unless the public MGRAS
 * contracts specify it.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <math.h>
#include <sys/wait.h>
#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sn0-user-image.h"
#include "sgi-mgras-test.h"


/*
 * One retrace migration: the source runs src until half-way through its
 * third frame; the destination must fire that retrace where the source
 * would have, then run dst.
 */
static void mgras_retrace_migration(bool programmed, bool stale_table,
                                    const MgrasFrameTime *src,
                                    const MgrasFrameTime *dst)
{
    const unsigned int retrace_vector = 54;
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_cmdline = NULL;
    GError *err = NULL;
    QTestState *from, *to;
    int64_t reset_at, dest_now;

    tmpfs = g_dir_make_tmp("sn0-mgras-retrace-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("file:%s/migrate.bin", tmpfs);

    from = qtest_init(MIGRATION_ARGS);

    /* An offset phase, so a destination that restarts it is caught. */
    reset_at = qtest_clock_step(from, 12345);
    qtest_system_reset(from);
    if (programmed) {
        mgras_load_vga_timing(from);
    }
    mgras_retrace_to_hub_on(from, retrace_vector);
    if (stale_table) {
        /*
         * Word 0x1000 is empty; without an enable write the model keeps
         * running the period it took from the table at 0x380.
         */
        qtest_writel(from, REG_VC3_INDEXDATA, VC3_INDEXDATA(0x00, 0x1000));
    }
    mgras_expect_retraces(from, src, 1, 2, retrace_vector);
    qtest_clock_step(from, mgras_retrace_gap(src, 3) / 2);

    sgi_migrate_stopped(from, uri);
    qtest_quit(from);
    dest_cmdline = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_cmdline);
    sgi_wait_migration_status(to, "completed", 30);

    /*
     * qtest cannot step by zero; one nanosecond reads the clock. The
     * destination counts its frames from one period before the loaded
     * retrace, so the gaps after it are those after the first.
     */
    dest_now = qtest_clock_step(to, 1);
    mgras_expect_retrace_in(to,
                            reset_at + mgras_retrace_at(src, 3) - dest_now,
                            retrace_vector);
    g_assert_cmpuint(mgras_qom_get_uint(to, "x-test-retraces"), ==, 3);
    mgras_expect_retraces(to, dst, 2, 3, retrace_vector);

    qtest_quit(to);
    g_remove(uri + 5);
    g_rmdir(tmpfs);
}

static void test_retrace_phase_migration(void)
{
    mgras_retrace_migration(false, false, &mgras_stock_frame,
                            &mgras_stock_frame);
}

/* The destination takes the period from the loaded VC3 and DAC state. */
static void test_retrace_programmed_period_migration(void)
{
    mgras_retrace_migration(true, false, &mgras_vga_frame,
                            &mgras_vga_frame);
}

/*
 * The guest moved VID_EP to another table after its last enable write, so
 * the migrated state no longer gives the period the source runs. The
 * stream carries that period, and the destination keeps it.
 */
static void test_retrace_running_period_migration(void)
{
    mgras_retrace_migration(true, true, &mgras_vga_frame,
                            &mgras_vga_frame);
}

static void test_ge_upload_migration(void)
{
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_cmdline = NULL;
    GError *err = NULL;
    QTestState *from, *to;
    static const uint32_t words[4] = {
        0x11111111, 0x22222222, 0x33333333, 0x44444444,
    };

    tmpfs = g_dir_make_tmp("sn0-mgras-ge-upload-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("file:%s/migrate.bin", tmpfs);

    from = qtest_init(MIGRATION_ARGS);

    qtest_writel(from, REG_GE_CTRL_A, 0x200000);
    for (int i = 0; i < ARRAY_SIZE(words) / 2; i++) {
        qtest_writel(from, REG_GE_DATA_A, words[i]);
    }

    sgi_migrate_stopped(from, uri);
    qtest_quit(from);
    dest_cmdline = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_cmdline);
    sgi_wait_migration_status(to, "completed", 30);

    for (int i = ARRAY_SIZE(words) / 2; i < ARRAY_SIZE(words); i++) {
        qtest_writel(to, REG_GE_DATA_A, words[i]);
    }
    qtest_writel(to, REG_GE_CTRL_A, 0x80000002);
    for (int i = 0; i < ARRAY_SIZE(words) / 2; i++) {
        g_assert_cmphex(qtest_readl(to, REG_GE_READ_2), ==, words[2 * i + 1]);
        g_assert_cmphex(qtest_readl(to, REG_GE_READ_1), ==, words[2 * i]);
    }
    g_assert_cmphex(qtest_readl(to, REG_GE_READ_2), ==, 0);
    g_assert_cmphex(qtest_readl(to, REG_GE_READ_1), ==, 0);

    qtest_quit(to);
    g_remove(uri + 5);
    g_rmdir(tmpfs);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);


    mgras_qtest_add_func(
        "sn0/origin2000/mgras/retrace-programmed-period-migration",
        test_retrace_programmed_period_migration, false);
    mgras_qtest_add_func(
        "sn0/origin2000/mgras/retrace-running-period-migration",
        test_retrace_running_period_migration, false);
    mgras_qtest_add_func(
        "sn0/origin2000/mgras/retrace-phase-migration",
        test_retrace_phase_migration, false);
    mgras_qtest_add_func(
        "sn0/origin2000/mgras/ge-upload-migration",
        test_ge_upload_migration, false);

    ret = g_test_run();
    if (qts) {
        qtest_quit(qts);
        qts = NULL;
    }

    return ret;
}
