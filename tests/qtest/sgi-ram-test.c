/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The SGI RAM provider: spans, and the dirty bits a marked run leaves.
 * Translated-code invalidation needs a running CPU, so it is not covered.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define RAM_SIZE 0x100000

static QTestState *start(void)
{
    return qtest_init("-M none -object memory-backend-ram,id=r,size=1M "
                      "-device sgi-ram-fixture,id=f,ram=/objects/r/r[0]");
}

static char *request(QTestState *qts, const char *fmt, ...)
    G_GNUC_PRINTF(2, 3);

static char *request(QTestState *qts, const char *fmt, ...)
{
    va_list ap;
    g_autofree char *line = NULL;
    g_autoptr(QDict) reply = NULL;

    va_start(ap, fmt);
    line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':'/machine/peripheral/f',"
        "'property':'request','value':%s}}", line);
    reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine/peripheral/f',"
        "'property':'result'}}");
    return g_strdup(qdict_get_str(reply, "return"));
}

static void expect(QTestState *qts, const char *want, const char *fmt, ...)
    G_GNUC_PRINTF(3, 4);

static void expect(QTestState *qts, const char *want, const char *fmt, ...)
{
    va_list ap;
    g_autofree char *cmd = NULL;
    g_autofree char *got = NULL;

    va_start(ap, fmt);
    cmd = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    got = request(qts, "%s", cmd);
    g_assert_cmpstr(got, ==, want);
}

static void test_span_bounds(void)
{
    QTestState *qts = start();

    expect(qts, "1 1048576", "span 0 %d", RAM_SIZE);
    expect(qts, "0 0", "span 0 %d", RAM_SIZE + 1);
    expect(qts, "1 1", "span %d 1", RAM_SIZE - 1);
    expect(qts, "0 0", "span %d 2", RAM_SIZE - 1);
    expect(qts, "0 0", "span %d 1", RAM_SIZE);
    expect(qts, "0 0", "span 0 0");
    expect(qts, "0 0", "span 4096 0xffffffffffffffff");
    qtest_quit(qts);
}

static void test_span_write_is_visible(void)
{
    QTestState *qts = start();

    expect(qts, "1", "write 0x1000 deadbeef");
    expect(qts, "1 deadbeef", "read 0x1000 4");
    expect(qts, "1 00", "read 0xfff 1");
    /* The last byte of RAM, and a run that would pass it. */
    expect(qts, "1", "write %d 5a", RAM_SIZE - 1);
    expect(qts, "1 5a", "read %d 1", RAM_SIZE - 1);
    expect(qts, "0", "write %d 5a5a", RAM_SIZE - 1);
    qtest_quit(qts);
}

static void test_marks_cover_the_run_and_no_more(void)
{
    QTestState *qts = start();

    expect(qts, "1", "log on");
    expect(qts, "1", "clean");
    expect(qts, "0000", "dirty 0 4");

    /* Stores without the mark leave the page clean; a query clears. */
    expect(qts, "1", "write 0x100 0102");
    expect(qts, "0000", "dirty 0 4");

    /* A run that ends exactly at a page end does not spill into the next. */
    expect(qts, "1", "mark 0xffe 2");
    expect(qts, "1000", "dirty 0 4");

    /* A run that crosses a page boundary by one byte marks both pages. */
    expect(qts, "1", "mark 0x1fff 2");
    expect(qts, "0110", "dirty 0 4");
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sgi-ram/span-bounds", test_span_bounds);
    qtest_add_func("sgi-ram/span-write-is-visible",
                   test_span_write_is_visible);
    qtest_add_func("sgi-ram/marks-cover-the-run",
                   test_marks_cover_the_run_and_no_more);
    return g_test_run();
}
