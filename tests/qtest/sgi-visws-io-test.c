/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Visual Workstation's video in and out, analog
 * video jack and IEEE 1394 blocks, on both products.
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define VIDEO(n) (0xf8000000ULL + (n) * 0x1000000ULL)
#define PAIR(n) (0xff001340ULL + (n) * 8)
#define UST_LOW 0xff001200ULL
#define MS 1000000LL

static QTestState *start(const void *machine)
{
    return qtest_initf("-machine %s -nic none", (const char *)machine);
}

static void video_registers(const void *machine)
{
    QTestState *qts = start(machine);

    for (unsigned n = 0; n < 4; n++) {
        /* The driver's load-time values, next descriptor and offsets. */
        qtest_writel(qts, VIDEO(n) + 0x40, 0xb408a);
        qtest_writel(qts, VIDEO(n) + 0x18, 0x1000 | 6 | n);
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x40), ==, 0xb408a);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x18), ==, 0x1006 | n);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n)), ==, 0);
    }
    /* The global sync word is in the first window; the driver stores it. */
    qtest_writel(qts, VIDEO(0) + 0x88, 0xe79);
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x88), ==, 0xe79);
    /* Nothing sets a status bit, so a read is always zero. */
    qtest_writel(qts, VIDEO(2) + 0x08, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, VIDEO(2) + 0x08), ==, 0);
    /* Past register 0x11 nothing is decoded. */
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x90), ==, 0xffffffff);
    qtest_quit(qts);
}

static void video_byte_lanes(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(1) + 0x20, 0x11223344);
    qtest_writeb(qts, VIDEO(1) + 0x21, 0xaa);
    g_assert_cmphex(qtest_readl(qts, VIDEO(1) + 0x20), ==, 0x1122aa44);
    g_assert_cmphex(qtest_readw(qts, VIDEO(1) + 0x22), ==, 0x1122);
    qtest_quit(qts);
}

static void video_pairs(const void *machine)
{
    QTestState *qts = start(machine);
    uint32_t t0, t1;

    for (unsigned n = 0; n < 4; n++) {
        qtest_writel(qts, PAIR(n), 0x100 + n);
        qtest_writel(qts, PAIR(n) + 4, 0x200 + n);
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readl(qts, PAIR(n)), ==, 0x100 + n);
        g_assert_cmphex(qtest_readl(qts, PAIR(n) + 4), ==, 0x200 + n);
    }
    /* The pairs sit in the audio page: its system counter still runs. */
    t0 = qtest_readl(qts, UST_LOW);
    qtest_clock_step(qts, 5 * MS);
    t1 = qtest_readl(qts, UST_LOW);
    g_assert_cmpuint(t1 - t0, >=, 5000);
    qtest_quit(qts);
}

static void video_reset(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(3) + 0x18, 0x1234);
    qtest_writel(qts, PAIR(3), 0x55);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x18), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PAIR(3)), ==, 0);
    qtest_quit(qts);
}

static void add(const char *name, void (*fn)(const void *))
{
    static const char *const machines[] = { "visws320", "visws540" };

    for (unsigned i = 0; i < G_N_ELEMENTS(machines); i++) {
        g_autofree char *path = g_strdup_printf("/sgi-visws-io/%s/%s",
                                                machines[i], name);

        qtest_add_data_func(path, machines[i], fn);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add("video-registers", video_registers);
    add("video-byte-lanes", video_byte_lanes);
    add("video-pairs", video_pairs);
    add("video-reset", video_reset);
    return g_test_run();
}
