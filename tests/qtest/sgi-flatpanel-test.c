/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The 1600SW adapter seen through GBE's I2CFP register, bit-banged as the
 * guest does. Synthetic fixtures, not captures.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"
#include <glib/gstdio.h>

#define BASE 0x16000000u
#define PATH "/machine/peripheral/gbe"
#define I2CFP 0x10
#define ADAPTER "-device sgi-o2-1600sw-flat-panel-adapter,bus=/gbe/i2cfp"

static QTestState *start(const char *extra)
{
    QTestState *q = qtest_initf("-M none -cpu R10000 -m 64M -display none "
        "-device sgi-o2-gbe,id=gbe,functional-display=on,"
        "dma-view=crime-1.5,ram=/objects/ram/ram[0] %s", extra);
    qtest_sysbus_mmio_map(q, PATH, 0, BASE);
    return q;
}

static uint32_t rd(QTestState *q)
{
    return qtest_readl(q, BASE + I2CFP);
}

/* Every register write is followed by a read-back the guest discards. */
static void put(QTestState *q, unsigned value)
{
    qtest_writel(q, BASE + I2CFP, value);
    rd(q);
}

/* After a clock release the guest reads until bit 1 clears, up to 61 times. */
static void release(QTestState *q)
{
    for (unsigned i = 0; i < 61; i++) {
        if (!(rd(q) & 2)) {
            return;
        }
    }
    g_assert_not_reached();
}

static void start_condition(QTestState *q)
{
    put(q, 0);
    release(q);
    put(q, 1);
    put(q, 3);
}

static void stop_condition(QTestState *q)
{
    put(q, 2);
    put(q, 3);
    put(q, 1);
    put(q, 0);
}

static bool send_byte(QTestState *q, uint8_t byte)
{
    bool ack = false;

    for (int i = 7; i >= 0; i--) {
        bool one = byte >> i & 1;

        put(q, one ? 2 : 3);
        put(q, one ? 0 : 1);
        release(q);
        put(q, one ? 2 : 3);
    }
    put(q, 2);
    put(q, 0);
    release(q);
    for (unsigned i = 0; i < 101 && !ack; i++) {
        ack = rd(q) & 1;
    }
    put(q, 2);
    return ack;
}

/* One byte, then a clock with no acknowledge from the guest. */
static uint8_t recv_byte(QTestState *q)
{
    unsigned byte = 0;

    for (unsigned i = 0; i < 8; i++) {
        put(q, 2);
        put(q, 0);
        release(q);
        byte = byte << 1 | !(rd(q) & 1);
    }
    put(q, 2);
    put(q, 0);
    release(q);
    put(q, 2);
    return byte;
}

/* The guest's probe: wait for idle, then read 8-bit address 0x71. */
static int probe(QTestState *q)
{
    unsigned i;
    int byte = -1;

    for (i = 0; i < 27; i++) {
        stop_condition(q);
        if (!(rd(q) & 3)) {
            break;
        }
    }
    g_assert_cmpuint(i, <, 27);
    start_condition(q);
    if (send_byte(q, 0x71)) {
        byte = recv_byte(q);
    }
    stop_condition(q);
    return byte;
}

static bool write_port(QTestState *q, uint8_t value)
{
    start_condition(q);
    bool ack = send_byte(q, 0x70) && send_byte(q, value);
    stop_condition(q);
    return ack;
}

static bool address_acks(QTestState *q, uint8_t address)
{
    start_condition(q);
    bool ack = send_byte(q, address);
    stop_condition(q);
    return ack;
}

static void test_probe(void)
{
    QTestState *q = start(ADAPTER);

    g_assert_cmphex(probe(q), ==, 0xa0);
    /* The id in bits 7:5 does not follow what the guest writes there. */
    g_assert_true(write_port(q, 0x00));
    g_assert_cmphex(probe(q), ==, 0xa0);
    /* Bits 4:0 read back as written. */
    g_assert_true(write_port(q, 0xff));
    g_assert_cmphex(probe(q), ==, 0xbf);
    qtest_quit(q);
}

static void test_absent(void)
{
    QTestState *q = start("");

    g_assert_cmpint(probe(q), ==, -1);
    g_assert_false(address_acks(q, 0x70));
    qtest_quit(q);
}

static void test_power_latch(void)
{
    QTestState *q = start(ADAPTER);

    g_assert_cmphex(probe(q) & 4, ==, 0);
    g_assert_true(write_port(q, 0xa4));
    g_assert_cmphex(probe(q) & 4, ==, 4);
    g_assert_true(write_port(q, 0xa0));
    g_assert_cmphex(probe(q) & 4, ==, 0);
    qtest_quit(q);
}

static void test_dual_channel(void)
{
    QTestState *q = start(ADAPTER);

    g_assert_false(address_acks(q, 0x7e));
    g_assert_false(address_acks(q, 0x7f));
    qtest_quit(q);
}

static void test_backlight(void)
{
    QTestState *q = start(ADAPTER);
    static const uint8_t instructions[] = { 0x81, 0x10, 0x11 };

    for (unsigned i = 0; i < ARRAY_SIZE(instructions); i++) {
        start_condition(q);
        g_assert_true(send_byte(q, 0x50));
        g_assert_true(send_byte(q, instructions[i]));
        stop_condition(q);
    }
    qtest_quit(q);

    q = start(ADAPTER ",backlight=off");
    g_assert_false(address_acks(q, 0x50));
    g_assert_cmphex(probe(q), ==, 0xa0);
    qtest_quit(q);
}

static void test_reset(void)
{
    QTestState *q = start(ADAPTER);

    g_assert_true(write_port(q, 0xa4));
    g_assert_cmphex(probe(q), ==, 0xa4);
    qtest_system_reset(q);
    g_assert_cmphex(probe(q), ==, 0xa0);
    qtest_quit(q);
}

static void test_address(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000", "-m", "64M",
        "-display", "none", "-nodefaults", "-S", "-qmp", "stdio",
        "-device", "sgi-o2-gbe,id=gbe,functional-display=on,"
        "dma-view=crime-1.5,ram=/objects/ram/ram[0]",
        "-device",
        "sgi-o2-1600sw-flat-panel-adapter,bus=/gbe/i2cfp,address=57", NULL
    };

    assert_qtest_launch_rejected(args, "address must be 0x38");
}

static void test_hotplug(void)
{
    QTestState *q = start("");
    g_autoptr(QDict) resp = qtest_qmp(q,
        "{'execute':'device_add','arguments':{'driver':"
        "'sgi-o2-1600sw-flat-panel-adapter','bus':'/gbe/i2cfp','id':'late'}}");

    g_assert_nonnull(strstr(qdict_get_str(qdict_get_qdict(resp, "error"),
                                          "desc"), "hotplug"));
    g_assert_cmpint(probe(q), ==, -1);
    qtest_quit(q);
}

static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-flatpanel-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start(ADAPTER);
    QTestState *to = start(ADAPTER " -incoming defer");

    g_assert_true(write_port(from, 0xa4));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(probe(to), ==, 0xa4);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-flatpanel/probe", test_probe);
    qtest_add_func("/sgi-flatpanel/absent", test_absent);
    qtest_add_func("/sgi-flatpanel/power-latch", test_power_latch);
    qtest_add_func("/sgi-flatpanel/dual-channel", test_dual_channel);
    qtest_add_func("/sgi-flatpanel/backlight", test_backlight);
    qtest_add_func("/sgi-flatpanel/reset", test_reset);
    qtest_add_func("/sgi-flatpanel/address", test_address);
    qtest_add_func("/sgi-flatpanel/hotplug", test_hotplug);
    qtest_add_func("/sgi-flatpanel/migration", test_migration);
    return g_test_run();
}
