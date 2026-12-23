/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Register-contract tests for the SGI MENET XIO board: a Bridge and four
 * IOC3s giving a module four Fast Ethernet ports and six serial ports.
 * It is the "menet" preset of sgi-xio-baseio, built from the Bridge and
 * IOC3 models.
 *
 * Two placements run the same checks. A `-device sgi-xio-baseio,
 * preset=menet` board attaches at the empty XIO slot IO4, crossbow0 widget
 * 11, as the PCI shoehorn's own test does; a second fits one in IO5,
 * crossbow0 widget 14, and a third in the GIGAchannel cabinet's io3
 * position, Crossbow widget 12.
 *
 * These tests pin the model's MENET configuration: IOC3 identities and
 * PCI placement, Ethernet and serial functions, interrupt routing,
 * subsystem IDs, and one-wire station-address parts. They do not test a
 * physical MENET board.
 */

#include "qemu/osdep.h"
#include <sys/wait.h>
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-compositions.h"
#include "sgi-test.h"
#include "sgi-launch.h"

/* IO4, the empty XIO slot a `-device` board takes: crossbow0 widget 11. */
#define DEVICE_WIDGET       11
/* Origin 2000 IO5 (origin2000-rack.yaml): crossbow0 widget 14. */
#define PLACED_WIDGET       14

#define MENET_IOC3S         4

typedef struct {
    const char *args;
    unsigned int widget;
    const char *board_path;
} MenetCase;

#define WIDGET_BASE(c)      (SPACE_IO + ((uint64_t)(c)->widget << 24))
#define REG_DATA            4
#define CFG(c, d)           (WIDGET_BASE(c) + 0x020000 + (d) * 0x1000)
#define BRIDGE_DEVICE(c, d) (WIDGET_BASE(c) + 0x200 + 8 * (d) + REG_DATA)
#define DEVIO_OFFSET(d)     ((d) < 2 ? 0x200000 + (d) * 0x200000 : \
                             0x600000 + ((d) - 2) * 0x100000)
#define IOC3_WINDOW(c, d)   (WIDGET_BASE(c) + DEVIO_OFFSET(d))
#define IOC3_PCI_MMIO(d)    (0x1c000000u + (d) * 0x100000u)

#define PCI_SUBSYSTEM       0x2c
#define IOC3_ID_PAIR        0x000310a9u

/* The SuperIO block and serial port A's 16550, in the chip's window. */
#define INT_STATUS(c, d)     (IOC3_WINDOW(c, d) + 0x1c)
#define INT_ENABLE_SET(c, d) (IOC3_WINDOW(c, d) + 0x20)
#define SERIAL_A_IER(c, d)   (IOC3_WINDOW(c, d) + 0x020178 + 1)
#define IER_THRI             0x02
#define SRC_A_PASSTHROUGH    (1u << 6)

/* The Bridge's interrupt-forwarding registers. */
#define BRIDGE_INT_STATUS(c)     (WIDGET_BASE(c) + 0x100 + REG_DATA)
#define BRIDGE_INT_ENABLE(c)     (WIDGET_BASE(c) + 0x108 + REG_DATA)
#define BRIDGE_INT_DEST_UPPER(c) (WIDGET_BASE(c) + 0x030 + REG_DATA)
#define BRIDGE_INT_DEST_LOWER(c) (WIDGET_BASE(c) + 0x038 + REG_DATA)
#define BRIDGE_INT_HOST(c, pin)  (WIDGET_BASE(c) + 0x130 + 8 * (pin) + \
                                  REG_DATA)

/* Node 0's Hub on crossbow0, and its interrupt-modify offset. */
#define HUB_WIDGET_ON_XBOW        9
#define HUB_INT_MODIFY_OFFSET     0x01800090
#define INT_HOST_PACKET_IO_NASID0 0x200
#define MENET_INT_NUMBER          46

#define DEVICE_ARGS \
    "-M origin2000 -display none -device sgi-xio-baseio,preset=menet," \
    "slot=io4"

#define PLACED_ARGS \
    "-M origin2000 -display none -device sgi-xio-baseio,preset=menet," \
    "slot=io5"

static const MenetCase device_case = {
    DEVICE_ARGS, DEVICE_WIDGET, "/machine/module0/io4/baseio",
};
static const MenetCase placed_case = {
    PLACED_ARGS, PLACED_WIDGET, "/machine/module0/io5/baseio",
};
/* The GIGAchannel cabinet's io3 position: Crossbow link C, widget 12. */
static const MenetCase gigachannel_case = {
    "-M " ORIGIN200_GIGACHANNEL " -display none "
    "-device sgi-xio-baseio,preset=menet,slot=io3", 12,
    "/machine/module1/io3/baseio",
};

static void ioc3_map(QTestState *qts, const MenetCase *c, unsigned int d)
{
    qtest_writel(qts, CFG(c, d) + PCI_BAR0, IOC3_PCI_MMIO(d));
    qtest_writel(qts, CFG(c, d) + PCI_COMMAND, PCI_COMMAND_MEMORY);
    qtest_writel(qts, BRIDGE_DEVICE(c, d),
                 DEV_MEMORY_SPACE | (IOC3_PCI_MMIO(d) >> 20));
}

/* True when the QOM object at `path` has a child property named `child`. */
static bool qom_has_child(QTestState *qts, const char *path,
                          const char *child)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute': 'qom-list', 'arguments': {'path': %s}}", path);
    QList *list;
    QListEntry *entry;

    g_assert_false(qdict_haskey(response, "error"));
    list = qdict_get_qlist(response, "return");
    QLIST_FOREACH_ENTRY(list, entry) {
        QDict *prop = qobject_to(QDict, qlist_entry_obj(entry));

        if (g_str_equal(qdict_get_str(prop, "name"), child)) {
            return true;
        }
    }
    return false;
}

/* Four IOC3s answer at devices 0-3, with the MENET and MENET4 identities. */
static void test_ioc3s_enumerate(const void *data)
{
    const MenetCase *c = data;
    QTestState *qts = qtest_init(c->args);
    unsigned int d;

    for (d = 0; d < MENET_IOC3S; d++) {
        g_assert_cmphex(qtest_readl(qts, CFG(c, d)), ==, IOC3_ID_PAIR);
        /* No subsystem register: 0x2c repeats the 0x0c word. */
        qtest_writel(qts, CFG(c, d) + 0x0c, 0x2800);
        g_assert_cmphex(qtest_readl(qts, CFG(c, d) + PCI_SUBSYSTEM), ==,
                        0x2800);
    }
    qtest_quit(qts);
}

/*
 * Devices 0-2 carry Ethernet and both serial ports; device 3 Ethernet only.
 * No chip has a clock, external PS/2 devices or a parallel port.
 */
static void test_populations(const void *data)
{
    const MenetCase *c = data;
    QTestState *qts = qtest_init(c->args);
    unsigned int d;

    for (d = 0; d < MENET_IOC3S; d++) {
        g_autofree char *path = g_strdup_printf("%s/ioc3-%u", c->board_path,
                                                d);
        g_autofree char *kbc_path = g_strdup_printf("%s/kbc", path);
        g_autoptr(QDict) response = NULL;
        bool superio = d < 3;
        uint64_t base = IOC3_WINDOW(c, d);

        g_assert_true(qom_has_child(qts, path, "eth"));
        g_assert_true(qom_has_child(qts, path, "onewire-part"));
        g_assert_cmpint(qom_has_child(qts, path, "serial[0]"), ==, superio);
        g_assert_cmpint(qom_has_child(qts, path, "serial[1]"), ==, superio);
        g_assert_false(qom_has_child(qts, path, "rtc"));
        g_assert_false(qom_has_child(qts, path, "ds1685"));
        g_assert_true(qom_has_child(qts, path, "kbc"));
        g_assert_false(qom_has_child(qts, kbc_path, "kbd"));
        g_assert_false(qom_has_child(qts, kbc_path, "mouse"));
        response = qtest_qmp(qts,
            "{'execute':'qom-set', 'arguments':{'path':%s,"
            " 'property':'activate-keyboard', 'value':true}}", kbc_path);
        g_assert_true(qdict_haskey(response, "error"));

        /* Chip registers stay decoded without devices on the board. */
        ioc3_map(qts, c, d);
        qtest_writel(qts, base + 0x09c, 0xffffffff);
        g_assert_cmphex(qtest_readl(qts, base + 0x09c), ==, 0x00fcffff);
        qtest_writel(qts, base + 0x0a8, 0xff);
        qtest_writel(qts, base + 0x0ac, 0xff);
        g_assert_cmphex(qtest_readl(qts, base + 0x0a0), ==, 0);
        g_assert_cmphex(qtest_readl(qts, base + 0x0a4), ==, 0);
        g_assert_cmphex(qtest_readl(qts, INT_STATUS(c, d)) & (1u << 22),
                        ==, 0);
        g_assert_false(qom_has_child(qts, path, "parallel"));
        g_assert_false(qom_has_child(qts, path, "onewire-board-part"));
    }
    qtest_quit(qts);
}

/* Each chip's one-wire station-address part carries its own serial. */
static void test_onewire_serials_distinct(const void *data)
{
    const MenetCase *c = data;
    QTestState *qts = qtest_init(c->args);
    uint64_t serial[MENET_IOC3S];
    unsigned int d, e;

    for (d = 0; d < MENET_IOC3S; d++) {
        g_autofree char *path = g_strdup_printf("%s/ioc3-%u/onewire-part",
                                                c->board_path, d);
        g_autoptr(QDict) response = qtest_qmp(qts,
            "{'execute': 'qom-get', 'arguments': {'path': %s,"
            "'property': 'serial'}}", path);

        g_assert_false(qdict_haskey(response, "error"));
        serial[d] = qdict_get_int(response, "return");
        for (e = 0; e < d; e++) {
            g_assert_cmphex(serial[e], !=, serial[d]);
        }
    }
    qtest_quit(qts);
}

/*
 * A serial interrupt on device d (0-2) raises the chip's SuperIO output,
 * which the board wires to Bridge pin d + 4; the Bridge forwards it to node
 * 0's Hub. The chip's own Ethernet pin d stays low. One machine checks all
 * three chips, each pin forwarding its own interrupt number.
 */
static void test_superio_reaches_hub(const void *data)
{
    const MenetCase *c = data;
    QTestState *qts = qtest_init(c->args);
    uint32_t enabled = 0;
    unsigned int d;

    qtest_writel(qts, BRIDGE_INT_DEST_UPPER(c), HUB_WIDGET_ON_XBOW << 16);
    qtest_writel(qts, BRIDGE_INT_DEST_LOWER(c), HUB_INT_MODIFY_OFFSET);
    for (d = 0; d < 3; d++) {
        unsigned int pin = d + 4;
        uint64_t hub_bit = 1ULL << (MENET_INT_NUMBER + d);

        ioc3_map(qts, c, d);
        qtest_writel(qts, BRIDGE_INT_HOST(c, pin),
                     (INT_HOST_PACKET_IO_NASID0 << 8) |
                     (MENET_INT_NUMBER + d));
        enabled |= 1u << pin;
        qtest_writel(qts, BRIDGE_INT_ENABLE(c), enabled);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0) & hub_bit,
                        ==, 0);

        qtest_writel(qts, INT_ENABLE_SET(c, d), SRC_A_PASSTHROUGH);
        qtest_writeb(qts, SERIAL_A_IER(c, d), IER_THRI);
        g_assert_cmphex(qtest_readl(qts, INT_STATUS(c, d)) &
                        SRC_A_PASSTHROUGH, ==, SRC_A_PASSTHROUGH);

        g_assert_cmphex(qtest_readl(qts, BRIDGE_INT_STATUS(c)) &
                        ((1u << pin) | (1u << d)), ==, 1u << pin);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0) & hub_bit,
                        ==, hub_bit);
    }
    qtest_quit(qts);
}

/*
 * Run QEMU with args and require it to refuse them with message: an error
 * exit, not a signal. Each caller passes -accel qtest, which stands in for
 * the PROM the machine otherwise demands before it builds any board.
 */
static void assert_qemu_rejects(const char *const args[], const char *message)
{
    g_autofree char *error_output = NULL;
    int wait_status = 0;

    g_assert_true(sgi_spawn_refused((char **)args, 0, NULL, &error_output,
                                    &wait_status, NULL));
    g_assert_false(g_spawn_check_exit_status(wait_status, NULL));
    g_assert_false(WIFSIGNALED(wait_status));
    g_assert_nonnull(strstr(error_output, message));
}

/*
 * The machine's baseio-preset names the card in IO1, which only a BaseIO
 * may be: a MENET there would replace the module's BaseIO.
 */
static void test_menet_is_not_a_baseio_preset(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000,baseio-preset=menet",
        "-accel", "qtest", "-display", "none", NULL
    };

    assert_qemu_rejects(args, "baseio-preset 'menet' is not a BaseIO card");
}

/*
 * The MENET's chips have no console, record or MediaIO port and no clock,
 * so an id for one of those is refused rather than dropped.
 */
static void test_menet_refuses_backends_it_cannot_take(const void *data)
{
    static const char *const props[] = {
        "chardev-a", "chardev-b", "record-a", "record-b",
        "mio-chardev-a", "mio-chardev-b",
    };
    size_t i;

    for (i = 0; i < ARRAY_SIZE(props); i++) {
        g_autofree char *device = g_strdup_printf(
            "sgi-xio-baseio,preset=menet,slot=io4,"
            "%s=spare", props[i]);
        g_autofree char *message = g_strdup_printf(
            "preset 'menet' fits nothing to take %s 'spare'", props[i]);
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M", "origin2000", "-accel", "qtest",
            "-display", "none",
            "-chardev", "null,id=spare", "-device", device, NULL
        };

        assert_qemu_rejects(args, message);
    }
    {
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M", "origin2000", "-accel", "qtest",
            "-display", "none",
            "-drive", "if=none,id=spare,driver=null-co",
            "-device", "sgi-xio-baseio,preset=menet,slot=io4,"
            "nvram-drive=spare", NULL
        };

        assert_qemu_rejects(args,
                            "preset 'menet' fits nothing to take nvram-drive");
    }
}

/*
 * The plain BaseIO builds no MediaIO chip, so its MediaIO serial ids are
 * refused the same way.
 */
static void test_io6_refuses_mediaio_ports(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-accel", "qtest",
            "-display", "none",
        "-chardev", "null,id=spare",
        "-global", "sgi-xio-baseio.mio-chardev-a=spare", NULL
    };

    assert_qemu_rejects(args,
                        "preset 'io6' fits nothing to take mio-chardev-a");
}

/*
 * A board fitted at launch is attached once every Crossbow has realized:
 * its port then reads a widget present and the link alive in the model.
 */
#define XBOW_LINK_STATUS(w) (SPACE_IO + 0x110 + ((w) - 8) * 0x40 + 4)
#define XBOW_LINK_AUX(w)    (SPACE_IO + 0x138 + ((w) - 8) * 0x40 + 4)
#define XBOW_LINK_ALIVE     (1u << 31)
#define XBOW_AUX_PRESENT    (1u << 5)

static void test_fitted_widget_is_alive(const void *data)
{
    QTestState *qts = qtest_init(PLACED_ARGS);

    g_assert_cmphex(qtest_readl(qts, XBOW_LINK_AUX(PLACED_WIDGET)) &
                    XBOW_AUX_PRESENT, ==, XBOW_AUX_PRESENT);
    g_assert_cmphex(qtest_readl(qts, XBOW_LINK_STATUS(PLACED_WIDGET)) &
                    XBOW_LINK_ALIVE, ==, XBOW_LINK_ALIVE);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_data_func("sn0/menet/ioc3s-enumerate", &device_case,
                        test_ioc3s_enumerate);
    qtest_add_data_func("sn0/menet/populations", &device_case,
                        test_populations);
    qtest_add_data_func("sn0/menet/onewire-serials-distinct", &device_case,
                        test_onewire_serials_distinct);
    qtest_add_data_func("sn0/menet/superio-reaches-hub", &device_case,
                        test_superio_reaches_hub);
    qtest_add_data_func("sn0/menet/not-a-baseio-preset", NULL,
                        test_menet_is_not_a_baseio_preset);
    qtest_add_data_func("sn0/menet/refuses-backends-it-cannot-take", NULL,
                        test_menet_refuses_backends_it_cannot_take);
    qtest_add_data_func("sn0/menet/io6-refuses-mediaio-ports", NULL,
                        test_io6_refuses_mediaio_ports);
    qtest_add_data_func("sn0/menet/placed/widget-alive", NULL,
                        test_fitted_widget_is_alive);
    qtest_add_data_func("sn0/menet/placed/ioc3s-enumerate", &placed_case,
                        test_ioc3s_enumerate);
    qtest_add_data_func("sn0/menet/placed/populations", &placed_case,
                        test_populations);
    qtest_add_data_func("sn0/menet/placed/superio-reaches-hub", &placed_case,
                        test_superio_reaches_hub);
    qtest_add_data_func("sn0/menet/gigachannel/ioc3s-enumerate",
                        &gigachannel_case, test_ioc3s_enumerate);
    qtest_add_data_func("sn0/menet/gigachannel/populations",
                        &gigachannel_case, test_populations);
    return g_test_run();
}
