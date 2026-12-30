/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Two Bedrocks joined by NUMAlink 3, as in a two-chassis Origin 300.
 * Empty-machine R10000 supplies qtest address space only; no firmware runs.
 * Register tests require link-up from reset and route 0 peer reads/writes.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define A_PATH      "/machine/peripheral/a"
#define RA_PATH     "/machine/peripheral/ra"
#define RB_PATH     "/machine/peripheral/rb"
#define B_PATH      "/machine/peripheral/b"
#define CABLE_PATH  "/machine/peripheral/cable"
#define A_BASE      UINT64_C(0x10000000)
#define B_BASE      UINT64_C(0x20000000)

#define MACHINE_BASE \
    "-M none -cpu R10000 -m 256M " \
    "-object memory-backend-ram,id=dma,size=2M " \
    "-device sgi-bedrock,id=a,revision=2,dma-memory=/objects/dma/dma[0] " \
    "-device sgi-bedrock,id=b,revision=2,dma-memory=/objects/dma/dma[0]%s "
#define MACHINE MACHINE_BASE \
    "-device sgi-net-cable,id=cable,end0=" A_PATH ",end1=" B_PATH " -S"

#define LB(base, reg)       ((base) + UINT64_C(0x600000) + (reg))
#define NI(base, reg)       ((base) + UINT64_C(0x680000) + (reg))
#define RTC_LOCAL           0x4200
#define RT_COUNTER(base)    ((base) + UINT64_C(0x30100))
/* (maximum count + 1) * 10 ns: 100 at reset, 79 and 159 as written below. */
#define RT_TICK_NS          1010
#define RT_TICK_79_NS       800
#define RT_TICK_159_NS      1600
#define REVISION            0x0000
#define SCRATCH(n)          (0x8000 + (n) * 8)
#define VECTOR_PARAMS       0xc000
#define VECTOR_ROUTE        0xc008
#define VECTOR_DATA         0xc010
#define VECTOR_STATUS       0xc020
#define VECTOR_RETURN       0xc028
#define VECTOR_READ         0xc030
#define VECTOR_STATUS_CLEAR 0xc038
#define PORT_STATUS         0x0000
#define LINK_UP             (UINT64_C(1) << 1)

/* Hub-relative offsets, as the parameters register's address field holds. */
#define HUB_REVISION        UINT64_C(0x600000)
#define HUB_SCRATCH(n)      (UINT64_C(0x608000) + (n) * 8)
#define HUB_VECTOR_PARAMS   UINT64_C(0x60c000)

#define TYPE_WRITE          UINT64_C(1)
#define WRITE_ID(n)         ((uint64_t)(n) << 32)
#define REQUEST_ID(n)       ((uint64_t)(n) << 40)
#define STATUS_ECHO         ((UINT64_C(0x1fffff) << 3) | \
                             (UINT64_C(0xff) << 32) | \
                             (UINT64_C(0x7ff) << 40))
#define STATUS_ERROR        UINT64_C(7)
#define STATUS_SOURCE       (UINT64_C(0x7ff) << 51)
#define STATUS_OVERRUN      (UINT64_C(1) << 62)
#define STATUS_VALID        (UINT64_C(1) << 63)
#define SENTINEL            UINT64_C(0xdeadbeefdeadbeef)

#define BEDROCK_IDENTITY    ((UINT64_C(0x24) << 1) | 1 | \
                             (UINT64_C(0x3012) << 12) | (UINT64_C(2) << 28))

static void wire(QTestState *s, const char *bedrock)
{
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'net-cable','value':%s}}",
        bedrock, CABLE_PATH);
}

static void attach(QTestState *s, const char *path, const char *property,
                   const char *cable)
{
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':%s,'value':%s}}",
        path, property, cable);
}

static void cable_down(QTestState *s, const char *path, bool down)
{
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'down','value':%i}}", path, down);
}

static QTestState *routers_start_extra(const char *target_options,
                                       const char *extra)
{
    QTestState *s = qtest_initf(MACHINE_BASE
        "-device sgi-l1,id=l1,brick-type=router "
        "-device sgi-l1-uart,id=uart,controller=l1 "
        "-device sgi-sn1-router,id=ra,l1-uart=uart "
        "-device sgi-sn1-router,id=rb "
        "-device sgi-net-cable,id=source,end0=" A_PATH
        ",end1=" RA_PATH ",end1-index=2 "
        "-device sgi-net-cable,id=middle,end0=" RA_PATH
        ",end0-index=5,end1=" RB_PATH ",end1-index=7 "
        "-device sgi-net-cable,id=target,end0=" RB_PATH
        ",end0-index=4,end1=" B_PATH " -S %s", target_options, extra);

    attach(s, A_PATH, "net-cable", "/machine/peripheral/source");
    attach(s, B_PATH, "net-cable", "/machine/peripheral/target");
    attach(s, RA_PATH, "port2-cable", "/machine/peripheral/source");
    attach(s, RA_PATH, "port5-cable", "/machine/peripheral/middle");
    attach(s, RB_PATH, "port7-cable", "/machine/peripheral/middle");
    attach(s, RB_PATH, "port4-cable", "/machine/peripheral/target");
    qtest_sysbus_mmio_map(s, A_PATH, 0, A_BASE);
    qtest_sysbus_mmio_map(s, B_PATH, 0, B_BASE);
    return s;
}

static QTestState *routers_start(const char *target_options)
{
    return routers_start_extra(target_options, "");
}

static void set_down(QTestState *s, bool down)
{
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'down','value':%i}}", CABLE_PATH, down);
}

static QTestState *pair_start(const char *extra)
{
    QTestState *s = qtest_initf(MACHINE " %s", "", extra);

    wire(s, A_PATH);
    wire(s, B_PATH);
    qtest_sysbus_mmio_map(s, A_PATH, 0, A_BASE);
    qtest_sysbus_mmio_map(s, B_PATH, 0, B_BASE);
    return s;
}

/*
 * The firmware's own launch: read status clear, seed read data (and, as the
 * PROM's POD primitive does, the return route), write the route and, for a
 * write, the data, then parameters last. Returns status.
 */
static uint64_t vector_launch(QTestState *s, uint64_t base, uint64_t route,
                              uint64_t params, uint64_t data)
{
    (void)qtest_readq(s, LB(base, VECTOR_STATUS_CLEAR));
    qtest_writeq(s, LB(base, VECTOR_READ), SENTINEL);
    qtest_writeq(s, LB(base, VECTOR_RETURN), SENTINEL);
    qtest_writeq(s, LB(base, VECTOR_ROUTE), route);
    qtest_writeq(s, LB(base, VECTOR_DATA), data);
    qtest_writeq(s, LB(base, VECTOR_PARAMS), params);
    return qtest_readq(s, LB(base, VECTOR_STATUS));
}

/* Return route and source are not established; every reply leaves 0. */
static void assert_unobserved_fields_clear(QTestState *s, uint64_t base,
                                           uint64_t status)
{
    g_assert_cmphex(status & STATUS_SOURCE, ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(base, VECTOR_RETURN)), ==, 0);
}

static void assert_good_reply(uint64_t status, uint64_t params)
{
    g_assert_cmphex(status & STATUS_VALID, ==, STATUS_VALID);
    g_assert_cmphex(status & STATUS_OVERRUN, ==, 0);
    /* Bits 2:0 echo the request type: 0 for a read, 1 for a write. */
    g_assert_cmphex(status & STATUS_ERROR, ==, params & TYPE_WRITE);
    g_assert_cmphex(status & STATUS_ECHO, ==, params & STATUS_ECHO);
}

/*
 * Link-up comes from the cable, from reset, with nothing written to either
 * network interface; the stock PROM only polls bit 1. Marking the cable down
 * takes it away on both sides at once, and back up restores it. Bits 0 and 2
 * and the reserved M-mode bit 18 stay clear.
 */
static void test_link_follows_the_cable(void)
{
    QTestState *s = pair_start("");

    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, LINK_UP);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, LINK_UP);
    set_down(s, true);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, 0);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, 0);
    set_down(s, false);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, LINK_UP);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, LINK_UP);
    qtest_quit(s);
}

/*
 * A Bedrock whose cable reference is never wired has no link and reads the
 * uncabled value, bit 0 alone: the guest's bus-error handler reads port
 * status first and treats bits 1:0 = 0 as a link reset. A write leaves it
 * alone, and the cabled pair above keeps bit 0 clear.
 */
static void test_unwired_port_has_no_link(void)
{
    QTestState *s = qtest_initf(MACHINE, "");

    qtest_sysbus_mmio_map(s, A_PATH, 0, A_BASE);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, 1);
    qtest_writeq(s, NI(A_BASE, PORT_STATUS), 0xffffffffffffffffULL);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, 1);
    qtest_quit(s);
}

/*
 * A node counts its own clock while its control has use-internal set, or
 * another node drives the global clock (use-internal and bit 0). The
 * kernel's sequence: every node to 0x4f0, a count into every interface,
 * node 0 alone to 0x1000004f1.
 */
static void test_global_clock_follows_the_driving_node(void)
{
    QTestState *s = pair_start("");
    uint64_t a = RT_COUNTER(A_BASE), b = RT_COUNTER(B_BASE);

    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    qtest_clock_set(s, 0);
    qtest_writeq(s, a, 0);
    qtest_writeq(s, b, 0);
    qtest_clock_step(s, 20 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, a), ==, 20);
    g_assert_cmphex(qtest_readq(s, b), ==, 20);

    /* Node B still has its reset control, use-internal set, and counts on. */
    qtest_writeq(s, LB(A_BASE, RTC_LOCAL), 0x4f0);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, a), ==, 20);
    g_assert_cmphex(qtest_readq(s, b), ==, 30);

    qtest_writeq(s, LB(B_BASE, RTC_LOCAL), 0x4f0);
    qtest_writeq(s, a, 100);
    qtest_writeq(s, b, 100);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, a), ==, 100);
    g_assert_cmphex(qtest_readq(s, b), ==, 100);

    /* Node A drives; node B follows it. */
    qtest_writeq(s, LB(A_BASE, RTC_LOCAL), 0x1000004f1);
    qtest_clock_step(s, 8 * RT_TICK_79_NS);
    g_assert_cmphex(qtest_readq(s, a), ==, 108);
    g_assert_cmphex(qtest_readq(s, b), ==, 108);

    /* B's own field says 79; it counts at the driver's rate, 159. */
    qtest_writeq(s, LB(A_BASE, RTC_LOCAL), 0x1000009f1);
    qtest_clock_step(s, 4 * RT_TICK_159_NS);
    g_assert_cmphex(qtest_readq(s, a), ==, 112);
    g_assert_cmphex(qtest_readq(s, b), ==, 112);

    /* Node A stops driving: both hold together. */
    qtest_writeq(s, LB(A_BASE, RTC_LOCAL), 0x4f0);
    qtest_clock_step(s, 8 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, a), ==, 112);
    g_assert_cmphex(qtest_readq(s, b), ==, 112);
    qtest_quit(s);
}

/*
 * Route 0 reads the peer's register, not the launcher's: each side's scratch
 * 0 holds a different value, and each side reads the other's. The reply
 * echoes the launch and read data replaces the sentinel. The status-clear
 * read is what lets the next launch succeed; without it the second launch
 * finds status still valid and only marks overrun.
 */
static void test_route_zero_reads_the_peer(void)
{
    QTestState *s = pair_start("");
    const uint64_t params = HUB_SCRATCH(0) | REQUEST_ID(0x1c8);
    uint64_t status, retained;

    qtest_writeq(s, LB(A_BASE, SCRATCH(0)), 0xaaaa0000aaaa0000ULL);
    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), 0xbbbb0000bbbb0000ULL);

    status = vector_launch(s, A_BASE, 0, params, 0);
    assert_good_reply(status, params);
    assert_unobserved_fields_clear(s, A_BASE, status);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==,
                    0xbbbb0000bbbb0000ULL);

    status = vector_launch(s, B_BASE, 0, params | WRITE_ID(0x5a), 0);
    assert_good_reply(status, params | WRITE_ID(0x5a));
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, VECTOR_READ)), ==,
                    0xaaaa0000aaaa0000ULL);

    /* Reading status clear returns the reply and clears it. */
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_STATUS_CLEAR)) &
                    STATUS_VALID, ==, STATUS_VALID);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_STATUS)), ==, 0);

    /* A launch over an unread reply is an overrun and nothing else. */
    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), 0x1234);
    qtest_writeq(s, LB(A_BASE, VECTOR_PARAMS), params);
    qtest_writeq(s, LB(A_BASE, VECTOR_PARAMS), params);
    status = qtest_readq(s, LB(A_BASE, VECTOR_STATUS));
    g_assert_cmphex(status & (STATUS_VALID | STATUS_OVERRUN), ==,
                    STATUS_VALID | STATUS_OVERRUN);

    /* A zero write to status clear clears a valid reply too. */
    qtest_writeq(s, LB(A_BASE, VECTOR_STATUS_CLEAR), 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_STATUS)), ==, 0);
    /* So does a write of zero to status itself; a nonzero write does not. */
    qtest_writeq(s, LB(A_BASE, VECTOR_PARAMS), params);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_STATUS)) & STATUS_VALID,
                    ==, STATUS_VALID);
    qtest_writeq(s, LB(A_BASE, VECTOR_RETURN), SENTINEL);
    qtest_writeq(s, LB(A_BASE, VECTOR_READ), SENTINEL);
    retained = qtest_readq(s, LB(A_BASE, VECTOR_STATUS));

    qtest_writeq(s, LB(A_BASE, VECTOR_STATUS), UINT64_MAX);
    qtest_writeq(s, LB(A_BASE, VECTOR_STATUS_CLEAR), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_STATUS)), ==, retained);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    qtest_writeq(s, LB(A_BASE, VECTOR_STATUS), 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_STATUS)), ==, 0);
    qtest_quit(s);
}

/*
 * The node-number paths the master uses on a peer: a vector write of the
 * peer's scratch 1, where a peer with processors waits for its number, and a
 * read-modify-write of a headless peer's revision word. Each changes the peer
 * and not the launcher.
 */
static void test_route_zero_writes_the_peer(void)
{
    QTestState *s = pair_start("");
    uint64_t params, status, revision;

    qtest_writeq(s, LB(A_BASE, SCRATCH(1)), 0x4000000fffULL);
    qtest_writeq(s, LB(B_BASE, SCRATCH(1)), 0x4000000fffULL);
    params = HUB_SCRATCH(1) | REQUEST_ID(0x7b) | WRITE_ID(0x11) | TYPE_WRITE;
    status = vector_launch(s, A_BASE, 0, params, 0x4000000001ULL);
    assert_good_reply(status, params);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(1))), ==,
                    0x4000000001ULL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, SCRATCH(1))), ==,
                    0x4000000fffULL);
    /* A write leaves read data as the launcher seeded it. */
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);

    params = HUB_REVISION | REQUEST_ID(0x1c8);
    status = vector_launch(s, A_BASE, 0, params, 0);
    assert_good_reply(status, params);
    revision = qtest_readq(s, LB(A_BASE, VECTOR_READ));
    g_assert_cmphex(revision, ==, BEDROCK_IDENTITY);
    revision = (revision & ~(UINT64_C(0xff) << 32)) | (UINT64_C(1) << 32);
    params = HUB_REVISION | REQUEST_ID(0x7b) | TYPE_WRITE;
    status = vector_launch(s, A_BASE, 0, params, revision);
    assert_good_reply(status, params);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, REVISION)), ==,
                    BEDROCK_IDENTITY | (UINT64_C(1) << 32));
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, REVISION)), ==,
                    BEDROCK_IDENTITY);
    qtest_quit(s);
}

/*
 * What latches no reply: a nonzero route, which a Bedrock at the other end of
 * a direct cable cannot forward, and any route while the cable is down.
 * Hardware's answer to either is unknown; the model's is silence, so the
 * firmware's own poll times out. The peer is untouched either way.
 */
static void test_unroutable_launch_latches_nothing(void)
{
    QTestState *s = pair_start("");
    uint64_t params = HUB_SCRATCH(1) | REQUEST_ID(0x7b) | TYPE_WRITE;

    qtest_writeq(s, LB(B_BASE, SCRATCH(1)), 0x0fff);
    g_assert_cmphex(vector_launch(s, A_BASE, 1, params, 0x1), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(1))), ==, 0x0fff);

    set_down(s, true);
    g_assert_cmphex(vector_launch(s, A_BASE, 0, params, 0x1), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(1))), ==, 0x0fff);
    params = HUB_SCRATCH(1) | REQUEST_ID(0x1c8);
    g_assert_cmphex(vector_launch(s, A_BASE, 0, params, 0), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    qtest_quit(s);
}

/*
 * A peer that has nothing at the addressed offset refuses it without a reply.
 */
static void test_refused_offset_has_no_reply(void)
{
    g_autofree char *log = g_strdup_printf("%s/sn1-refused-offset-XXXXXX.log",
                                           g_get_tmp_dir());
    g_autofree char *extra = NULL;
    g_autofree char *found = NULL;
    const uint64_t params = UINT64_C(0xfffff8) | REQUEST_ID(0x1c8);
    QTestState *s;
    uint64_t status;
    int fd = g_mkstemp(log);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-d guest_errors -D %s", log);
    s = pair_start(extra);
    status = vector_launch(s, A_BASE, 0, params, 0);

    g_assert_cmphex(status, ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    qtest_quit(s);
    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_nonnull(strstr(found, "refused (error 4)"));
    g_assert_cmpint(unlink(log), ==, 0);
}

static void withhold_scratch1(QTestState *s, const char *bedrock,
                              unsigned int slot, uint64_t value)
{
    g_autofree char *spec = g_strdup_printf("%u:0x%" PRIx64, slot, value);

    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'x-test-withhold-scratch1','value':%s}}",
        bedrock, spec);
}

static void release_scratch1(QTestState *s, const char *bedrock,
                             unsigned int slot)
{
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'x-test-release-scratch1','value':%u}}",
        bedrock, slot);
}

/*
 * The master tells a peer its NASID by a vector write of the peer's scratch
 * 1, while the peer's own processors may still be parked with a withheld post
 * there (the reset-barrier park, sgi-bedrock.c). Those posts reached the
 * register first on hardware, so they land before the write, oldest first,
 * and the park ending later changes nothing: the NASID stays. A vector read
 * sees the posts the same way. The withheld state is placed through the
 * test-only properties, since no processor of B runs here.
 */
static void test_peer_scratch1_write_follows_withheld_posts(void)
{
    QTestState *s = pair_start("");
    const uint64_t write = HUB_SCRATCH(1) | REQUEST_ID(0x7b) | TYPE_WRITE;
    const uint64_t read = HUB_SCRATCH(1) | REQUEST_ID(0x1c8);
    uint64_t status;

    qtest_writeq(s, LB(B_BASE, SCRATCH(1)), 0x4000000fffULL);
    withhold_scratch1(s, B_PATH, 2, 0x2222);
    withhold_scratch1(s, B_PATH, 0, 0x4000001fffULL);
    status = vector_launch(s, A_BASE, 0, read, 0);
    assert_good_reply(status, read);
    /* Both posts landed, slot 2's first: slot 0's is the value read. */
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==,
                    0x4000001fffULL);

    withhold_scratch1(s, B_PATH, 1, 0x4000002fffULL);
    status = vector_launch(s, A_BASE, 0, write, 0x4000000001ULL);
    assert_good_reply(status, write);
    release_scratch1(s, B_PATH, 1);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(1))), ==,
                    0x4000000001ULL);
    qtest_quit(s);
}

static void test_two_router_vector_reply(void)
{
    QTestState *s = routers_start("");
    const uint64_t params = HUB_SCRATCH(0) | REQUEST_ID(0x1c8);
    uint64_t status;

    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), UINT64_C(0x123456789abcdef0));
    status = vector_launch(s, A_BASE, 0x45, params, 0);
    assert_good_reply(status, params);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==,
                    UINT64_C(0x123456789abcdef0));
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, 0x27);

    cable_down(s, "/machine/peripheral/source", true);
    g_assert_cmphex(vector_launch(s, A_BASE, 0x45, params, 0), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    cable_down(s, "/machine/peripheral/source", false);

    cable_down(s, "/machine/peripheral/middle", true);
    status = vector_launch(s, A_BASE, 0x45, params, 0);
    g_assert_cmphex(status, ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    cable_down(s, "/machine/peripheral/middle", false);

    cable_down(s, "/machine/peripheral/target", true);
    status = vector_launch(s, A_BASE, 0x45, params, 0);
    g_assert_cmphex(status, ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    qtest_quit(s);
}

/*
 * A router port cabled to the launcher itself. The firmware walks every port
 * of a router it finds, and the walk reaches the launcher through the router
 * and back. The request performs on the launcher's own registers and the
 * reply is valid; the launcher's local block is already mid-launch when the
 * request arrives.
 */
static void test_router_loopback_reads_the_launcher(void)
{
    QTestState *s = routers_start("");
    const uint64_t params = HUB_REVISION | REQUEST_ID(0x1c8);
    uint64_t status;

    status = vector_launch(s, A_BASE, 0x2, params, 0);
    assert_good_reply(status, params);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==,
                    qtest_readq(s, LB(A_BASE, REVISION)));
    qtest_quit(s);
}

/*
 * A looped write that lands on the launcher's own vector parameters would
 * start a second launch from inside the first. The second is refused and
 * the first still ends with its own reply, type and echo included.
 */
static void test_router_loopback_refuses_a_nested_launch(void)
{
    g_autofree char *log = g_strdup_printf("%s/sn1-link-nested-XXXXXX.log",
                                           g_get_tmp_dir());
    g_autofree char *extra = NULL;
    g_autofree char *found = NULL;
    const uint64_t inner = HUB_REVISION | REQUEST_ID(0x123);
    const uint64_t params = HUB_VECTOR_PARAMS | REQUEST_ID(0x7b) | TYPE_WRITE;
    QTestState *s;
    uint64_t status;
    int fd = g_mkstemp(log);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-d guest_errors -D %s", log);
    s = routers_start_extra("", extra);

    status = vector_launch(s, A_BASE, 0x2, params, inner);
    assert_good_reply(status, params);
    qtest_quit(s);

    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_nonnull(strstr(found, "vector launch from inside a vector "
                                   "launch refused"));
    g_assert_cmpint(unlink(log), ==, 0);
}

static void main_power(QTestState *s, const char *path, bool on)
{
    qtest_set_irq_in(s, path, "main-power", 0, on);
}

static void test_routed_powered_off_target_has_no_reply(void)
{
    QTestState *s = routers_start("");
    const uint64_t params = HUB_SCRATCH(0) | REQUEST_ID(0x1c8);

    assert_good_reply(vector_launch(s, A_BASE, 0x45, params, 0), params);
    main_power(s, B_PATH, false);
    g_assert_cmphex(vector_launch(s, A_BASE, 0x45, params, 0), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    main_power(s, B_PATH, true);
    assert_good_reply(vector_launch(s, A_BASE, 0x45, params, 0), params);
    qtest_quit(s);
}

/*
 * A Bedrock without main power reports its port disabled to the cable, so
 * the peer finds the link lost and reads port status with link-up clear, the
 * same value a cable marked down gives. Power returning brings the link up
 * again with nothing written to either side.
 */
static void test_unpowered_peer_reads_link_down(void)
{
    QTestState *s = pair_start("");

    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, LINK_UP);
    main_power(s, B_PATH, false);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, 0);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, 0);
    main_power(s, B_PATH, true);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, PORT_STATUS)), ==, LINK_UP);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, LINK_UP);
    qtest_quit(s);
}

/*
 * The router facing an unpowered Bedrock clears that port's link bit and
 * leaves its other port alone. Router B is read through router A by route.
 */
#define ROUTER_PORT_LINK(p) (UINT64_C(1) << (35 + 2 * (p)))

static void test_unpowered_node_clears_the_router_port(void)
{
    QTestState *s = routers_start("");
    const uint64_t params = REQUEST_ID(0x1c8);

    assert_good_reply(vector_launch(s, A_BASE, 0x5, params, 0), params);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)) &
                    (ROUTER_PORT_LINK(4) | ROUTER_PORT_LINK(7)), ==,
                    ROUTER_PORT_LINK(4) | ROUTER_PORT_LINK(7));
    main_power(s, B_PATH, false);
    assert_good_reply(vector_launch(s, A_BASE, 0x5, params, 0), params);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)) &
                    (ROUTER_PORT_LINK(4) | ROUTER_PORT_LINK(7)), ==,
                    ROUTER_PORT_LINK(7));
    main_power(s, B_PATH, true);
    assert_good_reply(vector_launch(s, A_BASE, 0x5, params, 0), params);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)) &
                    ROUTER_PORT_LINK(4), ==, ROUTER_PORT_LINK(4));
    qtest_quit(s);
}

static void test_router_table_vector_words(void)
{
    QTestState *s = routers_start("");
    const uint64_t addresses[] = { 0x10118, 0x10228, 0x40968, 0x40de8 };
    const uint64_t values[] = {
        UINT64_C(0xa5c3f00d17654321), UINT64_C(0x5a3c0ff0fedcba98),
        UINT64_C(0x12345678abcdef09), UINT64_C(0xfedcba9876543210),
    };
    /* Global entries keep one 4-bit slot, local entries three. */
    const uint64_t masks[] = { 0xf, 0xfff, 0xf, 0xfff };

    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        uint64_t params = addresses[i] | TYPE_WRITE | REQUEST_ID(i + 1);
        uint64_t status = vector_launch(s, A_BASE, 0, params, values[i]);

        assert_good_reply(status, params);
        g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, 0);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        uint64_t params = addresses[i] | REQUEST_ID(i + 1);
        uint64_t status = vector_launch(s, A_BASE, 0, params, 0);

        assert_good_reply(status, params);
        g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==,
                        values[i] & masks[i]);
        status = vector_launch(s, A_BASE, 0, params + 8, 0);
        assert_good_reply(status, params + 8);
        g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, 0);
    }
    qtest_quit(s);
}

static void test_unsupported_vector_type(void)
{
    QTestState *s = routers_start("");
    const uint64_t baseline = UINT64_C(0x123456789abcdef0);
    uint64_t status = vector_launch(s, A_BASE, 0, 0x10100 | TYPE_WRITE,
                                    baseline);

    assert_good_reply(status, 0x10100 | TYPE_WRITE);
    for (unsigned type = 2; type <= 3; type++) {
        uint64_t params = 0x10100 | REQUEST_ID(0x155) |
                          WRITE_ID(0x5a) | type;

        status = vector_launch(s, A_BASE, 0, params, UINT64_MAX);
        g_assert_cmphex(status, ==, 0);
        g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==,
                        SENTINEL);
        g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
        status = vector_launch(s, A_BASE, 0, 0x10100, 0);
        assert_good_reply(status, 0x10100);
        g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==,
                        baseline & 0xf);
    }
    qtest_quit(s);
}

static void test_router_uart_vector(void)
{
    QTestState *s = routers_start("");
    uint64_t status;

    status = vector_launch(s, A_BASE, 0, 0x258 | TYPE_WRITE, 0x80);
    assert_good_reply(status, 0x258 | TYPE_WRITE);
    status = vector_launch(s, A_BASE, 0, 0x240 | TYPE_WRITE, 0x12ab);
    assert_good_reply(status, 0x240 | TYPE_WRITE);
    status = vector_launch(s, A_BASE, 0, 0x248 | TYPE_WRITE, 0x34cd);
    assert_good_reply(status, 0x248 | TYPE_WRITE);
    status = vector_launch(s, A_BASE, 0, 0x240, 0);
    assert_good_reply(status, 0x240);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, 0xab);
    status = vector_launch(s, A_BASE, 0, 0x248, 0);
    assert_good_reply(status, 0x248);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, 0xcd);
    status = vector_launch(s, A_BASE, 0x5, 0x240, 0);
    g_assert_cmphex(status, ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, SENTINEL);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_RETURN)), ==, SENTINEL);
    status = vector_launch(s, A_BASE, 0, 0x240, 0);
    assert_good_reply(status, 0x240);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, VECTOR_READ)), ==, 0xab);
    qtest_quit(s);
}

#define NI_PORT_RESET  0x0008
#define NI_RESET_ENABLE 0x0010

/*
 * Port reset, bit 1 of A's reset register, sends a warm reset over the link.
 * B resets (its LB scratch 0 clears, the reset equation the link bring-up
 * checklist uses) only while B's reset enable permits it, and not when the
 * cable is down; A is untouched by bit 1.
 */
static void test_port_reset_crosses_the_link(void)
{
    QTestState *s = pair_start("");

    qtest_writeq(s, LB(A_BASE, SCRATCH(0)), 0xa0);
    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), 0xb0);
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 0);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0xb0);

    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 1);
    set_down(s, true);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0xb0);

    set_down(s, false);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, SCRATCH(0))), ==, 0xa0);
    qtest_quit(s);
}

#define NI_PORT_ERRORS (UINT64_C(0x0100))
#define LINK_RESET_IN  (UINT64_C(1) << 52)

/*
 * A warm reset the hub does not take sets port errors bit 52, "link reset in"
 * (an approximation: the bit's name is established, that a refusal sets it is
 * inferred), and nothing else: the refused hub keeps running with its
 * registers as they were, and the sender is not marked. A hub that is off is
 * never reached, so it latches nothing. A reset the hub takes leaves no
 * latch, as the reset cleared the interface's registers.
 */
static void test_refused_port_reset_latches_link_reset_in(void)
{
    QTestState *s = pair_start("");

    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), 0xb0);
    qtest_writeq(s, LB(B_BASE, SCRATCH(1)), 0xb1);
    qtest_writeq(s, LB(B_BASE, SCRATCH(2)), 0xb2);
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 0);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_PORT_ERRORS)), ==,
                    LINK_RESET_IN);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, NI_PORT_ERRORS)), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0xb0);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(1))), ==, 0xb1);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(2))), ==, 0xb2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, REVISION)), ==,
                    BEDROCK_IDENTITY);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, LINK_UP);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_RESET_ENABLE)), ==, 0);

    /* A reset the hub takes clears the latch with the rest of the registers. */
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 1);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_PORT_ERRORS)), ==, 0);

    /*
     * A hub that is off is not reached, with its enable clear or set. It
     * answers nothing while off, so what the reset did shows once the supply
     * is back: no latch, and registers, identity and link as they were.
     */
    for (unsigned enable = 0; enable <= 1; enable++) {
        qtest_writeq(s, LB(B_BASE, SCRATCH(0)), 0xb0);
        qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), enable);
        main_power(s, B_PATH, false);
        qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
        main_power(s, B_PATH, true);
        g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_PORT_ERRORS)), ==, 0);
        g_assert_cmphex(qtest_readq(s, NI(A_BASE, NI_PORT_ERRORS)), ==, 0);
        g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0xb0);
        g_assert_cmphex(qtest_readq(s, LB(B_BASE, REVISION)), ==,
                        BEDROCK_IDENTITY);
        g_assert_cmphex(qtest_readq(s, NI(B_BASE, PORT_STATUS)), ==, LINK_UP);
        g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_RESET_ENABLE)), ==,
                        enable);
    }
    qtest_quit(s);
}

/*
 * The reset crosses two routers when each lets it: router A takes an arrival
 * on its port 2 when protection configuration bit 1 is set and passes it out
 * of port 5 when that port's reset mask has bit 1 set; router B takes it on
 * port 7 (bit 6) and passes it out of port 4 (mask bit 6). The reading of
 * the mask direction is inferred, and this pins it. The routers keep every
 * register, whatever the outcome.
 */
#define ROUTER_PROTECTION    UINT64_C(0x10)
#define ROUTER_MASK_PORT5    UINT64_C(0x30018)
#define ROUTER_MASK_PORT4    UINT64_C(0x20818)
#define TO_ROUTER_A          0x0
#define TO_ROUTER_B          0x5

static void router_set(QTestState *s, uint64_t route, uint64_t reg,
                       uint64_t value)
{
    uint64_t params = reg | TYPE_WRITE | REQUEST_ID(0x21);

    assert_good_reply(vector_launch(s, A_BASE, route, params, value), params);
}

static uint64_t router_get(QTestState *s, uint64_t route, uint64_t reg)
{
    uint64_t params = reg | REQUEST_ID(0x22);

    assert_good_reply(vector_launch(s, A_BASE, route, params, 0), params);
    return qtest_readq(s, LB(A_BASE, VECTOR_READ));
}

static void routed_reset_setup(QTestState *s, uint64_t a_permit,
                               uint64_t a_mask, uint64_t b_permit,
                               uint64_t b_mask)
{
    router_set(s, TO_ROUTER_A, ROUTER_PROTECTION, a_permit);
    router_set(s, TO_ROUTER_A, ROUTER_MASK_PORT5, a_mask);
    router_set(s, TO_ROUTER_B, ROUTER_PROTECTION, b_permit);
    router_set(s, TO_ROUTER_B, ROUTER_MASK_PORT4, b_mask);
}

static void routed_reset_check_routers(QTestState *s, uint64_t a_permit,
                                       uint64_t a_mask, uint64_t b_permit,
                                       uint64_t b_mask)
{
    g_assert_cmphex(router_get(s, TO_ROUTER_A, ROUTER_PROTECTION), ==,
                    a_permit);
    g_assert_cmphex(router_get(s, TO_ROUTER_A, ROUTER_MASK_PORT5), ==, a_mask);
    g_assert_cmphex(router_get(s, TO_ROUTER_B, ROUTER_PROTECTION), ==,
                    b_permit);
    g_assert_cmphex(router_get(s, TO_ROUTER_B, ROUTER_MASK_PORT4), ==, b_mask);
}

static void test_port_reset_crosses_two_routers_by_permit_and_mask(void)
{
    static const struct {
        uint64_t a_permit, a_mask, b_permit, b_mask;
        const char *why;
    } closed[] = {
        { 0, 0x02, 0x40, 0x40, "router A's permit is clear" },
        { 0x02, 0x02, 0, 0x40, "router B's permit is clear" },
        { 0x02, 0, 0x40, 0x40, "router A's mask is clear" },
        { 0x02, 0x01, 0x40, 0x40, "router A's mask names another arrival" },
        { 0x02, 0x02, 0x40, 0x02, "router B's mask names another arrival" },
        { 0x01, 0x02, 0x40, 0x40, "router A's permit names another arrival" },
    };
    QTestState *s = routers_start("");

    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), 0xb0);
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(closed); i++) {
        g_test_message("closed: %s", closed[i].why);
        routed_reset_setup(s, closed[i].a_permit, closed[i].a_mask,
                           closed[i].b_permit, closed[i].b_mask);
        qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
        /* Stopped on the way: B is not reset, and nothing marks it. */
        g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0xb0);
        g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_PORT_ERRORS)), ==, 0);
        routed_reset_check_routers(s, closed[i].a_permit, closed[i].a_mask,
                                   closed[i].b_permit, closed[i].b_mask);
    }

    /* Open end to end, and B's enable clear: B refuses and latches bit 52. */
    routed_reset_setup(s, 0x02, 0x02, 0x40, 0x40);
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 0);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0xb0);
    g_assert_cmphex(qtest_readq(s, NI(B_BASE, NI_PORT_ERRORS)), ==,
                    LINK_RESET_IN);
    g_assert_cmphex(qtest_readq(s, NI(A_BASE, NI_PORT_ERRORS)), ==, 0);
    routed_reset_check_routers(s, 0x02, 0x02, 0x40, 0x40);

    /* With the enable set B is reset. */
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 1);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0);
    routed_reset_check_routers(s, 0x02, 0x02, 0x40, 0x40);
    qtest_quit(s);
}

/*
 * Partition publication. The stock PROM stores its partition ID in bits 55:48
 * of its own local-block scratch 0 with a read-modify-write that keeps the
 * other 56 bits, and learns a peer's ID by a routed read of the peer's scratch
 * 0. It also tells a headless peer its ID by a routed write of the same byte.
 * Bits 63:56 and 47:0 must survive each of those, and a node's reset must
 * leave the peer's scratch 1 alone, whose bit 38 is the peer's
 * outside-the-reset-space mark.
 */
#define PARTITION_KEEP      UINT64_C(0xff00ffffffffffff)
#define PARTITION_SHIFT     48
#define NIC_AND_FLAGS_A     UINT64_C(0xa5000000a1b2c3d4)
#define NIC_AND_FLAGS_B     UINT64_C(0x5a000000e5f60718)

static uint64_t peer_scratch0_read(QTestState *s, uint64_t from)
{
    uint64_t status = vector_launch(s, from, 0,
                                    HUB_SCRATCH(0) | REQUEST_ID(0x1c8), 0);

    assert_good_reply(status, HUB_SCRATCH(0) | REQUEST_ID(0x1c8));
    return qtest_readq(s, LB(from, VECTOR_READ));
}

static void test_partition_byte_is_published(void)
{
    QTestState *s = pair_start("");
    uint64_t a = NIC_AND_FLAGS_A, b = NIC_AND_FLAGS_B;

    qtest_writeq(s, LB(A_BASE, SCRATCH(0)), a);
    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), b);
    /* Each PROM publishes its own ID with a read-modify-write. */
    a = (qtest_readq(s, LB(A_BASE, SCRATCH(0))) & PARTITION_KEEP) |
        (UINT64_C(1) << PARTITION_SHIFT);
    qtest_writeq(s, LB(A_BASE, SCRATCH(0)), a);
    b = (qtest_readq(s, LB(B_BASE, SCRATCH(0))) & PARTITION_KEEP) |
        (UINT64_C(2) << PARTITION_SHIFT);
    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), b);

    g_assert_cmphex(qtest_readq(s, LB(A_BASE, SCRATCH(0))), ==,
                    UINT64_C(0xa5010000a1b2c3d4));
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==,
                    UINT64_C(0x5a020000e5f60718));
    /* The other node reads the whole word, not a narrowed byte. */
    g_assert_cmphex(peer_scratch0_read(s, A_BASE), ==,
                    UINT64_C(0x5a020000e5f60718));
    g_assert_cmphex(peer_scratch0_read(s, B_BASE), ==,
                    UINT64_C(0xa5010000a1b2c3d4));
    /* The master's routed write of a headless peer's ID keeps the rest. */
    b = (peer_scratch0_read(s, A_BASE) & PARTITION_KEEP) |
        (UINT64_C(7) << PARTITION_SHIFT);
    assert_good_reply(vector_launch(s, A_BASE, 0,
        HUB_SCRATCH(0) | REQUEST_ID(0x7b) | TYPE_WRITE, b),
        HUB_SCRATCH(0) | REQUEST_ID(0x7b) | TYPE_WRITE);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==,
                    UINT64_C(0x5a070000e5f60718));
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, SCRATCH(0))), ==,
                    UINT64_C(0xa5010000a1b2c3d4));
    qtest_quit(s);
}

/*
 * The conflict path (test 3) rests on the reset-space mark surviving the
 * other partition's reset: B's scratch 1 bit 38 stays set when A resets B
 * over the link, though B's scratch 0 clears with the reset.
 */
static void test_reset_space_mark_survives_a_peer_reset(void)
{
    const uint64_t mark = UINT64_C(0x4000000fff);
    QTestState *s = pair_start("");

    qtest_writeq(s, LB(B_BASE, SCRATCH(1)), mark);
    qtest_writeq(s, LB(B_BASE, SCRATCH(0)), UINT64_C(0x0002000000001234));
    qtest_writeq(s, LB(A_BASE, SCRATCH(1)), mark);
    qtest_writeq(s, NI(B_BASE, NI_RESET_ENABLE), 1);
    qtest_writeq(s, NI(A_BASE, NI_PORT_RESET), 2);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(0))), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(B_BASE, SCRATCH(1))), ==, mark);
    g_assert_cmphex(qtest_readq(s, LB(A_BASE, SCRATCH(1))), ==, mark);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn1/bedrock-link/link-follows-the-cable",
                   test_link_follows_the_cable);
    qtest_add_func("sn1/bedrock-link/global-clock-follows-the-driver",
                   test_global_clock_follows_the_driving_node);
    qtest_add_func("sn1/bedrock-link/unwired-port-has-no-link",
                   test_unwired_port_has_no_link);
    qtest_add_func("sn1/bedrock-link/router-table-vector-words",
                   test_router_table_vector_words);
    qtest_add_func("sn1/bedrock-link/unsupported-vector-type",
                   test_unsupported_vector_type);
    qtest_add_func("sn1/bedrock-link/two-router-vector-reply",
                   test_two_router_vector_reply);
    qtest_add_func("sn1/bedrock-link/router-loopback-reads-the-launcher",
                   test_router_loopback_reads_the_launcher);
    qtest_add_func("sn1/bedrock-link/router-loopback-refuses-a-nested-launch",
                   test_router_loopback_refuses_a_nested_launch);
    qtest_add_func("sn1/bedrock-link/unpowered-peer-reads-link-down",
                   test_unpowered_peer_reads_link_down);
    qtest_add_func("sn1/bedrock-link/unpowered-node-clears-the-router-port",
                   test_unpowered_node_clears_the_router_port);
    qtest_add_func("sn1/bedrock-link/routed-powered-off-target-no-reply",
                   test_routed_powered_off_target_has_no_reply);
    qtest_add_func("sn1/bedrock-link/router-uart-vector",
                   test_router_uart_vector);
    qtest_add_func("sn1/bedrock-link/route-zero-reads-the-peer",
                   test_route_zero_reads_the_peer);
    qtest_add_func("sn1/bedrock-link/peer-scratch1-write-follows-withheld-"
                   "posts", test_peer_scratch1_write_follows_withheld_posts);
    qtest_add_func("sn1/bedrock-link/port-reset-crosses-the-link",
                   test_port_reset_crosses_the_link);
    qtest_add_func("sn1/bedrock-link/refused-port-reset-latches-link-reset-in",
                   test_refused_port_reset_latches_link_reset_in);
    qtest_add_func("sn1/bedrock-link/port-reset-crosses-two-routers",
                   test_port_reset_crosses_two_routers_by_permit_and_mask);
    qtest_add_func("sn1/bedrock-link/route-zero-writes-the-peer",
                   test_route_zero_writes_the_peer);
    qtest_add_func("sn1/bedrock-link/unroutable-launch-latches-nothing",
                   test_unroutable_launch_latches_nothing);
    qtest_add_func("sn1/bedrock-link/partition-byte-is-published",
                   test_partition_byte_is_published);
    qtest_add_func("sn1/bedrock-link/reset-space-mark-survives-peer-reset",
                   test_reset_space_mark_survives_a_peer_reset);
    qtest_add_func("sn1/bedrock-link/refused-offset-has-no-reply",
                   test_refused_offset_has_no_reply);
    return g_test_run();
}
