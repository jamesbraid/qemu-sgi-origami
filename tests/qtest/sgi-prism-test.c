/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Prism tests: the two modules, the L1 letters, the two TIOs and their TIOCAs,
 * and the refusals. Test bytes are never executed.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "gpu-prereq.h"
#include "prereq.h"
#include "sgi-shub-test-util.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qemu/units.h"
#ifndef _WIN32
#include "display-shm-viewer.h"
#endif

#define SHUB_LOCAL_MMR 0x8000000000ULL
#define SHUB_SCRATCH2 0x1101d0100ULL
#define SHUB_SHUB_ID 0x110060580ULL
#define VEC_DATA 0x110066000ULL
#define VEC_PARMS 0x110066080ULL
#define VEC_ROUTE 0x110066100ULL
#define VEC_RDDATA 0x110074000ULL
#define VEC_STATUS 0x110074100ULL
#define VEC_START (1ULL << 62)
#define VEC_BUSY (1ULL << 63)
#define ROUTE_END 0xf00000000ULL
#define NO_REPLY 0xdeadbeefdeadbeefULL
#define ID_BASE 0x30000000ULL
#define NASID_SHIFT 38
#define GLOBAL(nasid) (0x800000000ULL + ((uint64_t)(nasid) << NASID_SHIFT))
#define XG2N_NASID 2
#define TIO_NASID 1
#define TIO1_NASID 3
#define TIO_IDENTITY 0x100000000ULL
#define TIO_NODE_ID 0x90060e80ULL
#define TIO_L1_LINK 0x90038000ULL
#define TIO_REVISION 2
#define TIO_IDENTITY_WORD (0x4422ULL << 12 | 0x24 << 1 | 1 | \
                           (uint64_t)TIO_REVISION << 28)
/* A vector read's reply names the TIO port it came in on. */
#define ARRIVED_AT_PORT1 (1ULL << 56)
/* The TIOCA on corelet 2: its type 0 configuration window and I/O windows. */
#define TIOCA_BASE (((uint64_t)TIO_NASID << NASID_SHIFT) + (2ULL << 28))
#define TIOCA1_BASE (((uint64_t)TIO1_NASID << NASID_SHIFT) + (2ULL << 28))
#define PIPE_CFG(fn, reg) (TIOCA_BASE + 0x1010000 + ((fn) << 8) + (reg))
#define PIPE1_CFG(fn, reg) (TIOCA1_BASE + 0x1010000 + ((fn) << 8) + (reg))
#define TIOCA_IO 0x3000000ULL
#define TIOCA_LEGACY 0x8000000ULL
#define FLASH_OFFSET 0x7ff800000ULL
#define FLASH_SIZE (8 * MiB)
#define FLASH_IMAGE 0x200000
/* The XG2N is module 1: entry 0 stays empty, as the launcher writes it. */
#define PRISM_108 "prism,l1-type-code.0=,l1-type-code.1=108"
/* The node's 16550, one register per 8 bytes. */
#define UART 0x7fed40000ULL
#define UART_LSR 0x28

/* The base module's PIC: widget 15, the USB card on head 1, device 2. */
#define PIC_WIDGET (0x800000000ULL + (15ULL << 24))
#define USB_CFG(reg) (PIC_WIDGET + 0x800000 + 0x20000 + 2 * 0x1000 + (reg))
#define USB_HEAD_INT_STATUS (PIC_WIDGET + 0x800000 + 0x100)

static char *tmp_dir;
static char *stub_bios;
static char *log_path;
static unsigned log_serial;

/* @headless: -vga none, which leaves the XG2N's pipe out. */
static QTestState *prism_start_pipe(unsigned code, const char *extra,
                                    bool headless)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u.txt", tmp_dir, log_serial++);
    /* No -smp: the default must already be the four processors. */
    return qtest_initf("-machine prism,l1-type-code.0=,l1-type-code.1=%u "
                       "-m 4096 -d unimp,guest_errors -D %s %s %s", code,
                       log_path, headless ? "-vga none" : "",
                       extra ? extra : "");
}

static void expect_startup_error(const char *machine, const char *args,
                                 const char *text);
static char *make_flash(const char *name, uint8_t seed);

/* Most tests have no use for the pipe, so they start headless. */
static QTestState *prism_start(unsigned code, const char *extra)
{
    return prism_start_pipe(code, extra, true);
}

static void assert_running(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    QDict *status = qdict_get_qdict(reply, "return");

    g_assert_cmpstr(qdict_get_str(status, "status"), ==, "running");
    qobject_unref(reply);
}

static QList *qom_list(QTestState *qts, const char *path)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-list', 'arguments': "
                             "{'path': %s}}", path);
    QList *list = qdict_get_qlist(reply, "return");

    qobject_ref(list);
    qobject_unref(reply);
    return list;
}

static bool has_child(QList *list, const char *name)
{
    for (const QListEntry *e = qlist_first(list); e; e = qlist_next(e)) {
        if (!g_strcmp0(qdict_get_str(qobject_to(QDict, qlist_entry_obj(e)),
                                     "name"), name)) {
            return true;
        }
    }
    return false;
}

static unsigned count_cables(QList *list)
{
    unsigned n = 0;

    for (const QListEntry *e = qlist_first(list); e; e = qlist_next(e)) {
        n += !g_strcmp0(qdict_get_str(qobject_to(QDict, qlist_entry_obj(e)),
                                      "type"), "child<sgi-net-cable>");
    }
    return n;
}

static int64_t qom_get_int(QTestState *qts, const char *path,
                           const char *property)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': %s}}", path, property);
    int64_t value = qnum_get_int(qobject_to(QNum, qdict_get(reply, "return")));

    qobject_unref(reply);
    return value;
}

/* A vector request out of node 0's NI @port; true when a reply came. */
static bool vec_from(QTestState *qts, unsigned port, uint64_t route,
                     uint64_t addr, bool write, uint64_t data, uint64_t *value)
{
    uint64_t parms = VEC_BUSY | VEC_START | 0x1c8ULL << 35 | addr | port << 1 |
                     write;

    qtest_writeq(qts, SHUB_LOCAL_MMR + VEC_STATUS, 0);
    qtest_writeq(qts, SHUB_LOCAL_MMR + VEC_RDDATA, NO_REPLY);
    qtest_writeq(qts, SHUB_LOCAL_MMR + VEC_DATA, data);
    qtest_writeq(qts, SHUB_LOCAL_MMR + VEC_ROUTE, route);
    qtest_writeq(qts, SHUB_LOCAL_MMR + VEC_PARMS, parms);
    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + VEC_PARMS) & VEC_BUSY,
                    ==, 0);
    if (!(qtest_readq(qts, SHUB_LOCAL_MMR + VEC_STATUS) >> 63)) {
        return false;
    }
    if (!write) {
        *value = qtest_readq(qts, SHUB_LOCAL_MMR + VEC_RDDATA);
    }
    return true;
}

/* Out of NI1, whose cable goes to the XG2N node. */
static bool vec(QTestState *qts, uint64_t route, uint64_t addr, bool write,
                uint64_t data, uint64_t *value)
{
    return vec_from(qts, 1, route, addr, write, data, value);
}

/* Number the XG2N node, as the PROM does, over its NI0 cable. */
static void number_xg2n(QTestState *qts)
{
    g_assert_true(vec(qts, ROUTE_END, SHUB_SHUB_ID, true,
                      ID_BASE | (uint64_t)XG2N_NASID << 32, NULL));
}

/* The route from node 0 to TIO 0: NI1, then the XG2N's NI1 (nibble 2). */
#define TIO_ROUTE (ROUTE_END | 2)

/* TIO 1 is at node 0's NI0. Both come out of reset as NASID 1. */
static void number_tio(QTestState *qts)
{
    g_assert_true(vec_from(qts, 0, ROUTE_END, TIO_NODE_ID, true,
                           (uint64_t)TIO1_NASID << 32, NULL));
    g_assert_true(vec(qts, TIO_ROUTE, TIO_NODE_ID, true,
                      (uint64_t)TIO_REVISION << 28 |
                      (uint64_t)TIO_NASID << 32, NULL));
}

static uint8_t reverse_byte(uint8_t v)
{
    v = (v >> 4) | (v << 4);
    v = ((v & 0xcc) >> 2) | ((v & 0x33) << 2);
    return ((v & 0xaa) >> 1) | ((v & 0x55) << 1);
}

static void put_escaped(uint8_t *wire, unsigned *n, uint8_t byte)
{
    if (byte == 0x7e || byte == 0x7d) {
        wire[(*n)++] = 0x7d;
        byte ^= 0x20;
    }
    wire[(*n)++] = byte;
}

/* HDLC-style frame with the L1's CRC, as the PROM sends it. */
static unsigned encode_frame(uint8_t *wire, const uint8_t *payload,
                             unsigned len)
{
    uint16_t crc = 0xffff;
    unsigned n = 0;

    wire[n++] = 0x7e;
    for (unsigned i = 0; i < len; i++) {
        crc ^= reverse_byte(payload[i]) << 8;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
        }
        put_escaped(wire, &n, payload[i]);
    }
    put_escaped(wire, &n, reverse_byte(crc >> 8) ^ 0xff);
    put_escaped(wire, &n, reverse_byte(crc) ^ 0xff);
    wire[n++] = 0x7e;
    return n;
}

/*
 * Send request @command (no arguments) to the L1's 16550 at @uart and expect
 * success and two integers, @first then @second.
 */
static void l1_expect_pair(QTestState *qts, uint64_t uart, uint16_t command,
                           uint32_t first, uint32_t second)
{
    uint8_t request[] = { 5, 0x0f, 0xff, 0xf0, 0x06, command >> 8, command, 0 };
    uint8_t reply[16] = { 0x25, 0, 0, 0, 0, 2 };
    uint8_t wire[64], expect[64];
    unsigned n, expect_len;
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    stl_be_p(reply + 7, first);
    stl_be_p(reply + 12, second);
    n = encode_frame(wire, request, sizeof(request));
    for (unsigned i = 0; i < n; i++) {
        qtest_writeb(qts, uart, wire[i]);
    }
    expect_len = encode_frame(expect, reply, sizeof(reply));
    for (unsigned i = 0; i < expect_len; i++) {
        while (!(qtest_readb(qts, uart + UART_LSR) & 1)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_cmphex(qtest_readb(qts, uart), ==, expect[i]);
    }
    g_assert_cmphex(qtest_readb(qts, uart + UART_LSR) & 1, ==, 0);
}

static void test_children_and_processors(void)
{
    QTestState *qts = prism_start('l', NULL);
    g_autoptr(QList) machine = qom_list(qts, "/machine");
    g_autoptr(QList) base = qom_list(qts, "/machine/node0");
    g_autoptr(QList) xg2n = qom_list(qts, "/machine/node1");

    g_assert_true(has_child(machine, "pic"));
    /* A ring of the two nodes and the two TIOs. */
    g_assert_cmpuint(count_cables(machine), ==, 4);
    /* Two processors on each node, and the XG2N's L1 counts its own. */
    g_assert_true(has_child(base, "cpu0"));
    g_assert_true(has_child(base, "cpu1"));
    g_assert_false(has_child(base, "cpu2"));
    g_assert_true(has_child(xg2n, "cpu0"));
    g_assert_true(has_child(xg2n, "cpu1"));
    g_assert_false(has_child(xg2n, "cpu2"));
    g_assert_cmpint(qom_get_int(qts, "/machine/node1-l1", "cpus"), ==, 2);
    qtest_quit(qts);
}

/* Both L1s are in rack 1, partition 0, bays 1 and 2, whatever -global says. */
static void test_l1_places_and_partition(void)
{
    QTestState *qts = prism_start('l', "-global sgi-l1-sn2.partition=1");

    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *path = g_strdup_printf("/machine/node%u-l1", i);

        g_assert_cmpint(qom_get_int(qts, path, "partition"), ==, 0);
        g_assert_cmpint(qom_get_int(qts, path, "rack"), ==, 1);
        g_assert_cmpint(qom_get_int(qts, path, "bay"), ==, i + 1);
    }
    qtest_quit(qts);
}

/* The XG2N's L1 answers the chosen letter, and the base module's keeps 'O'. */
static void test_l1_letters(void)
{
    static const unsigned codes[] = { 'l', '^', 'b' };

    for (unsigned i = 0; i < ARRAY_SIZE(codes); i++) {
        QTestState *qts = prism_start(codes[i], NULL);

        l1_expect_pair(qts, GLOBAL(0) + UART, 0x0013, 0, 'O');
        l1_expect_pair(qts, GLOBAL(0) + UART, 0x0003, 1 << 6 | 1, 'O');
        number_xg2n(qts);
        g_assert_cmphex(qtest_readq(qts, GLOBAL(XG2N_NASID) + SHUB_SCRATCH2),
                        ==, 1ULL << 26 | 2 << 20 | 0x6c);
        l1_expect_pair(qts, GLOBAL(XG2N_NASID) + UART, 0x0013, 0, codes[i]);
        l1_expect_pair(qts, GLOBAL(XG2N_NASID) + UART, 0x0003, 1 << 6 | 2,
                       codes[i]);
        qtest_quit(qts);
    }
}

/* The TIO is on the XG2N node's NI1, and corelet 2 of it holds the TIOCA. */
static void test_tio_on_the_cable(void)
{
    QTestState *qts = prism_start('l', NULL);
    const uint64_t window = (uint64_t)TIO_NASID << NASID_SHIFT;
    uint64_t v = 0;

    number_xg2n(qts);
    /* Node 0's NI1 reaches the XG2N node, whose NI1 carries the TIO. */
    g_assert_true(vec(qts, TIO_ROUTE, TIO_IDENTITY, false, 0, &v));
    g_assert_cmphex(v, ==, TIO_IDENTITY_WORD | ARRIVED_AT_PORT1);
    /* The other way round the ring: TIO 1, then its port 0 to TIO 0's. */
    g_assert_true(vec_from(qts, 0, ROUTE_END, TIO_IDENTITY, false, 0, &v));
    g_assert_cmphex(v, ==, TIO_IDENTITY_WORD | ARRIVED_AT_PORT1);
    g_assert_true(vec_from(qts, 0, ROUTE_END | 1, TIO_IDENTITY, false, 0, &v));
    g_assert_cmphex(v, ==, TIO_IDENTITY_WORD);
    /* The XG2N node's own route end is its chip word, not a TIO. */
    g_assert_true(vec(qts, ROUTE_END, TIO_IDENTITY, false, 0, &v));
    g_assert_cmphex((v >> 12) & 0xffff, !=, 0x4422);
    /* Not yet numbered: both hold NASID 1, which so reaches neither. */
    g_assert_cmpuint(qtest_readq(qts, GLOBAL(TIO_NASID) + TIO_IDENTITY), !=,
                     TIO_IDENTITY_WORD);
    number_tio(qts);
    g_assert_cmphex(qtest_readq(qts, GLOBAL(TIO_NASID) + TIO_IDENTITY), ==,
                    TIO_IDENTITY_WORD);
    g_assert_cmphex(qtest_readq(qts, GLOBAL(TIO1_NASID) + TIO_IDENTITY), ==,
                    TIO_IDENTITY_WORD);
    /* Each TIO's TIOCA answers its ID word on corelet 2. */
    g_assert_cmphex(qtest_readq(qts, window + (2ULL << 28)), ==,
                    0xe020ULL << 12 | 0x24 << 1 | 1);
    g_assert_cmphex(qtest_readq(qts, TIOCA1_BASE), ==,
                    0xe020ULL << 12 | 0x24 << 1 | 1);
    /* The other corelets hold nothing and read an ID word of 0. */
    for (unsigned n = 0; n < 4; n += n == 1 ? 2 : 1) {
        g_assert_cmphex(qtest_readq(qts, window + ((uint64_t)n << 28)), ==, 0);
    }
    assert_running(qts);
    qtest_quit(qts);
}

/* The default: the XG2N's pipe, fitted without being asked for. */
static void start_with_pipe(QTestState **qts)
{
    *qts = prism_start_pipe('l', NULL, false);
    number_xg2n(*qts);
    number_tio(*qts);
}

/* The pipe is device 0 of the TIOCA's bus tioca-pci, and -vga none omits it. */
static void test_pipe_by_default_not_headless(void)
{
    const char *want = "bus: tioca-pci";
    QTestState *qts;
    char *tree, *bus, *card;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    qts = prism_start_pipe('l', NULL, false);
    tree = qtest_hmp(qts, "info qtree");
    bus = strstr(tree, want);
    g_assert_nonnull(bus);
    card = strstr(bus, "dev: ati-r300, id");
    g_assert_nonnull(card);
    g_assert_nonnull(strstr(card, "addr = 00.0"));
    g_assert_nonnull(strstr(bus, "dev: ati-r300-secondary, id"));
    g_free(tree);
    qtest_quit(qts);

    qts = prism_start_pipe('l', NULL, true);
    tree = qtest_hmp(qts, "info qtree");
    bus = strstr(tree, want);
    g_assert_nonnull(bus);
    /* Nothing sits on the bus: the next device is not below it. */
    g_assert_null(strstr(bus, "dev: ati-r300"));
    g_free(tree);
    qtest_quit(qts);
}

/* A -device on the named bus is judged by the catalogue and takes its facts. */
static void test_pipe_device_and_refusals(void)
{
    char *flash, *flash1, *args, *refuse;
    QTestState *qts;
    unsigned cap;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    qts = prism_start_pipe('l', "-device ati-r300,bus=tioca-pci,addr=0,"
                           "product=x2", true);
    number_xg2n(qts);
    number_tio(qts);
    /* The slot's facts fill in: both functions, AGP, 128 MiB BAR 0. */
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0)), ==, 0x4e4b1002);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 0)), ==, 0x4e6b1002);
    cap = qtest_readl(qts, PIPE_CFG(0, 0x34)) & 0xff;
    g_assert_cmphex(qtest_readw(qts, PIPE_CFG(0, cap)) & 0xff, ==, 2);
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0x10)), ==, 0xf8000008);
    qtest_quit(qts);

    /* The R420 the slot offers and fits by default: the same facts. */
    qts = prism_start_pipe('l', "-device ati-r300,bus=tioca-pci,addr=0,"
                           "product=x3", true);
    number_xg2n(qts);
    number_tio(qts);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0)), ==, 0x4a4d1002);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 0)), ==, 0x4a6d1002);
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0x10)), ==, 0xf8000008);
    qtest_quit(qts);

    /* Outside qtest the machine wants both flash stores. */
    flash = make_flash("pipe-flash0.bin", 0);
    flash1 = make_flash("pipe-flash1.bin", 0);
    args = g_strdup_printf(
        "-blockdev driver=file,filename=%s,node-name=f0 "
        "-blockdev driver=file,filename=%s,node-name=f1 "
        "-machine node0-flash=f0,node1-flash=f1 -vga none -device "
        "ati-r300,bus=tioca-pci,", flash, flash1);
    refuse = g_strdup_printf("%saddr=1", args);
    expect_startup_error(PRISM_108, refuse,
                         "has no graphics slot at bus=tioca-pci,addr=1");
    g_free(refuse);
    refuse = g_strdup_printf("%saddr=0,product=x1", args);
    expect_startup_error(PRISM_108, refuse,
                         "does not offer ati-r300 product=x1");
    g_free(refuse);
    refuse = g_strdup_printf("%saddr=0,product=x2,vram-mib=256", args);
    expect_startup_error(PRISM_108, refuse,
                         "does not offer ati-r300 product=x2 with "
                         "vram-mib=256");
    g_free(refuse);
    refuse = g_strdup_printf("%saddr=0,product=x3,vram-mib=256", args);
    expect_startup_error(PRISM_108, refuse,
                         "does not offer ati-r300 product=x3 with "
                         "vram-mib=256");
    g_free(refuse);
    refuse = g_strdup_printf("%saddr=0,product=x3,monitor=vga", args);
    expect_startup_error(PRISM_108, refuse, "monitor=vga");
    g_free(refuse);
    refuse = g_strdup_printf("%saddr=0,product=x2,monitor=dvi", args);
    expect_startup_error(PRISM_108, refuse,
                         "does not offer ati-r300 product=x2 with "
                         "monitor=dvi");
    g_free(refuse);
    g_free(args);
    g_unlink(flash);
    g_unlink(flash1);
    g_free(flash);
    g_free(flash1);
}

/* A pipe on each TIO's TIOCA: two cards, two buses, two interrupts. */
static void test_two_pipes(void)
{
    static const uint64_t cfg[] = { PIPE_CFG(0, 0), PIPE1_CFG(0, 0) };
    static const uint64_t tioca[] = { TIOCA_BASE, TIOCA1_BASE };
    QTestState *qts;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    qts = prism_start_pipe('b', "-device ati-r300,bus=tioca-pci,addr=0,"
                           "product=x3 -device ati-r300,bus=tioca1-pci,addr=0,"
                           "product=x3", true);
    number_xg2n(qts);
    number_tio(qts);
    for (unsigned i = 0; i < 2; i++) {
        g_assert_cmphex(qtest_readl(qts, cfg[i]), ==, 0x4a4d1002);
        g_assert_cmphex(qtest_readl(qts, cfg[i] + 0x100), ==, 0x4a6d1002);
        qtest_writel(qts, cfg[i] + 0x10, 0x10000000);
        qtest_writel(qts, cfg[i] + 0x18, 0x100000);
        qtest_writew(qts, cfg[i] + 4, 6);
        qtest_writeq(qts, tioca[i] + 0x78, 0);
        qtest_writeq(qts, tioca[i] + 0x38,
                     (0x41ULL + i) << 56 | (0x300000 + 8 * i));
        /* Scratch register 0, in the legacy window: a value a card. */
        qtest_writel(qts, tioca[i] + TIOCA_LEGACY + 0x100000 + 0x15e0, i + 1);
    }
    for (unsigned i = 0; i < 2; i++) {
        uint64_t reg = tioca[i] + TIOCA_LEGACY + 0x100000;

        g_assert_cmphex(qtest_readl(qts, reg + 0x15e0), ==, i + 1);
        /* The software interrupt: only this card's vector is stored. */
        qtest_writel(qts, reg + 0x040, 1 << 25);
        qtest_writel(qts, reg + 0x044, 1 << 26);
        qtest_clock_step(qts, 10 * 1000 * 1000);
        g_assert_cmphex(qtest_readq(qts, 0x3000300000ULL), ==, 0x41ULL << 56);
        g_assert_cmphex(qtest_readq(qts, 0x3000300008ULL), ==,
                        i ? 0x42ULL << 56 : 0);
    }
    assert_running(qts);
    qtest_quit(qts);

    /* The second alone, which leaves the first slot empty. */
    qts = prism_start_pipe('b', "-device ati-r300,bus=tioca1-pci,addr=0,"
                           "product=x3", true);
    number_xg2n(qts);
    number_tio(qts);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE1_CFG(0, 0)), ==, 0x4a4d1002);
    qtest_quit(qts);
}

/* The R420 pipe's two functions and what the PROM reads of them. */
static void test_graphics_pipe(void)
{
    QTestState *qts;
    unsigned cap;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    start_with_pipe(&qts);
    /* Function 0: 1002:4a4d, revision 0x80, class 0x030000, multifunction. */
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0)), ==, 0x4a4d1002);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 8)) >> 8, ==, 0x030000);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 8)) & 0xff, ==, 0x80);
    g_assert_cmphex((qtest_readl(qts, PIPE_CFG(0, 0xc)) >> 16) & 0xff, ==,
                    0x80);
    /*
     * Function 1: 1002:4a6d, revision 0x80, display class, a 128 MiB and a
     * 64 KiB BAR.
     */
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 0)), ==, 0x4a6d1002);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 8)) >> 8, ==, 0x038000);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 8)) & 0xff, ==, 0x80);
    qtest_writel(qts, PIPE_CFG(1, 0x10), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 0x10)), ==, 0xf8000008);
    qtest_writel(qts, PIPE_CFG(1, 0x14), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 0x14)), ==, 0xffff0000);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(2, 0)), ==, 0xffffffff);
    /* The capability the PROM looks for: ID 2, status bits 3 and 1 set. */
    g_assert_cmphex(qtest_readw(qts, PIPE_CFG(0, 6)) & 0x10, ==, 0x10);
    cap = qtest_readl(qts, PIPE_CFG(0, 0x34)) & 0xff;
    g_assert_cmphex(cap, ==, 0x58);
    /* It heads the list; power management at 0x50 ends it. */
    g_assert_cmphex(qtest_readw(qts, PIPE_CFG(0, cap)), ==, 0x5002);
    g_assert_cmphex(qtest_readw(qts, PIPE_CFG(0, 0x50)), ==, 0x0001);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0x2c)), ==, 0x4a4d1002);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, cap + 4)) & 0xa, ==, 0xa);
    qtest_writel(qts, PIPE_CFG(0, cap + 8), 0x7d006322);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, cap + 8)), ==, 0x7d006302);
    /* BAR 0 sizes as 128 MiB, prefetchable. */
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0x10)), ==, 0xf8000008);
    /* With decode on, colour text mode answers at 0x3d4 and 0xb8000. */
    qtest_writew(qts, PIPE_CFG(0, 4), 7);
    qtest_writeb(qts, TIOCA_BASE + TIOCA_IO + 0x3d4, 0x0e);
    qtest_writeb(qts, TIOCA_BASE + TIOCA_IO + 0x3d5, 0x12);
    qtest_writeb(qts, TIOCA_BASE + TIOCA_IO + 0x3d4, 0x0e);
    g_assert_cmphex(qtest_readb(qts, TIOCA_BASE + TIOCA_IO + 0x3d5), ==, 0x12);
    qtest_writew(qts, TIOCA_BASE + TIOCA_LEGACY + 0xb8000, 0x0741);
    g_assert_cmphex(qtest_readw(qts, TIOCA_BASE + TIOCA_LEGACY + 0xb8000), ==,
                    0x0741);
    assert_running(qts);
    qtest_quit(qts);
}


/* Node RAM as the processors and the TIO's DMA see it, per NASID. */
#define RAM(nasid, off) (0x3000000000ULL + \
                         ((uint64_t)(nasid) << NASID_SHIFT) + (off))
/* A coretalk address: the NASID sits at bit 40, not 38. */
#define CORETALK(nasid, off) (((uint64_t)(nasid) << 40) | (off))
#define CA_CONTROL1 0x008
#define CA_CONTROL2 0x010
#define CA_GART_APERATURE 0x028
#define CA_INTA_DEST 0x038
#define CA_ERR_INT_DEST 0x048
#define CA_INT_STATUS 0x050
#define CA_INT_STATUS_ALIAS 0x058
#define CA_MULT_ERROR_ALIAS 0x068
#define CA_INT_MASK 0x078
#define CA_GART_PTR_TABLE 0x200
#define GART_VALID (1ULL << 63)
#define FETCH_ERR (1ULL << 4)
/* INTA, which latches in the status, and its second assertion. */
#define INTA (1ULL << 17)
#define INTA_BITS (INTA | 1ULL << 19)
#define APERTURE 0x80000000ULL
#define APERTURE_PAGE 0x4000ULL
#define GART_TABLE_OFF 0x400000ULL
/* The pipe's registers: BAR 2 where the PROM puts it, via the legacy window. */
#define PIPE_BAR2 0x100000ULL
#define PIPE_REG(off) (TIOCA_BASE + TIOCA_LEGACY + PIPE_BAR2 + (off))

static uint64_t ca_rmw(QTestState *qts, uint64_t off, uint64_t clear,
                       uint64_t set)
{
    uint64_t v = (qtest_readq(qts, TIOCA_BASE + off) & ~clear) | set;

    qtest_writeq(qts, TIOCA_BASE + off, v);
    return v;
}

/* Linux's tioca_gart_init for a 2 GiB aperture of 16 KiB pages. */
static void sgi_agp_gart_init(QTestState *qts)
{
    ca_rmw(qts, CA_CONTROL1, 0, 1ULL << 42);
    ca_rmw(qts, CA_CONTROL2, 3ULL << 32, 0);
    ca_rmw(qts, CA_CONTROL2, 0, 2ULL << 32);
    ca_rmw(qts, CA_CONTROL2, 3ULL << 34, 0);
    qtest_writeq(qts, TIOCA_BASE + CA_INT_STATUS_ALIAS, FETCH_ERR);
    qtest_writeq(qts, TIOCA_BASE + CA_MULT_ERROR_ALIAS, FETCH_ERR);
    ca_rmw(qts, CA_INT_MASK, FETCH_ERR, 0);
    ca_rmw(qts, CA_INT_MASK, INTA_BITS, 0);
    qtest_writeq(qts, TIOCA_BASE + CA_GART_APERATURE, 0x80200007ULL);
    qtest_writeq(qts, TIOCA_BASE + CA_GART_PTR_TABLE,
                 CORETALK(0, GART_TABLE_OFF) | 1);
}

/* Aperture page @index maps the 16 KiB at @nasid's offset @off. */
static void gart_map(QTestState *qts, unsigned index, unsigned nasid,
                     uint64_t off)
{
    qtest_writeq(qts, RAM(0, GART_TABLE_OFF + 8ULL * index),
                 GART_VALID | CORETALK(nasid, off) >> 12);
}

static void pipe_wr(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, PIPE_REG(off), v);
}

static uint32_t pipe_rd(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, PIPE_REG(off));
}

/* The card's registers, as radeon's R300 start-up reaches them. */
#define R_GEN_INT_CNTL 0x040
#define R_GEN_INT_STATUS 0x044
#define R_RBBM_SOFT_RESET 0x0f0
#define R_CP_RB_BASE 0x700
#define R_CP_RB_CNTL 0x704
#define R_CP_RB_RPTR 0x710
#define R_CP_RB_RPTR_WR 0x71c
#define R_CP_RB_WPTR 0x714
#define R_CP_IB_BASE 0x738
#define R_CP_CSQ_CNTL 0x740
#define R_SCRATCH_REG0 0x15e0
#define RB_NO_UPDATE (1u << 27)
#define RB_RPTR_WR_ENA (1u << 31)
#define PACKET0(reg, n) (((reg) >> 2) | ((n) << 16))

/* Revision A parts get this after each table update; Linux reads it back. */
static void ca_flush_rev_a(QTestState *qts)
{
    uint64_t v;

    ca_rmw(qts, CA_CONTROL2, 3ULL << 32, 0);
    ca_rmw(qts, CA_CONTROL2, 0, 1ULL << 36);
    ca_rmw(qts, CA_CONTROL2, 0, 2ULL << 32);
    v = qtest_readq(qts, TIOCA_BASE + CA_CONTROL2);
    g_assert_cmphex(v >> 32 & 3, ==, 2);
    g_assert_cmphex(v >> 34 & 3, ==, 0);
}

/* Pin levels of a DDC pad: SDA and SCL driven low or released. */
static void ddc_set(QTestState *qts, uint32_t pad, bool sda_low, bool scl_low)
{
    qtest_writel(qts, PIPE_REG(pad),
                 (sda_low ? 1 << 16 : 0) | (scl_low ? 1 << 17 : 0));
}

/* Clock out address 0x50 for writing on a DDC pad: does a slave answer? */
static bool ddc_acks(QTestState *qts, uint32_t pad)
{
    bool ack;

    ddc_set(qts, pad, true, false);
    ddc_set(qts, pad, true, true);
    for (int i = 7; i >= 0; i--) {
        bool low = !(0xa0 >> i & 1);

        ddc_set(qts, pad, low, true);
        ddc_set(qts, pad, low, false);
        ddc_set(qts, pad, low, true);
    }
    ddc_set(qts, pad, false, true);
    ddc_set(qts, pad, false, false);
    ack = !(qtest_readl(qts, PIPE_REG(pad)) & 0x100);
    ddc_set(qts, pad, false, true);
    ddc_set(qts, pad, true, true);
    ddc_set(qts, pad, true, false);
    ddc_set(qts, pad, false, false);
    return ack;
}

/*
 * The X3's monitor is on its first DVI-I connector. The DAC whose comparator
 * reads set is the one the driver expects there: the primary DAC by the
 * option ROM's table, the second DAC by the guess a driver makes without one.
 */
static void test_monitor_connector(void)
{
    g_autofree char *rom = NULL;
    g_autofree uint8_t *image = g_malloc0(2 * KiB);
    int fd;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    fd = g_file_open_tmp("sgi-prism-rom-XXXXXX", &rom, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, 2 * KiB), ==, 2 * KiB);
    close(fd);

    for (int with_rom = 0; with_rom < 2; with_rom++) {
        g_autofree char *args = g_strdup_printf(
            "-device ati-r300,bus=tioca-pci,addr=0,product=x3%s%s",
            with_rom ? ",romfile=" : "", with_rom ? rom : "");
        QTestState *qts = prism_start_pipe('b', args, true);

        number_xg2n(qts);
        number_tio(qts);
        qtest_writel(qts, PIPE_CFG(0, 0x10), 0x10000000);
        qtest_writel(qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
        qtest_writew(qts, PIPE_CFG(0, 4), 6);
        g_assert_true(ddc_acks(qts, 0x64));
        g_assert_false(ddc_acks(qts, 0x60));
        /* DAC_CNTL and DAC_CNTL2: comparator on, then its output. */
        pipe_wr(qts, 0x58, 1u << 3);
        g_assert_cmphex(pipe_rd(qts, 0x58) & (1u << 7), ==,
                        with_rom ? 1u << 7 : 0);
        pipe_wr(qts, 0x7c, 1u << 7);
        g_assert_cmphex(pipe_rd(qts, 0x7c) & (1u << 10), ==,
                        with_rom ? 0 : 1u << 10);
        qtest_quit(qts);
    }
    g_unlink(rom);
}

/*
 * Ring and indirect buffer sit in the AGP aperture as radeon puts them, so
 * the command processor fetches through the table Linux's sgi-agp programmed.
 */
static void test_agp_dma_through_the_gart(void)
{
    const uint64_t vector_a = 0x41ULL << 56, vector_err = 0x35ULL << 56;
    QTestState *qts;
    uint32_t ring[4], ib[2];

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    start_with_pipe(&qts);
    /* What the PROM leaves: BAR 2 placed, memory decode and bus mastering. */
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x10000000);
    qtest_writel(qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
    qtest_writew(qts, PIPE_CFG(0, 4), 6);
    sgi_agp_gart_init(qts);
    qtest_writeq(qts, TIOCA_BASE + CA_INTA_DEST,
                 vector_a | CORETALK(0, 0x300000));
    qtest_writeq(qts, TIOCA_BASE + CA_ERR_INT_DEST,
                 vector_err | CORETALK(0, 0x300008));

    /* radeon's first access: a byte at the VGA misc alias, read then stored. */
    g_assert_cmphex(qtest_readb(qts, PIPE_REG(0x3c2)), ==, 0);
    qtest_writeb(qts, PIPE_REG(0x3c2), 0x66);
    assert_running(qts);

    /* With a monitor fitted, both lines of a released DDC pad read high. */
    g_assert_cmphex(qtest_readl(qts, PIPE_REG(0x64)) & 0x300, ==, 0x300);
    /* It is on the X3's first DVI-I connector: the VGA pad reads idle. */
    g_assert_true(ddc_acks(qts, 0x64));
    g_assert_false(ddc_acks(qts, 0x60));

    /* Ring: aperture pages 2 and 3 are RAM on node 0 and on the XG2N. */
    gart_map(qts, 2, 0, 0x600000);
    gart_map(qts, 3, XG2N_NASID, 0x700000);
    gart_map(qts, 4, 0, 0x800000);
    ca_flush_rev_a(qts);
    pipe_wr(qts, R_CP_RB_BASE, APERTURE + 2 * APERTURE_PAGE);
    pipe_wr(qts, R_CP_RB_CNTL, 12 | 8 << 8 | RB_NO_UPDATE | RB_RPTR_WR_ENA);
    pipe_wr(qts, R_CP_CSQ_CNTL, 4u << 28);

    /* A packet whose two data dwords straddle the page, 4094 dwords in. */
    ring[0] = PACKET0(R_SCRATCH_REG0, 1);
    ring[1] = 0x11110000;
    qtest_memwrite(qts, RAM(0, 0x600000 + 4094 * 4), ring, 8);
    ring[2] = 0x22220000;
    qtest_memwrite(qts, RAM(XG2N_NASID, 0x700000), &ring[2], 4);
    pipe_wr(qts, R_CP_RB_RPTR_WR, 4094);
    pipe_wr(qts, R_CP_RB_WPTR, 4097);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_SCRATCH_REG0), ==, 0x11110000);
    g_assert_cmphex(pipe_rd(qts, R_SCRATCH_REG0 + 4), ==, 0x22220000);
    g_assert_cmphex(pipe_rd(qts, R_CP_RB_RPTR), ==, 4097);

    /* An indirect buffer, as radeon's IB test submits one. */
    ib[0] = PACKET0(R_SCRATCH_REG0, 0);
    ib[1] = 0xdeadbeef;
    qtest_memwrite(qts, RAM(0, 0x800000), ib, sizeof(ib));
    ring[0] = PACKET0(R_CP_IB_BASE, 1);
    ring[1] = APERTURE + 4 * APERTURE_PAGE;
    ring[2] = 2;
    qtest_memwrite(qts, RAM(0, 0x600000), ring, 12);
    pipe_wr(qts, R_CP_RB_RPTR_WR, 0);
    pipe_wr(qts, R_CP_RB_WPTR, 3);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_SCRATCH_REG0), ==, 0xdeadbeef);
    g_assert_cmphex(qtest_readq(qts, TIOCA_BASE + CA_INT_STATUS), ==, 0);

    /* The card's INTA reaches the bridge's INTA destination. */
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, 0);
    pipe_wr(qts, R_GEN_INT_CNTL, 1 << 25);
    pipe_wr(qts, R_GEN_INT_STATUS, 1 << 26);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, vector_a);

    /* An invalid entry: the fetch fails, the bridge latches and interrupts. */
    pipe_wr(qts, R_RBBM_SOFT_RESET, 1);
    pipe_wr(qts, R_CP_RB_BASE, APERTURE + 6 * APERTURE_PAGE);
    pipe_wr(qts, R_CP_RB_WPTR, 2);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_CP_RB_RPTR), ==, 0);
    g_assert_cmphex(qtest_readq(qts, TIOCA_BASE + CA_INT_STATUS), ==,
                    FETCH_ERR | INTA);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300008)), ==, vector_err);
    assert_running(qts);
    qtest_quit(qts);
}

/* A head of 40 lines, 32 shown, at 60 Hz: first blank line 13333333 ns in. */
#define FRAME_NS 16666666LL
#define BLANK_NS ((32 * FRAME_NS + 39) / 40)
#define R_CRTC_GEN_CNTL 0x050
#define R_CRTC_V_TOTAL_DISP 0x208
#define R_CRTC_CRNT_FRAME 0x214
#define R_CRTC_OFFSET 0x224
#define INT_VBLANK (1u << 0)
#define INT_SW (1u << 25)
#define INT_SW_FIRE (1u << 26)
/* Slot @n's interrupt trigger and its target, as the TIO decodes them. */
#define TIO_TRIGGER(n) CORETALK(TIO_NASID, 1ULL << 38 | \
                                (0x90001000ULL + 0x100 * (n)))
#define TIO_SLOT_TARGET(n) (GLOBAL(TIO_NASID) + 0x90001080ULL + 0x100 * (n))

/* Step the virtual clock to @ns after the next first blank line. */
static void step_past_blank(QTestState *qts, int64_t ns)
{
    int64_t now = qtest_clock_step(qts, 1);
    int64_t frame = now >= BLANK_NS ? (now - BLANK_NS) / FRAME_NS + 1 : 0;

    qtest_clock_step(qts, frame * FRAME_NS + BLANK_NS + ns - now);
}

/* How many of the four processors have @vector pending; @wait for one. */
static unsigned cpus_with_vector(QTestState *qts, unsigned vector, bool wait)
{
    unsigned n = 0;

    for (unsigned i = 0; i < 100 && !n; i++) {
        for (unsigned cpu = 0; cpu < 4; cpu++) {
            n += irr_has(qts, cpu, vector);
        }
        if (!n && wait) {
            g_usleep(10000);
        } else {
            break;
        }
    }
    return n;
}

/*
 * Vertical-blank and software interrupts on INTA, from status bits to a
 * vector stored per rising edge and delivered to a CPU through the TIO.
 */
static void test_vblank_interrupt(void)
{
    const uint64_t vector_a = 0x41ULL << 56;
    QTestState *qts;
    uint32_t count;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    start_with_pipe(&qts);
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x10000000);
    qtest_writel(qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
    qtest_writew(qts, PIPE_CFG(0, 4), 6);
    qtest_writeq(qts, TIOCA_BASE + CA_INTA_DEST,
                 vector_a | CORETALK(0, 0x300000));
    ca_rmw(qts, CA_INT_MASK, INTA_BITS, 0);

    /* Bit 26 fires bit 25, which the enable turns into one edge. */
    pipe_wr(qts, R_GEN_INT_CNTL, INT_SW);
    pipe_wr(qts, R_GEN_INT_STATUS, INT_SW_FIRE);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, INT_SW);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, vector_a);
    pipe_wr(qts, R_GEN_INT_STATUS, INT_SW);
    qtest_writeq(qts, RAM(0, 0x300000), 0);

    /* A stopped head has no vertical blank. */
    pipe_wr(qts, R_GEN_INT_CNTL, INT_VBLANK);
    g_assert_cmpuint(pipe_rd(qts, R_CRTC_CRNT_FRAME), ==, 0);
    qtest_clock_step(qts, 3 * FRAME_NS);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, 0);

    /* A running one raises it at its first blank line, not before. */
    pipe_wr(qts, R_CRTC_V_TOTAL_DISP, 31 << 16 | 39);
    pipe_wr(qts, R_CRTC_GEN_CNTL, 1 << 25);
    step_past_blank(qts, -1000);
    /* Neither the frames that passed before the head ran, nor this one's. */
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, 0);
    count = pipe_rd(qts, R_CRTC_CRNT_FRAME);
    step_past_blank(qts, 1000);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, INT_VBLANK);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, vector_a);
    /* The counter steps where the frame wraps. */
    g_assert_cmpuint(pipe_rd(qts, R_CRTC_CRNT_FRAME), ==, count);
    qtest_clock_step(qts, FRAME_NS - BLANK_NS);
    g_assert_cmpuint(pipe_rd(qts, R_CRTC_CRNT_FRAME), ==, count + 1);

    /* Unacknowledged, the line stays up: no second edge, no second store. */
    qtest_writeq(qts, RAM(0, 0x300000), 0);
    qtest_clock_step(qts, 3 * FRAME_NS);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, 0);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, INT_VBLANK);
    /* A write of other bits leaves it, a write of one clears it. */
    pipe_wr(qts, R_GEN_INT_STATUS, INT_SW);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, INT_VBLANK);
    pipe_wr(qts, R_GEN_INT_STATUS, INT_VBLANK);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, 0);
    /* The next frame is a new edge. */
    step_past_blank(qts, 1000);
    g_assert_cmphex(qtest_readq(qts, RAM(0, 0x300000)), ==, vector_a);

    /* A radeon flip: locked store, update pending until the unlock. */
    pipe_wr(qts, R_CRTC_OFFSET, 0x1000 | 1u << 31);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET), ==, 0x1000 | 3u << 30);
    step_past_blank(qts, 1000);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET) >> 30, ==, 3);
    pipe_wr(qts, R_CRTC_OFFSET, 0x1000);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET), ==, 0x1000 | 1u << 30);
    step_past_blank(qts, -1000);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET), ==, 0x1000 | 1u << 30);
    step_past_blank(qts, 1000);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET), ==, 0x1000);

    /* With the enable clear nothing is raised. */
    pipe_wr(qts, R_GEN_INT_STATUS, INT_VBLANK);
    pipe_wr(qts, R_GEN_INT_CNTL, 0);
    qtest_clock_step(qts, 5 * FRAME_NS);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, 0);

    /* Through the TIO: slot 5's trigger stores the vector as a CPU's. */
    qtest_writeq(qts, TIO_SLOT_TARGET(5), 0);
    qtest_writeq(qts, TIOCA_BASE + CA_INTA_DEST,
                 0x45ULL << 56 | TIO_TRIGGER(5));
    g_assert_cmpuint(cpus_with_vector(qts, 0x45, false), ==, 0);
    pipe_wr(qts, R_GEN_INT_CNTL, INT_VBLANK);
    step_past_blank(qts, 1000);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, INT_VBLANK);
    g_assert_cmpuint(cpus_with_vector(qts, 0x45, true), ==, 1);
    assert_running(qts);
    qtest_quit(qts);
}

#define R_CRTC_STATUS 0x05c

/* A pipe with head 1 running (40 lines, 32 shown). A CRTC_STATUS read pumps. */
static void start_running_head(QTestState **qts)
{
    start_with_pipe(qts);
    qtest_writel(*qts, PIPE_CFG(0, 0x10), 0x10000000);
    qtest_writel(*qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
    qtest_writew(*qts, PIPE_CFG(0, 4), 6);
    pipe_wr(*qts, R_CRTC_V_TOTAL_DISP, 31 << 16 | 39);
    pipe_wr(*qts, R_CRTC_GEN_CNTL, 1 << 25);
}

/* A timed register must see the clock at the access, after an idle gap. */
static void test_vblank_enable_after_a_gap(void)
{
    QTestState *qts;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    start_running_head(&qts);
    pipe_rd(qts, R_CRTC_STATUS);
    qtest_clock_step(qts, 3 * FRAME_NS);
    step_past_blank(qts, -1000);
    /* The first blank line since the enable is the next one, not an old one. */
    pipe_wr(qts, R_GEN_INT_CNTL, INT_VBLANK);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, 0);
    step_past_blank(qts, 1000);
    g_assert_cmphex(pipe_rd(qts, R_GEN_INT_STATUS), ==, INT_VBLANK);
    qtest_quit(qts);
}

/* The pending flag ends at the first blank line after the unlock. */
static void test_flip_flag_after_a_gap(void)
{
    QTestState *qts;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    start_running_head(&qts);
    pipe_wr(qts, R_CRTC_OFFSET, 0x1000 | 1u << 31);
    pipe_rd(qts, R_CRTC_STATUS);
    qtest_clock_step(qts, 5 * FRAME_NS);
    /* The unlock is five frames after the lock, and starts the wait afresh. */
    pipe_wr(qts, R_CRTC_OFFSET, 0x1000);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET), ==, 0x1000 | 1u << 30);
    /* Read long after the unlock, the first read sees the blank line pass. */
    qtest_clock_step(qts, 5 * FRAME_NS);
    g_assert_cmphex(pipe_rd(qts, R_CRTC_OFFSET), ==, 0x1000);
    qtest_quit(qts);
}

/* A translation entry as the PROM stores it: valid, corelet, target GiB. */
#define TIO_ITTE(i) (GLOBAL(TIO_NASID) + 0xb0008800ULL + 8 * (i))
#define ITTE_VALUE(corelet, gib) (0x10000ULL | (corelet) << 12 | (gib))
/* CPU physical address of big window @w at @off, on the TIO. */
#define BIG(w, off) (((uint64_t)TIO_NASID << NASID_SHIFT) + \
                     ((uint64_t)(w) << 30) + (off))
#define R_MC_LOCATION 0x148

#ifndef _WIN32
/* The default pipe, its registers mapped, with a display-shm socket. */
static QTestState *start_viewed_pipe(const char *sock)
{
    g_autofree char *args = g_strdup_printf("-device display-shm,path=%s",
                                            sock);

    return prism_start_pipe('l', args, false);
}

static void map_pipe(QTestState *qts)
{
    number_xg2n(qts);
    number_tio(qts);
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x10000000);
    qtest_writel(qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
    qtest_writew(qts, PIPE_CFG(0, 4), 6);
}

/* 1024 by 768 at 32 bits on CRTC1 (head 0) or CRTC2. */
static void set_mode(QTestState *qts, unsigned crtc)
{
    unsigned bank = crtc * 0x100;

    pipe_wr(qts, 0x23c + bank, 0);                  /* DISPLAY_BASE_ADDR */
    pipe_wr(qts, 0x224 + bank, 0);                  /* CRTC_OFFSET */
    pipe_wr(qts, 0x22c + bank, 0x80 << 16 | 0x80);  /* CRTC_PITCH */
    pipe_wr(qts, 0x200 + bank, (1344 / 8 - 1) | (1024 / 8 - 1) << 16);
    pipe_wr(qts, 0x208 + bank, (806 - 1) | (768 - 1) << 16);
    pipe_wr(qts, crtc ? 0x3f8 : 0x50, 1 << 25 | 1 << 24 | 6 << 8);
}

static unsigned heads_present(Viewer *v)
{
    unsigned n = 0;

    v_drain(v, V_QUIET_MS);
    for (unsigned h = 0; h < V_HEADS; h++) {
        n += v->head[h].present;
    }
    return n;
}

static void wait_for_mode(Viewer *v, unsigned head)
{
    gint64 end = g_get_monotonic_time() + V_WAIT_MS * 1000;

    while (!v->head[head].present || v->head[head].width != 1024) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        v_pump(v, 10);
    }
    g_assert_cmpuint(v->head[head].height, ==, 768);
}

/* A frame for an earlier request; the guest's retraces need virtual time. */
static bool take_frame(QTestState *qts, Viewer *v, unsigned head, int tries)
{
    VFrame f;

    while (tries--) {
        qtest_clock_step(qts, FRAME_NS);
        if (v_frame(v, &f, 100)) {
            g_assert_cmpuint(f.head, ==, head);
            v_release(v, &f);
            return true;
        }
    }
    return false;
}

/* A viewer lists the second head only once the guest uses CRTC2. */
static void test_heads_appear_with_use(void)
{
    static const unsigned crtc_regs[] = {
        0x50, 0x200, 0x208, 0x3f8, 0x300, 0x308,
    };
    g_autofree char *sock = g_build_filename(tmp_dir, "d.sock", NULL);
    QTestState *qts;
    Viewer *v;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    qts = start_viewed_pipe(sock);
    map_pipe(qts);
    for (unsigned i = 0; i < ARRAY_SIZE(crtc_regs); i++) {
        g_assert_cmphex(pipe_rd(qts, crtc_regs[i]), ==, 0);
    }
    v = v_open(sock, (VOpts) { .credit = 1 });
    g_assert_cmpuint(heads_present(v), ==, 1);
    g_assert_true(v->head[0].present);
    /* Before a mode set, head 0 is the VGA core's text. */
    for (int i = 0; i < 1000 && v->head[0].width != 720; i++) {
        v_pump(v, 10);
    }
    g_assert_cmpuint(v->head[0].width, ==, 720);
    g_assert_cmpuint(v->head[0].height, ==, 400);

    set_mode(qts, 0);
    wait_for_mode(v, 0);
    g_assert_cmpuint(v->head[0].source_index, ==, 0);
    v_request(v, 0, 1, 0, 0, 0);
    g_assert_true(take_frame(qts, v, 0, 50));
    g_assert_cmpuint(heads_present(v), ==, 1);

    set_mode(qts, 1);
    wait_for_mode(v, 1);
    g_assert_cmpuint(heads_present(v), ==, 2);
    v_request(v, 1, 1, 0, 0, 0);
    g_assert_true(take_frame(qts, v, 1, 50));
    v_close(v);
    qtest_quit(qts);
    unlink(sock);
}
#endif

static unsigned refusals(void)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(log_path, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, "sgi-tio: unsupported"));
             p++) {
            n++;
        }
    }
    return n;
}

/* The five windows radeon's guest was given, reached as the PROM maps them. */
static void test_big_windows_reach_the_pipe(void)
{
    QTestState *qts;
    uint64_t v;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    /* The root windows the guest's firmware reported for NASID 1, corelet 2. */
    g_assert_cmphex(BIG(7, 0x100000), ==, 0x41c0100000ULL);
    g_assert_cmphex(BIG(6, 0), ==, 0x4180000000ULL);
    g_assert_cmphex(BIG(5, 0), ==, 0x4140000000ULL);
    g_assert_cmphex(TIOCA_BASE + TIOCA_IO, ==, 0x4023000000ULL);
    g_assert_cmphex(TIOCA_BASE + TIOCA_LEGACY, ==, 0x4028000000ULL);

    start_with_pipe(&qts);
    /* BAR 0 and BAR 2 where the PROM puts them, memory decode on. */
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x08000000);
    qtest_writel(qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
    qtest_writew(qts, PIPE_CFG(0, 4), 7);

    /* No entry yet: window 7 is refused, and says so. */
    qtest_readb(qts, BIG(7, PIPE_BAR2 + 0x3c2));
    g_assert_cmpuint(refusals(), ==, 1);

    /* The PROM's three entries for this card, stored and read back. */
    qtest_writeq(qts, TIO_ITTE(6), ITTE_VALUE(2, 1));
    qtest_writeq(qts, TIO_ITTE(5), ITTE_VALUE(2, 2));
    qtest_writeq(qts, TIO_ITTE(4), ITTE_VALUE(2, 3));
    g_assert_cmphex(qtest_readq(qts, TIO_ITTE(6)), ==, 0x12001);
    g_assert_cmphex(qtest_readq(qts, TIO_ITTE(5)), ==, 0x12002);
    g_assert_cmphex(qtest_readq(qts, TIO_ITTE(4)), ==, 0x12003);

    /* BAR 2 through window 7: radeon's first byte read, then dwords. */
    g_assert_cmphex(qtest_readb(qts, BIG(7, PIPE_BAR2 + 0x3c2)), ==, 0);
    v = qtest_readl(qts, BIG(7, PIPE_BAR2 + 0xf8));
    g_assert_cmphex(v, ==, 128 * MiB);
    g_assert_cmphex(v, ==, pipe_rd(qts, 0xf8));
    qtest_writel(qts, BIG(7, PIPE_BAR2 + R_MC_LOCATION), 0x7ff00148);
    g_assert_cmphex(qtest_readl(qts, BIG(7, PIPE_BAR2 + R_MC_LOCATION)), ==,
                    0x7ff00148);
    g_assert_cmphex(pipe_rd(qts, R_MC_LOCATION), ==, 0x7ff00148);
    g_assert_cmpuint(refusals(), ==, 1);

    /* BAR 0 through window 7: the uncached 8-byte stores of fbdev. */
    qtest_writeq(qts, BIG(7, 0x08000000 + 0x1000), 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, BIG(7, 0x08000000 + 0x1000)), ==,
                    0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readl(qts, BIG(7, 0x08000000 + 0x1004)), ==,
                    0x01234567);
    g_assert_cmphex(qtest_readb(qts, BIG(7, 0x08000000 + 0x1001)), ==, 0xcd);

    /* Windows 6 and 5 reach bus 0x40000000 and 0x80000000 (entries 5 and 4). */
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x40000000);
    qtest_writeq(qts, BIG(6, 0x2000), 0x1111222233334444ULL);
    g_assert_cmphex(qtest_readq(qts, BIG(6, 0x2000)), ==,
                    0x1111222233334444ULL);
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x80000000);
    qtest_writeq(qts, BIG(5, 0x2000), 0x5555666677778888ULL);
    g_assert_cmphex(qtest_readq(qts, BIG(5, 0x2000)), ==,
                    0x5555666677778888ULL);
    g_assert_cmpuint(refusals(), ==, 1);

    /* Legacy memory and I/O, with no entry: the card's BAR 2 and VGA ports. */
    g_assert_cmphex(qtest_readl(qts, TIOCA_BASE + TIOCA_LEGACY + PIPE_BAR2 +
                                0xf8), ==, 128 * MiB);
    qtest_writeb(qts, TIOCA_BASE + TIOCA_IO + 0x3d4, 0x0e);
    qtest_writeb(qts, TIOCA_BASE + TIOCA_IO + 0x3d5, 0x12);
    qtest_writeb(qts, TIOCA_BASE + TIOCA_IO + 0x3d4, 0x0e);
    g_assert_cmphex(qtest_readb(qts, TIOCA_BASE + TIOCA_IO + 0x3d5), ==, 0x12);

    /* An invalid entry is refused as before; the neighbours stay valid. */
    qtest_writeq(qts, TIO_ITTE(6), 0);
    qtest_readb(qts, BIG(7, PIPE_BAR2 + 0x3c2));
    g_assert_cmpuint(refusals(), ==, 2);
    g_assert_cmphex(qtest_readq(qts, BIG(5, 0x2000)), ==,
                    0x5555666677778888ULL);
    /* Entry 7 serves the high window, which stays refused. */
    qtest_writeq(qts, TIO_ITTE(7), ITTE_VALUE(2, 1));
    qtest_readb(qts, BIG(8, PIPE_BAR2 + 0x3c2));
    g_assert_cmpuint(refusals(), ==, 3);
    assert_running(qts);
    qtest_quit(qts);
}

/*
 * radeon's Mesa client clears a 64 by 64 colour buffer, one point as large as
 * the buffer (the CLEAR command buffer of the engine's cargo tests).
 */
static const uint32_t gtt_clear[] = {
    0x00001380, 0x00000000, 0x0000138a, 0x00000000, 0xc0001000, 0x00000000,
    0x0000138e, 0x00c00040, 0x000110f8, 0x00b405a0, 0x00bbe5df, 0x000213c0,
    0x00000000, 0x00000000, 0x00000000, 0x000013c5, 0x00000001, 0x000013c7,
    0x00000000, 0x000013ca, 0x00000000, 0x000010e9, 0x0000001c, 0x000012f5,
    0x00000000, 0x00001386, 0x00000000, 0x00021381, 0x00000000, 0x00000000,
    0x0000000f, 0x00001394, 0x00000000, 0x00001008, 0x00000000, 0x000013a2,
    0x00000000, 0x000010fa, 0x00ffffff, 0x000110ec, 0x00b405a0, 0x00bbe5df,
    0x00001007, 0x00000000, 0x000012f0, 0x00000000, 0x000010a4, 0x00000000,
    0x000010a8, 0x00000000, 0x000010b0, 0x4b7fffff, 0x000010b1, 0x00000000,
    0x000010ea, 0x2da49525, 0x00000850, 0x00000000, 0x00000887, 0x00010000,
    0x00001087, 0x00060006, 0x0001108c, 0x00060006, 0x00020006, 0x000110ad,
    0x00000000, 0x00000000, 0x0000108e, 0x00000000, 0x00001098, 0x00000000,
    0x000010a2, 0x00000000, 0x000010a3, 0x00000001, 0x000010f4, 0x0000ffff,
    0x00031080, 0x00000000, 0x00000000, 0x3f800000, 0x00000000, 0x00001002,
    0x00000000, 0x00001087, 0x01800180, 0x000008a2, 0x0000ffff, 0x00030888,
    0x43ff7c00, 0x3f820000, 0x43ff7c00, 0x3f820000, 0x00000877, 0xaaaaaaaa,
    0x000008a1, 0x00000000, 0x00010860, 0x00005555, 0x00000005, 0x00010824,
    0x00000003, 0x00000000, 0x00000820, 0x0030045a, 0x000008b4, 0x00100000,
    0x000008b6, 0x00000001, 0x00000880, 0x00000000, 0x00078882, 0x00f00203,
    0x00d10001, 0x01248001, 0x01248001, 0x00f02203, 0x00d10021, 0x01248021,
    0x01248021, 0x000008b7, 0x00000000, 0x000f088c, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x000f08a4, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x000008b5, 0x00000000, 0x00000854, 0x21030003, 0x00000878,
    0xf688f688, 0x0000082c, 0x00000300, 0x000010c4, 0x00000000, 0x000110c0,
    0x00040080, 0x00000000, 0x000010cc, 0x00004000, 0x00001180, 0x00000000,
    0x00001181, 0x00000000, 0x00001182, 0x00000000, 0x00031184, 0x00000000,
    0x00000000, 0x00000000, 0x00400000, 0x00001230, 0x02850000, 0x000011b0,
    0x1c000000, 0x00001270, 0x01840489, 0x000011f0, 0x01000000, 0x000012f6,
    0x00000000, 0x000011ad, 0x00000000, 0x000311a9, 0x00001b00, 0x0000000f,
    0x0000000f, 0x0000000f, 0x00001041, 0x00000000, 0x0000109e, 0x0003aaaa,
    0x0000082d, 0x00000008, 0x0001084d, 0x00000001, 0x00000000, 0xc0083500,
    0x00010031, 0x42000000, 0x42000000, 0x3f000000, 0x3f800000, 0x3e4ccccd,
    0x3ecccccd, 0x3f19999a, 0x3f800000, 0x00001393, 0x0000000a, 0x000013c6,
    0x00000003, 0x000005c8, 0x00020000, 0x00011004, 0x66666666, 0x06666666,
    0x80000000, 0x80000000, 0x80000000, 0x80000000,
};

#define R_MC_AGP_LOCATION 0x14c
#define R_AGP_BASE 0x170
#define R_ZB_DEPTHPITCH 0x4f24
#define SURFACE_SIDE 64
#define SURFACE_BYTES (SURFACE_SIDE * SURFACE_SIDE * 4)
#define CLEAR_COLOUR 0xff336699u
#define SENTINEL_WORD 0xdeadbeefu

static void fill_words(QTestState *qts, uint64_t addr, uint32_t v, size_t n)
{
    g_autofree uint32_t *w = g_new(uint32_t, n);

    for (size_t i = 0; i < n; i++) {
        w[i] = cpu_to_le32(v);
    }
    qtest_memwrite(qts, addr, w, n * 4);
}

/* How many of the @n words at @addr are @v. */
static size_t count_words(QTestState *qts, uint64_t addr, uint32_t v, size_t n)
{
    g_autofree uint32_t *w = g_new(uint32_t, n);
    size_t found = 0;

    qtest_memread(qts, addr, w, n * 4);
    for (size_t i = 0; i < n; i++) {
        found += le32_to_cpu(w[i]) == v;
    }
    return found;
}

/*
 * A draw into a colour buffer in the AGP aperture, as Mesa's readback staging
 * buffer is: the stores go through the bridge's table, onto two nodes. @data
 * is the card's extra options.
 */
static void test_agp_surface_through_the_gart(const void *data)
{
    const char *card = data;
    /* The buffer starts 8 KiB into table page 5, so it spans pages 5 and 6. */
    const uint64_t surface = APERTURE + 5 * APERTURE_PAGE + 0x2000;
    const uint64_t page5 = RAM(0, 0xa00000), page6 = RAM(XG2N_NASID, 0xb00000);
    const uint32_t half = SURFACE_BYTES / 2 / 4;
    uint32_t ring[8], ib[ARRAY_SIZE(gtt_clear)];
    QTestState *qts;

    if (!qtest_has_device("ati-r300")) {
        g_test_skip("ati-r300 is not in this build (it needs HAVE_SGI_GPU)");
        return;
    }
    if (card && !qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = prism_start_pipe('l', card, false);
    number_xg2n(qts);
    number_tio(qts);
    qtest_writel(qts, PIPE_CFG(0, 0x10), 0x10000000);
    qtest_writel(qts, PIPE_CFG(0, 0x18), PIPE_BAR2);
    qtest_writew(qts, PIPE_CFG(0, 4), 6);
    sgi_agp_gart_init(qts);
    /* What r300_mc_program writes: board memory at 0, a 1 GiB window. */
    pipe_wr(qts, R_MC_LOCATION, 0x0fff0000);
    pipe_wr(qts, R_MC_AGP_LOCATION, 0xbfff8000);
    pipe_wr(qts, R_AGP_BASE, APERTURE);

    gart_map(qts, 2, 0, 0x600000);
    gart_map(qts, 4, 0, 0x800000);
    gart_map(qts, 5, 0, 0xa00000);
    gart_map(qts, 6, XG2N_NASID, 0xb00000);
    ca_flush_rev_a(qts);
    pipe_wr(qts, R_CP_RB_BASE, APERTURE + 2 * APERTURE_PAGE);
    pipe_wr(qts, R_CP_RB_CNTL, 12 | 8 << 8 | RB_NO_UPDATE | RB_RPTR_WR_ENA);
    pipe_wr(qts, R_CP_CSQ_CNTL, 4u << 28);

    /* Both pages hold the sentinel, so a store outside the buffer shows. */
    fill_words(qts, page5, SENTINEL_WORD, APERTURE_PAGE / 4);
    fill_words(qts, page6, SENTINEL_WORD, APERTURE_PAGE / 4);

    /* An indirect buffer with the clear aimed at the surface, then a fence. */
    for (unsigned i = 0; i < ARRAY_SIZE(ib); i++) {
        ib[i] = cpu_to_le32(i == 3 ? surface : gtt_clear[i]);
    }
    qtest_memwrite(qts, RAM(0, 0x800000), ib, sizeof(ib));
    ring[0] = cpu_to_le32(PACKET0(R_CP_IB_BASE, 1));
    ring[1] = cpu_to_le32(APERTURE + 4 * APERTURE_PAGE);
    ring[2] = cpu_to_le32(ARRAY_SIZE(ib));
    ring[3] = cpu_to_le32(PACKET0(R_SCRATCH_REG0, 0));
    ring[4] = cpu_to_le32(0xfeed0001);
    qtest_memwrite(qts, RAM(0, 0x600000), ring, 5 * 4);
    pipe_wr(qts, R_CP_RB_RPTR_WR, 0);
    pipe_wr(qts, R_CP_RB_WPTR, 5);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_SCRATCH_REG0), ==, 0xfeed0001);

    /* The first 32 rows are in page 5 from 8 KiB on, the rest in page 6. */
    g_assert_cmpuint(count_words(qts, page5 + 0x2000, CLEAR_COLOUR, half), ==,
                     half);
    g_assert_cmpuint(count_words(qts, page6, CLEAR_COLOUR, half), ==, half);
    /* Nothing before the buffer or after it. */
    g_assert_cmpuint(count_words(qts, page5, SENTINEL_WORD, 0x2000 / 4), ==,
                     0x2000 / 4);
    g_assert_cmpuint(count_words(qts, page6 + 0x2000, SENTINEL_WORD,
                                 0x2000 / 4), ==, 0x2000 / 4);
    g_assert_cmphex(qtest_readq(qts, TIOCA_BASE + CA_INT_STATUS), ==, 0);

    /* Page 6 made invalid: its rows are dropped, page 5's land, no stop. */
    qtest_writeq(qts, RAM(0, GART_TABLE_OFF + 8ULL * 6), 0);
    ca_flush_rev_a(qts);
    fill_words(qts, page5, SENTINEL_WORD, APERTURE_PAGE / 4);
    fill_words(qts, page6, SENTINEL_WORD, APERTURE_PAGE / 4);
    pipe_wr(qts, R_CP_RB_RPTR_WR, 0);
    qtest_memwrite(qts, RAM(0, 0x600000 + 16), (uint32_t[]){
                       cpu_to_le32(0xfeed0002)}, 4);
    pipe_wr(qts, R_CP_RB_WPTR, 5);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_SCRATCH_REG0), ==, 0xfeed0002);
    g_assert_cmpuint(count_words(qts, page5 + 0x2000, CLEAR_COLOUR, half), ==,
                     half);
    g_assert_cmpuint(count_words(qts, page6, SENTINEL_WORD, APERTURE_PAGE / 4),
                     ==, APERTURE_PAGE / 4);
    g_assert_cmphex(qtest_readq(qts, TIOCA_BASE + CA_INT_STATUS), ==,
                    FETCH_ERR);
    /* A page of refused pixels is a repeated error too. */
    g_assert_cmphex(qtest_readq(qts, TIOCA_BASE + CA_MULT_ERROR_ALIAS), ==,
                    FETCH_ERR);

    /* The Z test hides every pixel: the invalid page is never accessed. */
    qtest_writeq(qts, TIOCA_BASE + CA_INT_STATUS_ALIAS, FETCH_ERR);
    qtest_writeq(qts, TIOCA_BASE + CA_MULT_ERROR_ALIAS, FETCH_ERR);
    fill_words(qts, page5, SENTINEL_WORD, APERTURE_PAGE / 4);
    for (unsigned i = 0; i + 2 < ARRAY_SIZE(ib); i++) {
        /* ZB_CNTL and ZB_ZSTENCILCNTL: Z on, never passes. */
        if (le32_to_cpu(ib[i]) == 0x000213c0) {
            ib[i + 1] = cpu_to_le32(2);
            ib[i + 2] = cpu_to_le32(0);
        }
    }
    qtest_memwrite(qts, RAM(0, 0x800000), ib, sizeof(ib));
    pipe_wr(qts, R_ZB_DEPTHPITCH, SURFACE_SIDE);
    pipe_wr(qts, R_CP_RB_RPTR_WR, 0);
    qtest_memwrite(qts, RAM(0, 0x600000 + 16), (uint32_t[]){
                       cpu_to_le32(0xfeed0003)}, 4);
    pipe_wr(qts, R_CP_RB_WPTR, 5);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(pipe_rd(qts, R_SCRATCH_REG0), ==, 0xfeed0003);
    g_assert_cmpuint(count_words(qts, page5, SENTINEL_WORD, APERTURE_PAGE / 4),
                     ==, APERTURE_PAGE / 4);
    g_assert_cmphex(qtest_readq(qts, TIOCA_BASE + CA_INT_STATUS), ==, 0);
    assert_running(qts);
    qtest_quit(qts);
}

/* Headless, the bus is empty and reads all ones. */
static void test_headless_has_no_pipe(void)
{
    QTestState *qts = prism_start('l', NULL);

    number_xg2n(qts);
    number_tio(qts);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(0, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, PIPE_CFG(1, 0)), ==, 0xffffffff);
    qtest_quit(qts);
}

/* A request on a TIO's word link reaches the XG2N's L1 and is answered. */
static void test_tio_l1_link(void)
{
    /* The type reply, then the slab query: 2 + 2 * links fields. */
    static const uint8_t command[] = { 0x13, 0x10, 0x13, 0x10 };
    static const uint8_t fields[] = { 2, 8, 2, 8 };
    uint8_t request[] = { 5, 0x0f, 0xff, 0xf0, 0x06, 0, 0, 0 };

    for (unsigned k = 0; k < ARRAY_SIZE(command); k++) {
        uint64_t link = GLOBAL(k < 2 ? TIO_NASID : TIO1_NASID) + TIO_L1_LINK;
        uint8_t wire[64] = { };
        uint8_t reply[8] = { 0x7e, 0x25, 0, 0, 0, 0, fields[k] };
        QTestState *qts = prism_start('l', NULL);
        unsigned n;

        request[6] = command[k];
        n = encode_frame(wire, request, sizeof(request));
        number_xg2n(qts);
        number_tio(qts);
        for (unsigned i = 0; i < n; i += 8) {
            qtest_writeq(qts, link, ldq_le_p(wire + i));
        }
        for (unsigned t = 0; t < 500 && !qtest_readq(qts, link + 0x180); t++) {
            g_usleep(10000);
        }
        g_assert_cmphex(qtest_readq(qts, link + 0x100), ==, ldq_le_p(reply));
        qtest_quit(qts);
    }
}

static void test_usb_controller(void)
{
    QTestState *qts = prism_start(108, NULL);
    /* Big window 6 mapped to head 1's PCI memory space. */
    const uint64_t big = 0x800000000ULL + (6ULL << 29);
    g_autofree char *mice = NULL;
    g_autofree char *usb = NULL;

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    g_assert_cmphex(qtest_readl(qts, USB_CFG(0)), ==, 0x00351033);
    g_assert_cmphex(qtest_readl(qts, USB_CFG(8)), ==, 0x0c031041);
    g_assert_cmphex((qtest_readl(qts, USB_CFG(0x3c)) >> 8) & 0xff, ==, 1);
    qtest_writel(qts, USB_CFG(0x10), 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, USB_CFG(0x10)), ==, 0xffffff00);
    qtest_writel(qts, USB_CFG(0x10), 0x800000);
    qtest_writel(qts, USB_CFG(4), 2);
    qtest_writeq(qts, SHUB_LOCAL_MMR + 0x1c00188, 0xf06);
    /* HcRevision: OpenHCI 1.0. */
    g_assert_cmphex(qtest_readl(qts, big + 0x800000), ==, 0x10);
    /* HcRhDescriptorA's port count. */
    g_assert_cmpuint(qtest_readl(qts, big + 0x800048) & 0xff, ==, 4);
    /* A root hub status interrupt reaches input 1 of the second head. */
    g_assert_cmphex(qtest_readq(qts, USB_HEAD_INT_STATUS) & 0xff, ==, 0);
    qtest_writel(qts, big + 0x800010, 0x80000040);
    /* Resetting the first port raises it. */
    qtest_writel(qts, big + 0x800054, 0x10);
    g_assert_cmphex(qtest_readq(qts, USB_HEAD_INT_STATUS) & 0xff, ==, 2);
    mice = qtest_hmp(qts, "info mice");
    g_assert_nonnull(strstr(mice, "QEMU HID Tablet"));
    usb = qtest_hmp(qts, "info usb");
    g_assert_nonnull(strstr(usb, "QEMU USB Keyboard"));
    g_assert_null(strstr(usb, "QEMU USB Hub"));
    qtest_quit(qts);
}

static void test_usb_nodefaults(void)
{
    QTestState *qts = prism_start(108, "-nodefaults");
    g_autofree char *mice = qtest_hmp(qts, "info mice");
    g_autofree char *usb = qtest_hmp(qts, "info usb");

    g_assert_null(strstr(mice, "QEMU HID Tablet"));
    g_assert_null(strstr(usb, "QEMU USB"));
    qtest_quit(qts);
}

static char *make_flash(const char *name, uint8_t seed)
{
    g_autofree uint8_t *data = g_malloc(FLASH_SIZE);
    char *path = g_build_filename(tmp_dir, name, NULL);

    memset(data, seed, FLASH_SIZE);
    g_assert_true(g_file_set_contents(path, (char *)data, FLASH_SIZE, NULL));
    return path;
}

/* Each node's flash holds its own store: node0-flash and node1-flash. */
static void test_flash_stores(void)
{
    g_autofree char *f0 = make_flash("flash0.bin", 0xa0);
    g_autofree char *f1 = make_flash("flash1.bin", 0xb1);
    g_autofree char *args = g_strdup_printf(
        "-blockdev driver=file,filename=%s,node-name=f0 "
        "-blockdev driver=file,filename=%s,node-name=f1 "
        "-machine node0-flash=f0,node1-flash=f1", f0, f1);
    QTestState *qts = prism_start('l', args);

    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + FLASH_OFFSET +
                                FLASH_IMAGE), ==, 0xa0a0a0a0a0a0a0a0ULL);
    number_xg2n(qts);
    g_assert_cmphex(qtest_readq(qts, GLOBAL(XG2N_NASID) + FLASH_OFFSET +
                                FLASH_IMAGE), ==, 0xb1b1b1b1b1b1b1b1ULL);
    qtest_quit(qts);
    g_unlink(f0);
    g_unlink(f1);
}

/* Expect a startup failure with this stderr text; a start gets "quit". */
static void expect_startup_error(const char *machine, const char *args,
                                 const char *text)
{
    g_autofree char *cmd = g_strdup_printf("%s -machine %s -display none "
                                           "-S -monitor stdio %s",
                                           getenv("QTEST_QEMU_BINARY"),
                                           machine, args);
    static const char quit[] = "quit\n";
    g_auto(GStrv) argv = NULL;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL;
    g_autoptr(GString) err = g_string_new(NULL);
    char buf[512];
    GPid pid;
    int in_fd, err_fd, status;
    ssize_t n;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL, flags, NULL, NULL,
                                           &pid, &in_fd, NULL, &err_fd, NULL));
    /* A refused start exits first, so a short write is no failure. */
    signal(SIGPIPE, SIG_IGN);
    n = qemu_write_full(in_fd, quit, strlen(quit));
    g_assert_cmpint(n, <=, strlen(quit));
    close(in_fd);
    while ((n = read(err_fd, buf, sizeof(buf))) > 0) {
        g_string_append_len(err, buf, n);
    }
    close(err_fd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_nonnull(strstr(err->str, text));
}

/* A launch that gives no letter, or an empty one, gets the XG2N's own: 'b'. */
static void test_l1_type_code_default(void)
{
    static const char *const machines[] = {
        "prism", "prism,l1-type-code.0=,l1-type-code.1=",
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(machines); i++) {
        QTestState *qts = qtest_initf("-machine %s -vga none", machines[i]);

        number_xg2n(qts);
        l1_expect_pair(qts, GLOBAL(XG2N_NASID) + UART, 0x0013, 0, 'b');
        qtest_quit(qts);
    }
}

static void test_l1_type_code_refusals(void)
{
    /* 99 ('c') is not in the PROM's attach set, so it is refused. */
    expect_startup_error("prism,l1-type-code.0=,l1-type-code.1=99", "",
                         "l1-type-code 99 is not accepted; it must be 108 "
                         "('l'), 94 ('^') or 98 ('b')");
    expect_startup_error("prism,l1-type-code.0=,l1-type-code.1=l", "",
                         "l1-type-code l is not accepted");
    /* Only the XG2N's entry is settable: the base module keeps 'O'. */
    expect_startup_error("prism,l1-type-code.0=108,l1-type-code.1=108", "",
                         "l1-type-code.0 cannot be set");
    expect_startup_error("prism,l1-type-code.0=,l1-type-code.1=108,"
                         "l1-type-code.2=108", "",
                         "l1-type-code.2 cannot be set");
    /* The bare spelling is gone: it would give the name a module's meaning. */
    expect_startup_error("prism,l1-type-code=108", "",
                         "Invalid parameter type for 'l1-type-code', "
                         "expected: array");
}

static void test_refusals(void)
{
    g_autofree char *f0 = make_flash("one.bin", 0);
    g_autofree char *args = NULL;

    expect_startup_error(PRISM_108 ",nodes=3", "",
                         "prism takes 2 node boards, not 3");
    expect_startup_error(PRISM_108 "", "-m 2G",
                         "prism: the machine requires exactly 4 GiB RAM");
    expect_startup_error(PRISM_108 "", "-smp 2",
                         "prism takes 4 processors, not 2");
    expect_startup_error(PRISM_108 "", "-smp 8",
                         "Invalid SMP CPUs 8");
    expect_startup_error(PRISM_108 "",
                         "-numa node,nodeid=0",
                         "NUMA is not supported by this machine-type");
    args = g_strdup_printf("-kernel %s", stub_bios);
    expect_startup_error(PRISM_108 "", args,
                         "prism: direct kernel loading is not supported");
    g_free(args);
    args = g_strdup_printf("-bios %s", stub_bios);
    expect_startup_error(PRISM_108 "", args,
                         "prism: -bios is refused; bind node0-flash and "
                         "node1-flash");
    /* A partition is the machine's, 0 on every L1: there is no way to set. */
    expect_startup_error(PRISM_108 ",partition=1", "",
                         "Property 'prism-machine.partition' not found");
    g_free(args);
    args = g_strdup_printf("-blockdev driver=file,filename=%s,node-name=f0 "
                           "-machine node0-flash=f0", f0);
    expect_startup_error(PRISM_108 "", args,
                         "prism: 1 of 2 boot flashes are bound");
    g_unlink(f0);
}

int main(int argc, char **argv)
{
    g_autofree char *directory = NULL;
    uint8_t stub[4096] = { };
    int ret;

    g_test_init(&argc, &argv, NULL);
    qtest_gpu_software_default();
    directory = g_dir_make_tmp("sgi-prism-test-XXXXXX", NULL);
    g_assert_nonnull(directory);
    tmp_dir = directory;
    stub_bios = g_build_filename(tmp_dir, "stub.bin", NULL);
    g_assert_true(g_file_set_contents(stub_bios, (char *)stub, sizeof(stub),
                                      NULL));

    qtest_add_func("/sgi-prism/children-and-processors",
                   test_children_and_processors);
    qtest_add_func("/sgi-prism/l1/places-and-partition",
                   test_l1_places_and_partition);
    qtest_add_func("/sgi-prism/l1/letters", test_l1_letters);
    qtest_add_func("/sgi-prism/l1/default-letter",
                   test_l1_type_code_default);
    qtest_add_func("/sgi-prism/tio/on-the-cable", test_tio_on_the_cable);
    qtest_add_func("/sgi-prism/tio/l1-link", test_tio_l1_link);
    qtest_add_func("/sgi-prism/usb/controller", test_usb_controller);
    qtest_add_func("/sgi-prism/usb/nodefaults", test_usb_nodefaults);
    qtest_add_func("/sgi-prism/graphics/pipe", test_graphics_pipe);
    qtest_add_func("/sgi-prism/graphics/monitor-connector",
                   test_monitor_connector);
    qtest_add_func("/sgi-prism/graphics/agp-dma-through-the-gart",
                   test_agp_dma_through_the_gart);
    qtest_add_data_func("/sgi-prism/graphics/agp-surface-through-the-gart",
                        NULL, test_agp_surface_through_the_gart);
    qtest_add_data_func("/sgi-prism/graphics/agp-surface-through-the-gart-gpu",
                        "-global ati-r300.x-gpu=on -global "
                        "ati-r300.x-test-gpu=on",
                        test_agp_surface_through_the_gart);
    qtest_add_func("/sgi-prism/graphics/vblank-interrupt",
                   test_vblank_interrupt);
    qtest_add_func("/sgi-prism/graphics/vblank-enable-after-a-gap",
                   test_vblank_enable_after_a_gap);
    qtest_add_func("/sgi-prism/graphics/flip-flag-after-a-gap",
                   test_flip_flag_after_a_gap);
#ifndef _WIN32
    qtest_add_func("/sgi-prism/graphics/heads-appear-with-use",
                   test_heads_appear_with_use);
#endif
    qtest_add_func("/sgi-prism/graphics/big-windows",
                   test_big_windows_reach_the_pipe);
    qtest_add_func("/sgi-prism/graphics/two-pipes", test_two_pipes);
    qtest_add_func("/sgi-prism/graphics/default-and-headless",
                   test_pipe_by_default_not_headless);
    qtest_add_func("/sgi-prism/graphics/device-and-refusals",
                   test_pipe_device_and_refusals);
    qtest_add_func("/sgi-prism/graphics/headless-has-none",
                   test_headless_has_no_pipe);
    qtest_add_func("/sgi-prism/flash-stores", test_flash_stores);
    qtest_add_func("/sgi-prism/refusals/l1-type-code",
                   test_l1_type_code_refusals);
    qtest_add_func("/sgi-prism/refusals/machine", test_refusals);
    ret = g_test_run();
    g_unlink(stub_bios);
    g_free(stub_bios);
    rmdir(directory);
    return ret;
}
