/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Altix 3300 and 3700 Bx2 machine tests. Nodes are numbered by a vector
 * write, as the PROM does.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qemu/units.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-ia64-l1-reboot.h"
#include "sgi-ia64-reset-walk.h"
#include "sgi-test.h"

#define FLASH_BASE 0xffa00000ULL
#define FLASH_SIZE (6 * MiB)
#define FLASH_FILE_SIZE (8 * MiB)
#define LOCAL 0x8000000000ULL
#define GLOBAL 0x800000000ULL
#define NASID_SHIFT 38
#define NODE1_NASID 2
#define NODE_WINDOW(nasid) (GLOBAL + ((uint64_t)(nasid) << NASID_SHIFT))
#define SCRATCH2 0x1101d0100ULL
#define SHUB_ID 0x110060580ULL
#define CHIP_WORD 0x100000000ULL
#define NI_LLP_STAT 0x150000000ULL
#define NI_STRIDE 0x2000ULL
#define VEC_DATA 0x110066000ULL
#define VEC_PARMS 0x110066080ULL
#define VEC_ROUTE 0x110066100ULL
#define VEC_RDDATA 0x110074000ULL
#define VEC_STATUS 0x110074100ULL
#define VEC_START (1ULL << 62)
#define VEC_BUSY (1ULL << 63)
#define ROUTE_END 0xf00000000ULL
#define NO_REPLY 0xdeadbeefdeadbeefULL
#define PROM_FLASH 0x7ff800000ULL
#define UART 0x7fed40000ULL
#define UART_LSR 0x28
#define CACHEABLE 0x3000000000ULL
#define NODE_RAM(nasid) \
    (((uint64_t)(nasid) << NASID_SHIFT) | CACHEABLE)
/* A widget's 16 MiB window in a node's global window, by the node's NASID. */
#define WIDGET(nasid, w) (NODE_WINDOW(nasid) + ((uint64_t)(w) << 24))
#define CFG(nasid, w, dev) (WIDGET(nasid, w) + 0x20000 + (dev) * 0x1000)
#define PIC_HEAD_OFFSET 0x800000ULL
#define IX_BOTTOM 12
#define IX_TOP 13
#define IX_MIDDLE 15
#define MACHINE "altix3000,nodes=2"
#define SIZES "-smp 4 " SGI_UNRESERVED_RAM("4096M")

static char *flash_path[2];
static QTestState *shared_3300;
static QTestState *shared_bx2;

static QTestState *start_with(const char *extra)
{
    QTestState *qts = qtest_initf("-machine %s %s %s", MACHINE, SIZES, extra);

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return qts;
}

static QTestState *shared_start(void)
{
    if (!shared_3300) {
        shared_3300 = start_with("");
    } else {
        qtest_system_reset(shared_3300);
        qtest_qmp_assert_success(shared_3300, "{'execute': 'cont'}");
    }
    return shared_3300;
}

/* Send a vector request out of NI @ni; true when a reply came. */
static bool vec_request_ni(QTestState *qts, unsigned ni, uint64_t route,
                           uint64_t addr, bool write, uint64_t data,
                           uint64_t *value)
{
    uint64_t parms = VEC_BUSY | VEC_START | 0x1c8ULL << 35 | addr | write |
                     ni << 1;

    qtest_writeq(qts, LOCAL + VEC_STATUS, 0);
    qtest_writeq(qts, LOCAL + VEC_RDDATA, NO_REPLY);
    qtest_writeq(qts, LOCAL + VEC_DATA, data);
    qtest_writeq(qts, LOCAL + VEC_ROUTE, route);
    qtest_writeq(qts, LOCAL + VEC_PARMS, parms);
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_PARMS) & VEC_BUSY, ==, 0);
    if (!(qtest_readq(qts, LOCAL + VEC_STATUS) >> 63)) {
        return false;
    }
    *value = qtest_readq(qts, LOCAL + VEC_RDDATA);
    return true;
}

static bool vec_request(QTestState *qts, uint64_t route, uint64_t addr,
                        bool write, uint64_t data, uint64_t *value)
{
    return vec_request_ni(qts, 0, route, addr, write, data, value);
}

/* Number node 1 the way the PROM does: a vector write of its ID word. */
static void number_node1(QTestState *qts)
{
    uint64_t value;

    g_assert_true(vec_request(qts, ROUTE_END, SHUB_ID, true,
                              0x30000000ULL | (uint64_t)NODE1_NASID << 32,
                              &value));
}

static void test_node_identity(void)
{
    QTestState *qts = shared_start();

    /* Rack 1, bay 1, partition 0 and the slab: node 1 is slab 1. */
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH2), ==, 0x0410006c);
    number_node1(qts);
    g_assert_cmphex(qtest_readq(qts, NODE_WINDOW(NODE1_NASID) + SCRATCH2), ==,
                    0x0411006c);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH2), ==, 0x0410006c);
    number_node1(qts);
    g_assert_cmphex(qtest_readq(qts, NODE_WINDOW(NODE1_NASID) + SCRATCH2), ==,
                    0x0411006c);
}

/* Each node's XIO link reaches the IX-brick: bit 13 of the II link status. */
static void test_xio_link_up_on_both_nodes(void)
{
    QTestState *qts = shared_start();

    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x1400128ULL) & (1ULL << 13), ==,
                    1ULL << 13);
    number_node1(qts);
    g_assert_cmphex(qtest_readq(qts, NODE_WINDOW(NODE1_NASID) + 0x1c00128ULL) &
                    (1ULL << 13), ==, 1ULL << 13);
}

static unsigned qom_uint(QTestState *qts, const char *path, const char *name)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': %s}}", path, name);
    unsigned value = qdict_get_int(reply, "return");

    qobject_unref(reply);
    return value;
}

/* Both nodes, the cable and the L1 exist, and node 1 has its own link. */
static void test_machine_parts(void)
{
    QTestState *qts = shared_start();
    QDict *reply;
    QList *cpus;

    g_assert_cmpuint(qom_uint(qts, "/machine/node0", "slab"), ==, 0);
    g_assert_cmpuint(qom_uint(qts, "/machine/node1", "slab"), ==, 1);
    g_assert_cmpuint(qom_uint(qts, "/machine/node0", "nr-cpus"), ==, 2);
    g_assert_cmpuint(qom_uint(qts, "/machine/node1", "nr-cpus"), ==, 2);
    g_assert_cmpuint(qom_uint(qts, "/machine/l1", "links"), ==, 2);
    g_assert_cmpuint(qom_uint(qts, "/machine/l1", "brick-type"), ==, 0x35);
    reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                      "{'path': '/machine/cbrick-internal-link', "
                      "'property': 'down'}}");
    g_assert_false(qdict_get_bool(reply, "return"));
    qobject_unref(reply);
    reply = qtest_qmp(qts, "{'execute': 'query-cpus-fast'}");
    cpus = qdict_get_qlist(reply, "return");
    g_assert_cmpuint(qlist_size(cpus), ==, 4);
    qobject_unref(reply);
}

/* NI0 is the C-brick's internal link on both nodes, NI1 is uncabled. */
static void test_internal_link(void)
{
    QTestState *qts = shared_start();
    uint64_t word;

    for (unsigned port = 0; port < 2; port++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + NI_LLP_STAT +
                                    port * NI_STRIDE) & 0xf, ==,
                        port ? 3 : 9);
    }
    /* Node 1 answers its chip word: a SHub 1, still at NASID 0 after reset. */
    g_assert_true(vec_request(qts, ROUTE_END, CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    g_assert_cmphex(word >> 32 & 0x7ff, ==, 0);
    number_node1(qts);
    for (unsigned port = 0; port < 2; port++) {
        uint64_t status = NODE_WINDOW(NODE1_NASID) + NI_LLP_STAT +
                          port * NI_STRIDE;

        g_assert_cmphex(qtest_readq(qts, status) & 0xf, ==, port ? 3 : 9);
    }
    /* The cable down takes node 1 off the network. */
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cbrick-internal-link', 'property': 'down', "
        "'value': true}}");
    g_assert_false(vec_request(qts, ROUTE_END, CHIP_WORD, false, 0, &word));
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cbrick-internal-link', 'property': 'down', "
        "'value': false}}");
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
        crc ^= revbit8(payload[i]) << 8;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
        }
        put_escaped(wire, &n, payload[i]);
    }
    put_escaped(wire, &n, revbit8(crc >> 8) ^ 0xff);
    put_escaped(wire, &n, revbit8(crc) ^ 0xff);
    wire[n++] = 0x7e;
    return n;
}

/* Send @code to the 16550 at @uart for controller type @controller. */
static void l1_expect(QTestState *qts, uint64_t uart, unsigned controller,
                      uint16_t code, unsigned count, const uint32_t *value)
{
    uint8_t request[8] = { 5, controller << 4 | 0x0f, 0xff, 0xf0, 0x06,
                           code >> 8, code & 0xff };
    uint8_t reply[6 + 5 * 10] = { 0x25, 0, 0, 0, 0, count };
    uint8_t wire[160], want[160];
    unsigned n = encode_frame(wire, request, sizeof(request));
    unsigned m;

    for (unsigned i = 0; i < count; i++) {
        stl_be_p(reply + 6 + i * 5 + 1, value[i]);
    }
    m = encode_frame(want, reply, 6 + count * 5);
    for (unsigned i = 0; i < n; i++) {
        qtest_writeb(qts, uart, wire[i]);
    }
    for (unsigned i = 0; i < m; i++) {
        g_assert_cmphex(qtest_readb(qts, uart + UART_LSR) & 1, ==, 1);
        g_assert_cmphex(qtest_readb(qts, uart), ==, want[i]);
    }
    g_assert_cmphex(qtest_readb(qts, uart + UART_LSR) & 1, ==, 0);
}

/* Each node's link answers as its own slab, in a brick of type 0x35. */
static void test_l1_answers_both_links(void)
{
    QTestState *qts = shared_start();
    uint64_t uart[2] = { LOCAL + UART, NODE_WINDOW(NODE1_NASID) + UART };

    number_node1(qts);
    for (unsigned slab = 0; slab < 2; slab++) {
        /* All-slab reply: two nodes, four processors, then each presence. */
        const uint32_t all[] = { 2, 4, 5, 5, 5, 5 };
        const uint32_t module[] = { 1 << 6 | 1, 0x35 };
        const uint32_t slot[] = { 0, 0x35 };
        const uint32_t id[] = { slab };

        l1_expect(qts, uart[slab], 0, 0x0003, 2, module);
        l1_expect(qts, uart[slab], 0, 0x0013, 2, slot);
        l1_expect(qts, uart[slab], 0, 0x000e, 1, id);
        l1_expect(qts, uart[slab], 0, 0x0010, 6, all);
    }
}

/* A type 4 request is the attached IX-brick's: its type is '=', not '5'. */
static void test_l1_answers_ix_brick_type(void)
{
    QTestState *qts = shared_start();
    uint64_t uart[2] = { LOCAL + UART, NODE_WINDOW(NODE1_NASID) + UART };

    number_node1(qts);
    for (unsigned slab = 0; slab < 2; slab++) {
        const uint32_t module[] = { 1 << 6 | 1, 0x3d };
        const uint32_t slot[] = { 0, 0x3d };

        l1_expect(qts, uart[slab], 4, 0x0003, 2, module);
        l1_expect(qts, uart[slab], 4, 0x0013, 2, slot);
    }
}

/* A flash file: erased below the PROM, @seed's pattern at its start. */
static char *make_flash(unsigned seed)
{
    g_autofree uint8_t *data = g_malloc(FLASH_FILE_SIZE);
    char *path = NULL;
    int fd = g_file_open_tmp("altix3000-flash-XXXXXX", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    memset(data, 0xff, 2 * MiB);
    for (unsigned i = 0; i < FLASH_SIZE; i++) {
        data[2 * MiB + i] = seed + (i & 0xff);
    }
    g_assert_true(g_file_set_contents(path, (char *)data, FLASH_FILE_SIZE,
                                      NULL));
    return path;
}

static char *bound_args(const char *path0, const char *path1)
{
    return g_strdup_printf(
        ",node0-flash=node0-flash,node1-flash=node1-flash -blockdev "
        "driver=raw,node-name=node0-flash,file.driver=file,file.filename=%s "
        "-blockdev "
        "driver=raw,node-name=node1-flash,file.driver=file,file.filename=%s",
        path0, path1);
}

static QTestState *start_bound(const char *path0, const char *path1)
{
    g_autofree char *extra = bound_args(path0, path1);
    QTestState *qts = qtest_initf("-machine " MACHINE "%s " SIZES, extra);

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return qts;
}

/* Each node's flash is its own store, behind its own SHub. */
static void test_each_node_has_its_own_flash(void)
{
    const uint64_t flash = PROM_FLASH + 0x200000;
    QTestState *qts = start_bound(flash_path[0], flash_path[1]);
    uint8_t word[8], expect[8];
    g_autofree char *after = NULL;
    gsize length;

    number_node1(qts);
    /* Node 0's reset window shows its own file, a pattern from seed 0x10. */
    for (unsigned i = 0; i < 8; i++) {
        expect[i] = 0x10 + i;
    }
    qtest_memread(qts, FLASH_BASE, word, sizeof(word));
    g_assert_cmpmem(word, sizeof(word), expect, sizeof(expect));
    qtest_memread(qts, LOCAL + flash, word, sizeof(word));
    g_assert_cmpmem(word, sizeof(word), expect, sizeof(expect));
    /* Node 1's, through its global window, is the other file, seed 0x20. */
    for (unsigned i = 0; i < 8; i++) {
        expect[i] = 0x20 + i;
    }
    qtest_memread(qts, NODE_WINDOW(NODE1_NASID) + flash, word, sizeof(word));
    g_assert_cmpmem(word, sizeof(word), expect, sizeof(expect));
    /* Program one word of node 1's erased area through the AMD cycles. */
    qtest_writew(qts, NODE_WINDOW(NODE1_NASID) + PROM_FLASH + 2 * 0x555, 0xaa);
    qtest_writew(qts, NODE_WINDOW(NODE1_NASID) + PROM_FLASH + 2 * 0x2aa, 0x55);
    qtest_writew(qts, NODE_WINDOW(NODE1_NASID) + PROM_FLASH + 2 * 0x555, 0xa0);
    qtest_writew(qts, NODE_WINDOW(NODE1_NASID) + PROM_FLASH + 0x1000, 0x1234);
    g_assert_cmphex(qtest_readw(qts, NODE_WINDOW(NODE1_NASID) + PROM_FLASH +
                                0x1000), ==, 0x1234);
    g_assert_cmphex(qtest_readw(qts, LOCAL + PROM_FLASH + 0x1000), ==, 0xffff);
    qtest_quit(qts);
    /* The word reached node 1's file and not node 0's. */
    g_assert_true(g_file_get_contents(flash_path[1], &after, &length, NULL));
    g_assert_cmpuint(length, ==, FLASH_FILE_SIZE);
    g_assert_cmphex(lduw_le_p(after + 0x1000), ==, 0x1234);
    g_clear_pointer(&after, g_free);
    g_assert_true(g_file_get_contents(flash_path[0], &after, &length, NULL));
    g_assert_cmphex(lduw_le_p(after + 0x1000), ==, 0xffff);
}

/* With no firmware under qtest, both flashes start erased. */
static void test_no_firmware(void)
{
    QTestState *qts = shared_start();
    uint8_t data[16], erased[16];

    memset(erased, 0xff, sizeof(erased));
    qtest_memread(qts, FLASH_BASE, data, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), erased, sizeof(erased));
    number_node1(qts);
    qtest_memread(qts, NODE_WINDOW(NODE1_NASID) + PROM_FLASH, data,
                  sizeof(data));
    g_assert_cmpmem(data, sizeof(data), erased, sizeof(erased));
}

/* Node 1's memory is the machine's second 2 GiB, claimed at its NASID. */
static void test_memory_split(void)
{
    QTestState *qts = shared_start();
    uint64_t one = 0x1111111111111111ULL, two = 0x2222222222222222ULL;
    uint64_t back;

    number_node1(qts);
    qtest_writeq(qts, NODE_RAM(0) + 0x1000, one);
    qtest_writeq(qts, NODE_RAM(NODE1_NASID) + 0x1000, two);
    /* Each reads back its own, so node 1 is not an alias of node 0. */
    g_assert_cmphex(qtest_readq(qts, NODE_RAM(0) + 0x1000), ==, one);
    g_assert_cmphex(qtest_readq(qts, NODE_RAM(NODE1_NASID) + 0x1000), ==, two);
    /* Node 0's own memory is also at 0, whatever the NASID. */
    qtest_memread(qts, 0x1000, &back, sizeof(back));
    g_assert_cmphex(back, ==, one);
    /* The last words of each node's 2 GiB, one past node 0's end. */
    qtest_writeq(qts, NODE_RAM(0) + 2 * GiB - 8, one);
    qtest_writeq(qts, NODE_RAM(NODE1_NASID) + 0x0, two);
    g_assert_cmphex(qtest_readq(qts, NODE_RAM(0) + 2 * GiB - 8), ==, one);
    g_assert_cmphex(qtest_readq(qts, NODE_RAM(NODE1_NASID)), ==, two);
}

/* The IO9's three functions on the bottom PIC's bus 1, in either order. */
static void io9_enumerates(bool ethernet_first)
{
    unsigned scsi = ethernet_first ? 4 : 3;
    unsigned ethernet = ethernet_first ? 3 : 4;
    QTestState *qts = qtest_initf(
        "-machine " MACHINE ",io9-ethernet-first=%s " SIZES
        " -nic user,model=bcm570x",
        ethernet_first ? "on" : "off");

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    number_node1(qts);
    for (unsigned node = 0; node < 2; node++) {
        unsigned nasid = node ? NODE1_NASID : 0;

        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, 1)), ==,
                        0x100a10a9);
        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, scsi)), ==,
                        0x12161077);
        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, ethernet)), ==,
                        0x164514e4);
        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, 2)), ==,
                        0xffffffff);
        /* The other PICs hold no IO9. */
        for (unsigned dev = 1; dev < 5; dev++) {
            g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_TOP, dev)), ==,
                            0xffffffff);
            g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_MIDDLE, dev)), ==,
                            0xffffffff);
        }
    }
    qtest_quit(qts);
}

static void test_io9_scsi_first(void)
{
    io9_enumerates(false);
}

static void test_io9_ethernet_first(void)
{
    io9_enumerates(true);
}

/* Both XIO links reach the one crossbar, whose three PICs answer. */
static void test_ix_brick_behind_both_nodes(void)
{
    static const unsigned pics[] = { IX_BOTTOM, IX_TOP, IX_MIDDLE };
    QTestState *qts = shared_start();

    number_node1(qts);
    for (unsigned node = 0; node < 2; node++) {
        unsigned nasid = node ? NODE1_NASID : 0;

        /* The crossbar names the link the access came in by (10 or 11). */
        g_assert_cmphex(qtest_readl(qts, WIDGET(nasid, 0)) >> 12 & 0xffff, ==,
                        0xd100);
        g_assert_cmphex(qtest_readl(qts, WIDGET(nasid, 0) + 8) >> 6 & 0xf, ==,
                        10 + node);
        for (unsigned i = 0; i < ARRAY_SIZE(pics); i++) {
            uint32_t head0 = qtest_readl(qts, WIDGET(nasid, pics[i]));
            uint32_t head1 = qtest_readl(qts, WIDGET(nasid, pics[i]) +
                                         PIC_HEAD_OFFSET);

            g_assert_cmphex(head0 >> 12 & 0xffff, ==, 0xd102);
            g_assert_cmphex(head1 >> 12 & 0xffff, ==, 0xd112);
            g_assert_cmphex((head0 & 0xffe) >> 1, ==, 0x24);
            g_assert_cmphex((head1 & 0xffe) >> 1, ==, 0x24);
        }
    }
}

/* Every PIC leaves its interrupts by host port A, widget id 0xa (inferred). */
static void test_pic_interrupt_widget(void)
{
    static const char *const pics[] = {
        "pic-middle", "pic-bottom", "pic-top",
    };
    QTestState *qts = shared_start();
    unsigned host = qom_uint(qts, "/machine/pic-middle", "pxbow-host-widget");

    g_assert_cmpuint(host, ==, 0xa);
    for (unsigned i = 0; i < ARRAY_SIZE(pics); i++) {
        g_autofree char *path = g_strdup_printf("/machine/%s", pics[i]);

        g_assert_cmpuint(qom_uint(qts, path, "pxbow-host-widget"), ==, host);
    }
}

/* The first IRR word of processor N, from the all-processor register dump. */
static uint64_t irr_of(QTestState *qts, unsigned cpu)
{
    g_autofree char *regs = qtest_hmp(qts, "info registers -a");
    g_autofree char *tag = g_strdup_printf("CPU#%u", cpu);
    const char *line = strstr(regs, tag);

    g_assert_nonnull(line);
    line = strstr(line, "SAPIC IRR: ");
    g_assert_nonnull(line);
    return g_ascii_strtoull(line + strlen("SAPIC IRR: "), NULL, 16);
}

/* The host widget id in +0x38 bits 51:48 aims the error interrupt. */
static void test_pic_error_interrupt_host(void)
{
    const uint64_t w = WIDGET(0, IX_BOTTOM);
    const uint64_t target[2] = {
        1ULL << 47 | 0x110000000ULL,
        1ULL << 47 | (uint64_t)NODE1_NASID << 36 | 0x110000000ULL,
    };
    QTestState *qts = shared_start();

    number_node1(qts);
    for (unsigned host = 0; host < 2; host++) {
        uint64_t irr = 0;
        int64_t deadline = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;

        qtest_writeq(qts, w + 0x38, target[host]);
        qtest_writeq(qts, w + 0x38, (uint64_t)(0xa + host) << 48 |
                     target[host]);
        qtest_writeq(qts, w + 0x128, 0x3c + host);
        qtest_writeq(qts, w + 0x108, 1U << 24);
        qtest_writel(qts, w + 0x78, 0xdeadbeef);
        /* The IRR is set on the target's own thread: it is the only state. */
        while (!(irr = irr_of(qts, host * 2)) &&
               g_get_monotonic_time() < deadline) {
            g_usleep(1000);
        }
        g_assert_cmphex(irr, ==, 1ULL << (0x3c + host));
        /* Only the first interrupt is on node 0, and node 1 had none yet. */
        g_assert_cmphex(irr_of(qts, 0), ==, 1ULL << 0x3c);
        g_assert_cmphex(irr_of(qts, 2), ==, host ? 1ULL << 0x3d : 0);
    }
}

/* The 3700 Bx2: a CR-brick of four nodes and two routers; XIO on nodes 1, 3. */
#define BX2_MACHINE "altix3700bx2"
#define BX2_SIZES "-smp 8 " SGI_UNRESERVED_RAM("8192M")
#define BX2_BRICK_TYPE 0x40
#define ROUTER_PART 0x239
#define SHUB_PART 0x4363
#define ROUTER_MBOX_TX_DATA 0x38
#define ROUTER_MBOX_RX_STATUS 0x40
#define ROUTER_MBOX_RX_DATA 0x48
/* Router A is 0; leaving it by port p reaches this node, on this NI. */
static const struct { unsigned router, port, node, ni; } bx2_cable[] = {
    { 0, 2, 2, 1 }, { 0, 3, 1, 0 }, { 0, 4, 0, 0 }, { 0, 5, 3, 1 },
    { 1, 2, 0, 1 }, { 1, 3, 3, 0 }, { 1, 4, 2, 0 }, { 1, 5, 1, 1 },
};
/* Node 0 reaches router A by NI0 on port D and router B by NI1 on port B. */
static const unsigned bx2_arrival[2] = { 4, 2 };
static const unsigned bx2_host[2] = { 1, 3 };

static QTestState *start_bx2(const char *extra)
{
    QTestState *qts = qtest_initf("-machine " BX2_MACHINE " " BX2_SIZES " %s",
                                  extra);

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return qts;
}

static QTestState *shared_start_bx2(void)
{
    if (!shared_bx2) {
        shared_bx2 = start_bx2("");
    } else {
        qtest_system_reset(shared_bx2);
        qtest_qmp_assert_success(shared_bx2, "{'execute': 'cont'}");
    }
    return shared_bx2;
}

/* Read @addr of what node 0's NI @ni reaches by the router port @route. */
static bool bx2_read(QTestState *qts, unsigned ni, uint64_t route,
                     uint64_t addr, uint64_t *value)
{
    return vec_request_ni(qts, ni, route, addr, false, 0, value);
}

/* Number nodes 1 to 3 as NASIDs 2, 4 and 6 through router A, as the PROM. */
static void number_bx2(QTestState *qts)
{
    static const unsigned port[4] = { 0, 3, 2, 5 };
    uint64_t value;

    for (unsigned n = 1; n < 4; n++) {
        g_assert_true(vec_request(qts, port[n], SHUB_ID, true,
                                  0x30000000ULL | (uint64_t)(2 * n) << 32,
                                  &value));
    }
}

static void test_bx2_parts(void)
{
    QTestState *qts = shared_start_bx2();
    QDict *reply;
    QList *cpus;

    for (unsigned n = 0; n < 4; n++) {
        g_autofree char *path = g_strdup_printf("/machine/node%u", n);

        g_assert_cmpuint(qom_uint(qts, path, "slab"), ==, n);
        g_assert_cmpuint(qom_uint(qts, path, "nr-cpus"), ==, 2);
    }
    g_assert_cmpuint(qom_uint(qts, "/machine/l1", "links"), ==, 4);
    g_assert_cmpuint(qom_uint(qts, "/machine/l1", "brick-type"), ==,
                     BX2_BRICK_TYPE);
    g_assert_cmpuint(qom_uint(qts, "/machine/l1", "io-brick-type"), ==, 0x3d);
    for (unsigned i = 0; i < ARRAY_SIZE(bx2_cable); i++) {
        g_autofree char *path = g_strdup_printf(
            "/machine/cbrick-node%u-ni%u-link", bx2_cable[i].node,
            bx2_cable[i].ni);

        reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                          "{'path': %s, 'property': 'down'}}", path);
        g_assert_false(qdict_get_bool(reply, "return"));
        qobject_unref(reply);
    }
    for (unsigned r = 0; r < 2; r++) {
        g_autofree char *path = g_strdup_printf("/machine/cbrick-router-%c",
                                                'a' + r);

        reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                          "{'path': %s, 'property': 'type'}}", path);
        g_assert_cmpstr(qdict_get_str(reply, "return"), ==, "sgi-nl4-router");
        qobject_unref(reply);
    }
    g_assert_cmpuint(qom_uint(qts, "/machine/l1", "router-links"), ==, 2);
    reply = qtest_qmp(qts, "{'execute': 'query-cpus-fast'}");
    cpus = qdict_get_qlist(reply, "return");
    g_assert_cmpuint(qlist_size(cpus), ==, 8);
    qobject_unref(reply);
}

/* Each router answers as part 0x239 on the port node 0 reaches it by. */
static void test_bx2_routers(void)
{
    QTestState *qts = shared_start_bx2();
    uint64_t word;

    for (unsigned r = 0; r < 2; r++) {
        g_assert_true(bx2_read(qts, r, ROUTE_END, CHIP_WORD, &word));
        g_assert_cmphex(word >> 12 & 0xffff, ==, ROUTER_PART);
        g_assert_cmphex(word >> 40 & 0xf, ==, bx2_arrival[r]);
        /* Ports B to E, 2 to 5, have a node on them; the rear ports none. */
        g_assert_cmphex(word >> 32 & 0xff, ==, 0x1e);
    }
}

/* Out of each router port: which node answers, and on which NI it arrives. */
static void test_bx2_wiring(void)
{
    QTestState *qts = shared_start_bx2();
    uint64_t word;

    for (unsigned r = 0; r < 2; r++) {
        for (unsigned port = 1; port <= 8; port++) {
            unsigned i = 0;

            while (i < ARRAY_SIZE(bx2_cable) &&
                   (bx2_cable[i].router != r || bx2_cable[i].port != port)) {
                i++;
            }
            if (i == ARRAY_SIZE(bx2_cable)) {
                g_assert_false(bx2_read(qts, r, port, CHIP_WORD, &word));
                continue;
            }
            g_assert_true(bx2_read(qts, r, port, CHIP_WORD, &word));
            g_assert_cmphex(word >> 12 & 0xffff, ==, SHUB_PART);
            g_assert_cmpuint(word >> 56, ==, bx2_cable[i].ni);
            g_assert_true(bx2_read(qts, r, port, SCRATCH2, &word));
            g_assert_cmphex(word >> 16 & 7, ==, bx2_cable[i].node);
            g_assert_true(bx2_read(qts, r, port, SHUB_ID, &word));
            g_assert_cmphex(word >> 28 & 0xf, ==, 3);
        }
    }
}

/* A cable down takes that NI off its router; the other NI still works. */
static void test_bx2_cable_down(void)
{
    QTestState *qts = shared_start_bx2();
    uint64_t word;

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cbrick-node1-ni0-link', 'property': 'down', "
        "'value': true}}");
    g_assert_false(bx2_read(qts, 0, 3, CHIP_WORD, &word));
    g_assert_true(bx2_read(qts, 0, ROUTE_END, CHIP_WORD, &word));
    g_assert_cmphex(word >> 32 & 0xff, ==, 0x1a);
    g_assert_true(bx2_read(qts, 1, 5, SCRATCH2, &word));
    g_assert_cmphex(word >> 16 & 7, ==, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cbrick-node1-ni0-link', 'property': 'down', "
        "'value': false}}");
}

/* All four links answer as their slab: '@' for the CR-brick, '=' for I/O. */
static void test_bx2_l1_links(void)
{
    QTestState *qts = shared_start_bx2();

    number_bx2(qts);
    for (unsigned n = 0; n < 4; n++) {
        uint64_t uart = (n ? NODE_WINDOW(2 * n) : LOCAL) + UART;
        const uint32_t all[] = { 4, 8, 5, 5, 5, 5, 5, 5, 5, 5 };
        const uint32_t module[] = { 1 << 6 | 1, BX2_BRICK_TYPE };
        const uint32_t slot[] = { 0, BX2_BRICK_TYPE };
        const uint32_t io_module[] = { 1 << 6 | 1, 0x3d };
        const uint32_t io_slot[] = { 0, 0x3d };
        const uint32_t id[] = { n };

        l1_expect(qts, uart, 0, 0x0003, 2, module);
        l1_expect(qts, uart, 0, 0x0013, 2, slot);
        l1_expect(qts, uart, 0, 0x000e, 1, id);
        l1_expect(qts, uart, 0, 0x0010, 10, all);
        l1_expect(qts, uart, 4, 0x0003, 2, io_module);
        l1_expect(qts, uart, 4, 0x0013, 2, io_slot);
    }
}

/* Send @code to router @r's L1 by its mailbox; compare the framed reply. */
static void router_l1_expect(QTestState *qts, unsigned r, uint16_t code,
                             unsigned count, const uint32_t *value)
{
    const uint8_t request[] = { 5, 0x0f, 0xff, 0xf0, 0x06, code >> 8,
                                code & 0xff };
    uint8_t reply[6 + 5 * 2] = { 0x25, 0, 0, 0, 0, count };
    uint8_t wire[32], want[32], got[32];
    unsigned n = encode_frame(wire, request, sizeof(request));
    unsigned m;
    uint64_t word;

    for (unsigned i = 0; i < count; i++) {
        stl_be_p(reply + 6 + i * 5 + 1, value[i]);
    }
    m = encode_frame(want, reply, 6 + count * 5);
    g_assert_true(bx2_read(qts, r, ROUTE_END, ROUTER_MBOX_RX_STATUS, &word));
    g_assert_cmphex(word & 1, ==, 0);
    for (unsigned i = 0; i < n; i += 8) {
        uint8_t chunk[8];

        memset(chunk, 0x7e, sizeof(chunk));
        memcpy(chunk, wire + i, MIN(8, n - i));
        g_assert_true(vec_request_ni(qts, r, ROUTE_END, ROUTER_MBOX_TX_DATA,
                                     true, ldq_le_p(chunk), &word));
    }
    for (unsigned i = 0; i < m; i += 8) {
        g_assert_true(bx2_read(qts, r, ROUTE_END, ROUTER_MBOX_RX_STATUS,
                               &word));
        g_assert_cmphex(word & 1, ==, 1);
        g_assert_true(bx2_read(qts, r, ROUTE_END, ROUTER_MBOX_RX_DATA, &word));
        stq_le_p(got + i, word);
        g_assert_true(vec_request_ni(qts, r, ROUTE_END, ROUTER_MBOX_RX_STATUS,
                                     true, 0, &word));
    }
    g_assert_cmpmem(got, m, want, m);
    g_assert_true(bx2_read(qts, r, ROUTE_END, ROUTER_MBOX_RX_STATUS, &word));
    g_assert_cmphex(word & 1, ==, 0);
}

/* Each router's mailbox reaches an L1 that answers a request. */
static void test_bx2_router_mailbox(void)
{
    QTestState *qts = shared_start_bx2();
    const uint32_t module[] = { 1 << 6 | 1, BX2_BRICK_TYPE };

    for (unsigned r = 0; r < 2; r++) {
        router_l1_expect(qts, r, 0x0003, 2, module);
    }
}

/* The routers share a module and slot; the L1 answers slabs 4 and 5. */
static void test_bx2_router_slab(void)
{
    QTestState *qts = shared_start_bx2();
    const uint32_t slot[] = { 0, BX2_BRICK_TYPE };

    for (uint32_t r = 0; r < 2; r++) {
        uint32_t slab = 4 + r;

        router_l1_expect(qts, r, 0x0013, 2, slot);
        router_l1_expect(qts, r, 0x000e, 1, &slab);
    }
}

/*
 * The brick has one L1 for all its links: a reply goes out of the link its
 * request came in on, and the other nodes' links stay empty.
 */
static void l1_reboot_on_link(QTestState *qts, unsigned nodes, unsigned link,
                              const uint64_t *uart, const char *text)
{
    l1_text_request(qts, encode_frame, uart[link], L1_TASK3_RESET, text);
    l1_expect_status(qts, encode_frame, uart[link], 0);
    l1_expect_guest_event(qts, "SHUTDOWN");
    for (unsigned other = 0; other < nodes; other++) {
        if (other != link) {
            l1_expect_silent(qts, uart[other]);
        }
    }
}

static void test_l1_reboot_reply_link(void)
{
    static const char *const text[] = { "* rst", "p 0 rst" };
    uint64_t uart[2] = { LOCAL + UART, NODE_WINDOW(NODE1_NASID) + UART };

    for (unsigned i = 0; i < ARRAY_SIZE(text); i++) {
        QTestState *qts = start_with(L1_NO_REBOOT);

        number_node1(qts);
        l1_reboot_on_link(qts, 2, 1, uart, text[i]);
        qtest_quit(qts);
    }
}

static void test_bx2_l1_reboot_reply_link(void)
{
    QTestState *qts = start_bx2(L1_NO_REBOOT);
    uint64_t uart[4];

    for (unsigned n = 0; n < 4; n++) {
        uart[n] = (n ? NODE_WINDOW(2 * n) : LOCAL) + UART;
    }
    number_bx2(qts);
    l1_reboot_on_link(qts, 4, 3, uart, "* rst");
    qtest_quit(qts);
}

/* The L2 probe fails on the link it came in on and asks for no reset. */
static void test_l1_l2_probe_reply_link(void)
{
    uint64_t uart[2] = { LOCAL + UART, NODE_WINDOW(NODE1_NASID) + UART };
    QTestState *qts = shared_start();
    unsigned resets;

    number_node1(qts);
    l1_watch_resets(qts, &resets);
    l1_text_request(qts, encode_frame, uart[1], L1_TASK3_L2, "version");
    l1_expect_status(qts, encode_frame, uart[1], -1);
    l1_expect_silent(qts, uart[0]);
    l1_expect_no_reset(qts, &resets);
    qtest_qmp_set_event_callback(qts, NULL, NULL);
}

/* Only nodes 1 and 3 reach the IX-brick, on its host ports A and B. */
static void test_bx2_ix_brick(void)
{
    static const unsigned pics[] = { IX_BOTTOM, IX_TOP, IX_MIDDLE };
    QTestState *qts = start_bx2("-nic user,model=bcm570x");

    number_bx2(qts);
    for (unsigned n = 0; n < 4; n++) {
        unsigned nasid = 2 * n;
        unsigned host = n == bx2_host[0] ? 0 : n == bx2_host[1] ? 1 : 2;

        if (host == 2) {
            g_assert_cmphex(qtest_readl(qts, WIDGET(nasid, 0)) >> 12 & 0xffff,
                            !=, 0xd100);
            continue;
        }
        g_assert_cmphex(qtest_readl(qts, WIDGET(nasid, 0)) >> 12 & 0xffff, ==,
                        0xd100);
        g_assert_cmphex(qtest_readl(qts, WIDGET(nasid, 0) + 8) >> 6 & 0xf, ==,
                        10 + host);
        for (unsigned i = 0; i < ARRAY_SIZE(pics); i++) {
            uint32_t head0 = qtest_readl(qts, WIDGET(nasid, pics[i]));
            uint32_t head1 = qtest_readl(qts, WIDGET(nasid, pics[i]) +
                                         PIC_HEAD_OFFSET);

            g_assert_cmphex(head0 >> 12 & 0xffff, ==, 0xd102);
            g_assert_cmphex(head1 >> 12 & 0xffff, ==, 0xd112);
            g_assert_cmphex((head0 & 0xffe) >> 1, ==, 0x24);
        }
        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, 1)), ==,
                        0x100a10a9);
        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, 3)), ==,
                        0x12161077);
        g_assert_cmphex(qtest_readl(qts, CFG(nasid, IX_BOTTOM, 4)), ==,
                        0x164514e4);
    }
    qtest_quit(qts);
}

/* II link status bit 13 reads 1 only on nodes 1 and 3, the two with a peer. */
static void test_bx2_xio_link_status(void)
{
    QTestState *qts = shared_start_bx2();

    number_bx2(qts);
    for (unsigned n = 0; n < 4; n++) {
        uint64_t status = qtest_readq(qts, NODE_WINDOW(2 * n) + 0x1c00128ULL);
        bool peer = n == bx2_host[0] || n == bx2_host[1];

        g_assert_cmphex(status & (1ULL << 13), ==, peer ? 1ULL << 13 : 0);
    }
}

/* The id the PROM stores in +0x38 picks the node an error interrupt reaches. */
static void test_bx2_pic_error_interrupt_host(void)
{
    /* Node 0 has no IX-brick: reach the bottom PIC through the first host. */
    const uint64_t w = WIDGET(2 * bx2_host[0], IX_BOTTOM);
    QTestState *qts = shared_start_bx2();

    number_bx2(qts);
    for (unsigned host = 0; host < 2; host++) {
        unsigned node = bx2_host[host];
        uint64_t target = 1ULL << 47 | (uint64_t)(2 * node) << 36 |
                          0x110000000ULL;
        uint64_t irr = 0;
        int64_t deadline = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;

        qtest_writeq(qts, w + 0x38, target);
        qtest_writeq(qts, w + 0x38, (uint64_t)(0xa + host) << 48 | target);
        qtest_writeq(qts, w + 0x128, 0x3c + host);
        qtest_writeq(qts, w + 0x108, 1U << 24);
        qtest_writel(qts, w + 0x78, 0xdeadbeef);
        while (!(irr = irr_of(qts, node * 2)) &&
               g_get_monotonic_time() < deadline) {
            g_usleep(1000);
        }
        g_assert_cmphex(irr, ==, 1ULL << (0x3c + host));
        /* Neither node 0 nor the other host has had this one. */
        g_assert_cmphex(irr_of(qts, 0), ==, 0);
        g_assert_cmphex(irr_of(qts, bx2_host[!host] * 2), ==,
                        host ? 1ULL << 0x3c : 0);
    }
}

/* Each node's memory is its own 2 GiB of the machine's 8. */
static void test_bx2_memory_split(void)
{
    QTestState *qts = shared_start_bx2();

    number_bx2(qts);
    for (unsigned n = 0; n < 4; n++) {
        qtest_writeq(qts, NODE_RAM(2 * n) + 0x1000,
                     0x1111111111111111ULL * (n + 1));
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readq(qts, NODE_RAM(2 * n) + 0x1000), ==,
                        0x1111111111111111ULL * (n + 1));
    }
}

/* Expect a startup failure with this stderr text; a start gets "quit". */
static void expect_startup_error(const char *machine_args, const char *args,
                                 const char *text)
{
    g_autofree char *cmd = g_strdup_printf("%s -machine %s -display none "
                                           "-S -monitor stdio %s",
                                           getenv("QTEST_QEMU_BINARY"),
                                           machine_args, args);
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
    if (!strstr(err->str, text)) {
        g_test_message("stderr: %s", err->str);
    }
    g_assert_nonnull(strstr(err->str, text));
}

static void test_refusals(void)
{
    g_autofree char *args = NULL;

    /* -bios has nothing to fill: both PROMs are in the stores. */
    args = g_strdup_printf("-bios %s", flash_path[0]);
    expect_startup_error("altix3000", args, "-bios is refused");
    g_clear_pointer(&args, g_free);
    /* The machine core refuses it: the machine has no NUMA hooks. */
    expect_startup_error("altix3000", "-numa node,nodeid=0,cpus=0-3",
                         "NUMA is not supported by this machine-type");
    expect_startup_error("altix3000", "-m 2G",
                         "the machine requires exactly 4 GiB RAM");
    expect_startup_error("altix3000,nodes=3", "",
                         "altix3000 takes 2 node boards, not 3");
    expect_startup_error("altix3000,nodes=0", "",
                         "nodes must be at least 1");
    expect_startup_error("altix3700bx2", "-m 4G",
                         "the machine requires exactly 8 GiB RAM");
    expect_startup_error("altix3700bx2", "-smp 4",
                         "altix3700bx2 takes 8 processors, not 4");
    expect_startup_error("altix3700bx2,nodes=3", "",
                         "altix3700bx2 takes 4 node boards, not 3");
    expect_startup_error("altix3700bx2,processor=nope", "",
                         "altix3700bx2 takes no processor 'nope'");
    expect_startup_error("altix3000", "-smp 8",
                         "The max CPUs supported by machine 'altix3000' is 4");
    /* Outside qtest a bare machine is refused: it has no PROM. */
    expect_startup_error("altix3000", "",
                         "bind node0-flash and node1-flash");
    /* One store is not enough either. */
    args = g_strdup_printf("-blockdev driver=raw,node-name=node0-flash,"
                           "file.driver=file,file.filename=%s",
                           flash_path[0]);
    expect_startup_error("altix3000,node0-flash=node0-flash", args,
                         "bind node0-flash and node1-flash");
    g_clear_pointer(&args, g_free);
    /* Two items on one node would corrupt each other. */
    args = g_strdup_printf("-blockdev driver=raw,node-name=node0-flash,"
                           "file.driver=file,file.filename=%s",
                           flash_path[0]);
    expect_startup_error("altix3000,node0-flash=node0-flash,"
                         "node1-flash=node0-flash", args,
                         "both name 'node0-flash'");
    g_clear_pointer(&args, g_free);
    expect_startup_error("altix3000", "-smp 2",
                         "altix3000 takes 4 processors, not 2");
    /* A third and fourth store are the Bx2's: the 3300 has no node3-flash. */
    args = g_strdup_printf("-blockdev driver=raw,node-name=node3-flash,"
                           "file.driver=file,file.filename=%s", flash_path[0]);
    expect_startup_error("altix3000,node3-flash=node3-flash", args,
                         "has no node3-flash");
    g_clear_pointer(&args, g_free);
}

/* The selection a launcher puts on every -M: nodes, processor, population. */
static void test_bx2_selection(void)
{
    QTestState *qts = qtest_initf("-machine " BX2_MACHINE
                                  ",nodes=4,processor=madison-1600-3m,"
                                  "population=2:2:2:2");

    g_assert_cmpuint(qom_uint(qts, "/machine/node3", "nr-cpus"), ==, 2);
    g_assert_cmpuint(qom_uint(qts, "/machine", "nodes"), ==, 4);
    qtest_quit(qts);
}

/* The Bx2 is in the catalogue, so a store bound to its nodes is checked. */
static void test_bx2_bound_store(void)
{
    QTestState *qts = qtest_initf(
        "-machine " BX2_MACHINE ",node0-flash=node0-flash " BX2_SIZES
        " -blockdev driver=raw,node-name=node0-flash,file.driver=file,"
        "file.filename=%s", flash_path[0]);

    qtest_quit(qts);
}

/* Reset enters the L1, then the Bx2 routers, then the SHubs, in that order. */
static void test_reset_order(void)
{
    ResetWalk w;

    reset_walk_run("-machine " MACHINE " " SIZES, &w);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-l1-sn2"), ==, 1);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-l1-sn2", 0), ==, 0);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-shub"), ==, 2);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-shub", 0), >, 0);
    g_assert_cmpuint(reset_walk_count(w.enter, "*-ia64-cpu"), ==, 4);
    g_assert_cmpuint(w.cpu_holds, ==, 4);
    g_assert_cmpuint(w.cpu_held, ==, 4);
    g_assert_cmpuint(w.cpu_resets, ==, 4);
    g_ptr_array_free(w.enter, TRUE);
    /* The Bx2's one L1, then its routers, then its SHubs. */
    reset_walk_run("-machine " BX2_MACHINE " " BX2_SIZES, &w);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-l1-sn2"), ==, 1);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-l1-sn2", 0), ==, 0);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-shub"), ==, 4);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-nl4-router"), ==, 2);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-nl4-router", 1), <,
                     reset_walk_at(w.enter, "sgi-shub", 0));
    g_assert_cmpuint(reset_walk_count(w.enter, "*-ia64-cpu"), ==, 8);
    g_assert_cmpuint(w.cpu_holds, ==, 8);
    g_assert_cmpuint(w.cpu_held, ==, 8);
    g_assert_cmpuint(w.cpu_resets, ==, 8);
    g_ptr_array_free(w.enter, TRUE);
}

/* A machine reset puts every processor back at reset state. */
static void test_reset_state(void)
{
    g_autofree uint8_t *data = g_malloc(FLASH_FILE_SIZE);
    g_autofree char *dir = g_path_get_dirname(flash_path[0]);
    g_autofree char *file0 = g_build_filename(dir, "reset-state0.bin", NULL);
    g_autofree char *file1 = g_build_filename(dir, "reset-state1.bin", NULL);
    g_autofree char *extra = bound_args(file0, file1);
    g_autofree char *args = g_strdup_printf("-machine " MACHINE "%s " SIZES,
                                            extra);

    /* Each node's flash holds the program at its CPUs' reset ip. */
    memset(data, 0xff, FLASH_FILE_SIZE);
    reset_walk_program(data + 2 * MiB + FLASH_SIZE - 0x50);
    g_assert_true(g_file_set_contents(file0, (char *)data, FLASH_FILE_SIZE,
                                      NULL));
    g_assert_true(g_file_set_contents(file1, (char *)data, FLASH_FILE_SIZE,
                                      NULL));
    reset_walk_state_check(args, 4);
    unlink(file0);
    unlink(file1);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    flash_path[0] = make_flash(0x10);
    flash_path[1] = make_flash(0x20);

    qtest_add_func("/sgi-altix3000/node-identity", test_node_identity);
    qtest_add_func("/sgi-altix3000/machine-parts", test_machine_parts);
    qtest_add_func("/sgi-altix3000/internal-link", test_internal_link);
    qtest_add_func("/sgi-altix3000/xio-link-up",
                   test_xio_link_up_on_both_nodes);
    qtest_add_func("/sgi-altix3000/l1/both-links",
                   test_l1_answers_both_links);
    qtest_add_func("/sgi-altix3000/l1/ix-brick-type",
                   test_l1_answers_ix_brick_type);
    qtest_add_func("/sgi-altix3000/flash/per-node",
                   test_each_node_has_its_own_flash);
    qtest_add_func("/sgi-altix3000/flash/no-firmware", test_no_firmware);
    qtest_add_func("/sgi-altix3000/memory-split", test_memory_split);
    qtest_add_func("/sgi-altix3000/ix-brick/crossbar",
                   test_ix_brick_behind_both_nodes);
    qtest_add_func("/sgi-altix3000/ix-brick/io9-scsi-first",
                   test_io9_scsi_first);
    qtest_add_func("/sgi-altix3000/ix-brick/io9-ethernet-first",
                   test_io9_ethernet_first);
    qtest_add_func("/sgi-altix3000/ix-brick/interrupt-widget",
                   test_pic_interrupt_widget);
    qtest_add_func("/sgi-altix3000/ix-brick/error-interrupt-host",
                   test_pic_error_interrupt_host);
    qtest_add_func("/sgi-altix3000/bx2/parts", test_bx2_parts);
    qtest_add_func("/sgi-altix3000/bx2/routers", test_bx2_routers);
    qtest_add_func("/sgi-altix3000/bx2/wiring", test_bx2_wiring);
    qtest_add_func("/sgi-altix3000/bx2/cable-down", test_bx2_cable_down);
    qtest_add_func("/sgi-altix3000/bx2/l1-links", test_bx2_l1_links);
    qtest_add_func("/sgi-altix3000/bx2/router-mailbox",
                   test_bx2_router_mailbox);
    qtest_add_func("/sgi-altix3000/l1/reboot-reply-link",
                   test_l1_reboot_reply_link);
    qtest_add_func("/sgi-altix3000/l1/l2-probe-reply-link",
                   test_l1_l2_probe_reply_link);
    qtest_add_func("/sgi-altix3000/bx2/l1-reboot-reply-link",
                   test_bx2_l1_reboot_reply_link);
    qtest_add_func("/sgi-altix3000/bx2/router-slab", test_bx2_router_slab);
    qtest_add_func("/sgi-altix3000/bx2/ix-brick", test_bx2_ix_brick);
    qtest_add_func("/sgi-altix3000/bx2/xio-link-status",
                   test_bx2_xio_link_status);
    qtest_add_func("/sgi-altix3000/bx2/error-interrupt-host",
                   test_bx2_pic_error_interrupt_host);
    qtest_add_func("/sgi-altix3000/bx2/memory-split", test_bx2_memory_split);
    qtest_add_func("/sgi-altix3000/bx2/bound-store", test_bx2_bound_store);
    qtest_add_func("/sgi-altix3000/bx2/selection", test_bx2_selection);
    qtest_add_func("/sgi-altix3000/refusals", test_refusals);
    qtest_add_func("/sgi-altix3000/reset-order", test_reset_order);
    qtest_add_func("/sgi-altix3000/reset-state", test_reset_state);

    ret = g_test_run();
    if (shared_3300) {
        qtest_quit(shared_3300);
    }
    if (shared_bx2) {
        qtest_quit(shared_bx2);
    }
    g_unlink(flash_path[0]);
    g_unlink(flash_path[1]);
    g_free(flash_path[0]);
    g_free(flash_path[1]);
    return ret;
}
