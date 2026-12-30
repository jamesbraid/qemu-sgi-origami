/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The NUMAlink 3 router in SN2 mode, reached by a SHub's vector requests.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/crc-ccitt.h"
#include "qobject/qdict.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

#define LOCAL 0x8000000000ULL
#define GLOBAL 0x800000000ULL
#define NASID_SHIFT 38
#define PEER_NASID 2
#define VEC_DATA 0x110066000ULL
#define VEC_PARMS 0x110066080ULL
#define VEC_ROUTE 0x110066100ULL
#define VEC_RDDATA 0x110074000ULL
#define VEC_STATUS 0x110074100ULL
#define VEC_START (1ULL << 62)
#define VEC_BUSY (1ULL << 63)
#define ROUTE_END 0xf00000000ULL
#define NO_REPLY 0xdeadbeefdeadbeefULL
#define SHUB_CHIP_WORD 0x100000000ULL
#define SHUB_SCRATCH1 0x1101d0080ULL

#define REG0 0x0
#define PORT_WORD 0x18
#define LOCK_POLL 0x518
#define LOCK_FREE 0x118
#define ADVERT 0x100
#define REG_50000 0x50000
/* The controller mailbox: the PROM's UART indices 0 to 3 at 0x240 + 8 * i. */
#define MBOX_TX_DATA 0x240
#define MBOX_TX_STATUS 0x248
#define MBOX_RX_DATA 0x250
#define MBOX_RX_STATUS 0x258
/* Ports 1 to 8, as the PROM's register map lists the blocks. */
static const uint64_t port_block[8] = {
    0x10000, 0x10800, 0x20000, 0x20800, 0x30000, 0x30800, 0x40000, 0x40800,
};
#define PORT_PARAMS 0x0
#define PORT_STATUS 0x8
#define PORT_MASK 0x18
#define PORT_ERROR 0x88
#define META_TABLE 0x100
#define GLOBAL_TABLE 0x100
#define LOCAL_TABLE 0x200

static QTestState *start_with(const char *args)
{
    QTestState *qts = qtest_initf("-machine x-nl3-router-test%s", args);

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return qts;
}

/* A vector request out of NI0; @route is the nibbles after the first. */
static bool vec_request(QTestState *qts, uint64_t route, uint64_t addr,
                        bool write, uint64_t data, uint64_t *value)
{
    /* The operation code, bits 43:35, the PROM puts in every request. */
    uint64_t parms = VEC_START | 0x1c8ULL << 35 | addr | write;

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

static uint64_t rr(QTestState *qts, uint64_t addr)
{
    uint64_t value;

    g_assert_true(vec_request(qts, ROUTE_END, addr, false, 0, &value));
    return value;
}

static void rw(QTestState *qts, uint64_t addr, uint64_t data)
{
    uint64_t value;

    g_assert_true(vec_request(qts, ROUTE_END, addr, true, data, &value));
}

static bool refused(QTestState *qts, uint64_t addr, bool write)
{
    uint64_t value;

    return !vec_request(qts, ROUTE_END, addr, write, 0, &value);
}

static void test_register0(void)
{
    QTestState *qts = start_with(",router-port=5,peer=1,peer-router-port=2");
    uint64_t word = rr(qts, REG0);

    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x3017);
    g_assert_cmphex(word >> 28 & 0xf, ==, 1);
    g_assert_cmphex(word >> 52 & 0xf, ==, 5);
    g_assert_cmphex(word & 1, ==, 1);
    g_assert_cmphex(rr(qts, SHUB_CHIP_WORD), ==, word);
    g_assert_true(refused(qts, SHUB_CHIP_WORD + 8, false));
    g_assert_true(refused(qts, SHUB_CHIP_WORD, true));
    g_assert_true(refused(qts, REG0, true));
    qtest_quit(qts);

    qts = start_with(",router-port=8");
    g_assert_cmphex(rr(qts, REG0) >> 52 & 0xf, ==, 8);
    qtest_quit(qts);
}

static void test_global_registers(void)
{
    QTestState *qts = start_with("");

    g_assert_cmphex(rr(qts, ADVERT), ==, 0);
    rw(qts, ADVERT, 0x0123456789abcdefULL);
    g_assert_cmphex(rr(qts, ADVERT), ==, 0x0123456789abcdefULL);
    rw(qts, 0x10, 0x2f00);
    g_assert_cmphex(rr(qts, 0x10), ==, 0x2f00);
    rw(qts, 0x20, 0x1fe);
    g_assert_cmphex(rr(qts, 0x20), ==, 0x1fe);
    rw(qts, 0x28, 0x4000700);
    g_assert_cmphex(rr(qts, 0x28), ==, 0x4000700);
    g_assert_cmphex(rr(qts, PORT_WORD), ==, 0);
    rw(qts, PORT_WORD, 0xfedcba9876543210ULL);
    g_assert_cmphex(rr(qts, PORT_WORD), ==, 0xfedcba9876543210ULL);
    g_assert_cmphex(rr(qts, 0x30), ==, 0);
    g_assert_cmphex(rr(qts, REG_50000), ==, 0);
    g_assert_true(refused(qts, REG_50000, true));
    g_assert_true(refused(qts, REG_50000 + 8, false));
    qtest_quit(qts);
}

static void test_lock(void)
{
    QTestState *qts = start_with("");

    g_assert_cmphex(rr(qts, LOCK_POLL) & 1, ==, 0);
    g_assert_cmphex(rr(qts, LOCK_POLL) & 1, ==, 1);
    rw(qts, LOCK_FREE, 0);
    g_assert_cmphex(rr(qts, LOCK_POLL) & 1, ==, 0);
    g_assert_cmphex(rr(qts, LOCK_POLL) & 1, ==, 1);
    qtest_quit(qts);
}

static void test_port_blocks(void)
{
    QTestState *qts = start_with("");

    for (unsigned p = 0; p < 8; p++) {
        uint64_t b = port_block[p];

        g_assert_cmphex(rr(qts, b + PORT_STATUS), ==, 0);
        rw(qts, b + PORT_PARAMS, 400);
        rw(qts, b + PORT_STATUS, 0x4000000000ULL | p);
        rw(qts, b + PORT_MASK, 0x80 >> p);
        g_assert_cmphex(rr(qts, b + PORT_PARAMS), ==, 400);
        g_assert_cmphex(rr(qts, b + PORT_STATUS), ==, 0x4000000000ULL | p);
        g_assert_cmphex(rr(qts, b + PORT_MASK), ==, 0x80 >> p);
        g_assert_cmphex(rr(qts, b + PORT_ERROR), ==, 0);
    }
    for (unsigned p = 0; p < 8; p++) {
        g_assert_cmphex(rr(qts, port_block[p] + PORT_STATUS), ==,
                        0x4000000000ULL | p);
    }
    g_assert_true(refused(qts, port_block[2] + PORT_ERROR, true));
    g_assert_true(refused(qts, port_block[2] + 0x20, false));
    g_assert_true(refused(qts, port_block[2] + 0x28, true));
    qtest_quit(qts);
}

static void test_tables(void)
{
    QTestState *qts = start_with("");
    uint64_t b = port_block[2];

    for (unsigned i = 0; i < 128; i++) {
        rw(qts, b + LOCAL_TABLE + 8 * i, 0xa5a5a5 + i);
    }
    for (unsigned i = 0; i < 16; i++) {
        rw(qts, b + META_TABLE + 8 * i, 0x5a5a5a + i);
    }
    for (unsigned i = 0; i < 128; i++) {
        g_assert_cmphex(rr(qts, b + LOCAL_TABLE + 8 * i), ==, 0xa5a5a5 + i);
    }
    for (unsigned i = 0; i < 16; i++) {
        g_assert_cmphex(rr(qts, b + META_TABLE + 8 * i), ==, 0x5a5a5a + i);
    }
    /* Whole 64-bit words, not 32: bit 63 and bit 40 both survive. */
    rw(qts, b + LOCAL_TABLE + 8, 0x8000010000000a5aULL);
    rw(qts, b + META_TABLE + 8, 0x8000010000000a5aULL);
    g_assert_cmphex(rr(qts, b + LOCAL_TABLE + 8), ==, 0x8000010000000a5aULL);
    g_assert_cmphex(rr(qts, b + META_TABLE + 8), ==, 0x8000010000000a5aULL);
    g_assert_cmphex(rr(qts, port_block[1] + LOCAL_TABLE), ==, 0);
    g_assert_cmphex(rr(qts, port_block[3] + META_TABLE), ==, 0);
    g_assert_true(refused(qts, b + LOCAL_TABLE + 8 * 128, false));
    g_assert_true(refused(qts, b + META_TABLE + 8 * 16, false));
    qtest_quit(qts);
}

static void test_forwarding_by_absolute_port(void)
{
    QTestState *qts = start_with(",router-port=3,peer=1,peer-router-port=6");
    uint64_t word;

    g_assert_true(vec_request(qts, 6, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    g_assert_cmphex(word >> 32 & 0x7ff, ==, PEER_NASID);
    g_assert_true(vec_request(qts, 6, SHUB_SCRATCH1, true, 0x1234, &word));
    g_assert_true(vec_request(qts, 6, SHUB_SCRATCH1, false, 0, &word));
    g_assert_cmphex(word, ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SHUB_SCRATCH1), ==, 0);
    g_assert_true(vec_request(qts, 3, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 32 & 0x7ff, ==, 0);
    g_assert_true(vec_request(qts, 0x16, REG0, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x3017);
    g_assert_cmphex(word >> 52 & 0xf, ==, 6);
    g_assert_false(vec_request(qts, 7, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_false(vec_request(qts, 9, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_RDDATA), ==, NO_REPLY);
    qtest_quit(qts);
}

static void test_node_found_through_router(void)
{
    QTestState *qts = start_with(",peer=1,peer-router-port=6");
    uint64_t window = GLOBAL + ((uint64_t)PEER_NASID << NASID_SHIFT);
    uint64_t word;

    qtest_writeq(qts, window + SHUB_SCRATCH1, 0x77);
    g_assert_cmphex(qtest_readq(qts, window + SHUB_SCRATCH1), ==, 0x77);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SHUB_SCRATCH1), ==, 0);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/peer-cable', 'property': 'down', "
        "'value': true}}");
    g_assert_cmphex(qtest_readq(qts, window + SHUB_SCRATCH1), ==, 0);
    g_assert_false(vec_request(qts, 6, SHUB_CHIP_WORD, false, 0, &word));
    qtest_quit(qts);
}

static void test_mailbox_registers(void)
{
    QTestState *qts = start_with("");

    /* Idle and nothing waiting; a word with no L1 attached goes nowhere. */
    g_assert_cmphex(rr(qts, MBOX_TX_STATUS), ==, 0);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS), ==, 0);
    rw(qts, MBOX_TX_DATA, 0x7e7e7e7e7e7e7e7eULL);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS), ==, 0);
    rw(qts, MBOX_RX_STATUS, 0);
    /* Each register takes only the access the PROM makes of it. */
    g_assert_true(refused(qts, MBOX_TX_STATUS, true));
    g_assert_true(refused(qts, MBOX_TX_DATA, false));
    g_assert_true(refused(qts, MBOX_RX_DATA, true));
    g_assert_false(vec_request(qts, ROUTE_END, MBOX_RX_STATUS, true, 1,
                               &(uint64_t) { 0 }));
    /* The 16550's other registers, 0x260 to 0x278, are not there. */
    for (unsigned i = 4; i < 8; i++) {
        g_assert_true(refused(qts, 0x240 + 8 * i, false));
    }
    g_assert_true(refused(qts, 0x238, false));
    qtest_quit(qts);
}

/* The frame check the L1 uses: the CCITT residue 0xf0b8 closes a frame. */
static unsigned frame_build(uint8_t *out, const uint8_t *payload, unsigned n)
{
    uint16_t fcs = ~crc_ccitt(0xffff, payload, n);
    unsigned len = 0;

    out[len++] = 0x7e;
    memcpy(out + len, payload, n);
    len += n;
    out[len++] = fcs & 0xff;
    out[len++] = fcs >> 8;
    out[len++] = 0x7e;
    return len;
}

/* Send a frame as the PROM does: 8 bytes a word, first byte in bits 7:0. */
static void mailbox_send(QTestState *qts, const uint8_t *frame, unsigned n)
{
    for (unsigned i = 0; i < n; i += 8) {
        uint64_t word = 0x7e7e7e7e7e7e7e7eULL;

        g_assert_cmphex(rr(qts, MBOX_TX_STATUS) & 1, ==, 0);
        for (unsigned j = 0; j < 8 && i + j < n; j++) {
            word &= ~(0xffULL << 8 * j);
            word |= (uint64_t)frame[i + j] << 8 * j;
        }
        rw(qts, MBOX_TX_DATA, word);
    }
}

/* Take the reply a word at a time and decode it; 0 when none waited. */
static unsigned mailbox_reply(QTestState *qts, uint8_t *payload)
{
    uint8_t raw[256];
    unsigned n = 0, len = 0;

    while (rr(qts, MBOX_RX_STATUS) & 1) {
        uint64_t word = rr(qts, MBOX_RX_DATA);

        /* The word stays until the PROM takes it. */
        g_assert_cmphex(rr(qts, MBOX_RX_DATA), ==, word);
        for (unsigned j = 0; j < 8; j++) {
            g_assert_cmpuint(n, <, sizeof(raw));
            raw[n++] = word >> 8 * j;
        }
        rw(qts, MBOX_RX_STATUS, 0);
    }
    for (unsigned i = 0; i < n; i++) {
        if (raw[i] == 0x7e) {
            if (len) {
                /* A short last word is padded with the frame flag. */
                for (unsigned k = i + 1; k < n; k++) {
                    g_assert_cmphex(raw[k], ==, 0x7e);
                }
                break;
            }
            continue;
        }
        if (raw[i] == 0x7d) {
            raw[++i] ^= 0x20;
        }
        payload[len++] = raw[i];
    }
    if (len) {
        g_assert_cmphex(crc_ccitt(0xffff, payload, len), ==, 0xf0b8);
        len -= 2;
    }
    return len;
}

static void test_mailbox_reaches_the_l1(void)
{
    QTestState *qts = start_with(",l1=1");
    static const uint8_t request[] = { 0x05, 0x0f, 0xff, 0xf0, 0x06, 0, 3 };
    uint8_t frame[32], payload[256];
    unsigned n = frame_build(frame, request, sizeof(request));

    /* The PROM clears the receive status once at start. */
    rw(qts, MBOX_RX_STATUS, 0);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS), ==, 0);
    mailbox_send(qts, frame, n);
    g_assert_cmpuint(mailbox_reply(qts, payload), ==, 16);
    /* The reply header is 0x20 plus the handle, status 0, two integers. */
    g_assert_cmphex(payload[0], ==, 0x25);
    g_assert_cmphex(ldl_be_p(payload + 1), ==, 0);
    g_assert_cmpuint(payload[5], ==, 2);
    g_assert_cmphex(ldl_be_p(payload + 7), ==, 1 << 6 | 1);
    g_assert_cmphex(ldl_be_p(payload + 12), ==, 'O');
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS), ==, 0);
    qtest_quit(qts);
}

static void test_reset(void)
{
    QTestState *qts = start_with("");

    rw(qts, ADVERT, 1ULL << 40);
    rw(qts, PORT_WORD, 0x1234);
    rw(qts, port_block[4] + PORT_STATUS, 0x55);
    rw(qts, port_block[4] + LOCAL_TABLE + 16, 0xfffff);
    g_assert_cmphex(rr(qts, LOCK_POLL) & 1, ==, 0);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(rr(qts, ADVERT), ==, 0);
    g_assert_cmphex(rr(qts, PORT_WORD), ==, 0);
    g_assert_cmphex(rr(qts, port_block[4] + PORT_STATUS), ==, 0);
    g_assert_cmphex(rr(qts, port_block[4] + LOCAL_TABLE + 16), ==, 0);
    g_assert_cmphex(rr(qts, LOCK_POLL) & 1, ==, 0);
    qtest_quit(qts);
}

static void test_reset_clears_mailbox(void)
{
    QTestState *qts = start_with(",l1=1");
    static const uint8_t request[] = { 0x05, 0x0f, 0xff, 0xf0, 0x06, 0, 3 };
    uint8_t frame[32], payload[256];
    unsigned n = frame_build(frame, request, sizeof(request));

    mailbox_send(qts, frame, n);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS), ==, 1);
    qtest_set_irq_in(qts, "/machine/router", "power", 0, 0);
    qtest_set_irq_in(qts, "/machine/router", "power", 0, 1);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS), ==, 0);
    /* The mailbox works again after the reset. */
    mailbox_send(qts, frame, n);
    g_assert_cmpuint(mailbox_reply(qts, payload), ==, 16);
    qtest_quit(qts);
}

/* A machine the SN2 mode cannot be combined with @option must not start. */
static void assert_conflict(const char *option, const char *message)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-machine", option, "-display", "none",
        "-S", "-qmp", "stdio", NULL
    };

    assert_qtest_launch_rejected(args, message);
}

static void test_conflicts(void)
{
    assert_conflict("x-nl3-router-test,l1-uart=1",
                    "SN2 mode and l1-uart cannot be combined");
    assert_conflict("x-nl3-router-test,diag=1",
                    "SN2 mode and synthetic diagnostics cannot be combined");
    assert_conflict("x-nl3-router-test,diag=2",
                    "SN2 mode and synthetic diagnostics cannot be combined");
}

/* The first reply word the source holds, for the target to match. */
static uint64_t mig_reply_word;

static void mig_put(QTestState *q, bool sn2, bool l1)
{
    rw(q, ADVERT, 0x77);
    g_assert_cmphex(rr(q, LOCK_POLL) & 1, ==, 0);
    if (!sn2) {
        return;
    }
    rw(q, PORT_WORD, 0xfedcba9876543210ULL);
    rw(q, port_block[3] + PORT_STATUS, 0x4000000000ULL | 3);
    rw(q, port_block[3] + LOCAL_TABLE + 16, 0x8000010000000123ULL);
    rw(q, port_block[0] + META_TABLE, 0xabcdefULL);
    if (l1) {
        static const uint8_t request[] = { 0x05, 0x0f, 0xff, 0xf0, 0x06, 0, 3 };
        uint8_t frame[32];

        mailbox_send(q, frame, frame_build(frame, request, sizeof(request)));
        g_assert_cmphex(rr(q, MBOX_RX_STATUS), ==, 1);
        mig_reply_word = rr(q, MBOX_RX_DATA);
    }
}

static void mig_check(QTestState *q, bool sn2, bool target_sn2, bool l1)
{
    g_assert_cmphex(rr(q, ADVERT), ==, 0x77);
    g_assert_cmphex(rr(q, LOCK_POLL) & 1, ==, 1);
    if (!target_sn2) {
        return;
    }
    g_assert_cmphex(rr(q, PORT_WORD), ==, sn2 ? 0xfedcba9876543210ULL : 0);
    g_assert_cmphex(rr(q, port_block[3] + PORT_STATUS), ==,
                    sn2 ? 0x4000000000ULL | 3 : 0);
    g_assert_cmphex(rr(q, port_block[3] + LOCAL_TABLE + 16), ==,
                    sn2 ? 0x8000010000000123ULL : 0);
    g_assert_cmphex(rr(q, port_block[0] + META_TABLE), ==,
                    sn2 ? 0xabcdefULL : 0);
    if (sn2 && l1) {
        /* A reply word waiting for the PROM crosses with the router. */
        g_assert_cmphex(rr(q, MBOX_RX_STATUS), ==, 1);
        g_assert_cmphex(rr(q, MBOX_RX_DATA), ==, mig_reply_word);
    }
}

/* A refused stream leaves the target up so its error can be read. */
static void mig_run(const char *from, const char *to, bool expect_ok,
                    const char *refusal)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-nl3-migration-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "m.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    bool src_sn2 = strstr(from, "sn2=0") == NULL;
    bool l1 = strstr(from, "l1=1") != NULL;
    QTestState *src = qtest_initf("-machine x-nl3-router-test%s -S", from);
    QTestState *dst = qtest_initf("-machine x-nl3-router-test%s -S "
                                  "-incoming defer", to);

    mig_put(src, src_sn2, l1);
    qtest_qmp_assert_success(dst, "{'execute': 'migrate-incoming', "
        "'arguments': {'uri': %s, 'exit-on-error': false}}", uri);
    qtest_qmp_assert_success(src,
        "{'execute': 'migrate', 'arguments': {'uri': %s}}", uri);
    if (expect_ok) {
        sgi_wait_migration(dst, "completed");
        mig_check(dst, src_sn2, !strstr(to, "sn2=0"), l1);
    } else {
        g_autofree char *desc = NULL;

        for (int i = 0; i < 2400 && !desc; i++) {
            QDict *ret = qtest_qmp_assert_success_ref(dst,
                "{'execute': 'query-migrate'}");

            if (!g_strcmp0(qdict_get_try_str(ret, "status"), "failed")) {
                desc = g_strdup(qdict_get_try_str(ret, "error-desc"));
                g_assert_nonnull(desc);
            }
            qobject_unref(ret);
            g_usleep(50000);
        }
        g_assert_nonnull(desc);
        g_assert_nonnull(strstr(desc, refusal));
        g_assert_nonnull(strstr(desc, "SN2 mode is off"));
    }
    qtest_quit(dst);
    qtest_quit(src);
    unlink(sock);
    rmdir(dir);
}

static void test_migrate_on_to_on(void)
{
    mig_run("", "", true, NULL);
}

static void test_migrate_reply_word(void)
{
    mig_run(",l1=1", ",l1=1", true, NULL);
}

static void test_migrate_off_to_on(void)
{
    mig_run(",sn2=0", "", true, NULL);
}

static void test_migrate_off_to_off(void)
{
    mig_run(",sn2=0", ",sn2=0", true, NULL);
}

static void test_migrate_on_to_off(void)
{
    mig_run("", ",sn2=0", false, "pre load hook failed for: "
            "'sgi-sn1-router/sn2'");
}

/*
 * Without the SN2 mode the router is the one the Origin 3000 machines build:
 * each SN2 access is refused and a table entry keeps a nibble.
 */
static void test_origin_router_unchanged(void)
{
    QTestState *qts = start_with(",sn2=0");
    uint64_t b = port_block[0];

    g_assert_cmphex(rr(qts, REG0) >> 12 & 0xffff, ==, 0x3017);
    g_assert_cmphex(rr(qts, REG0) & 1, ==, 0);
    g_assert_true(refused(qts, SHUB_CHIP_WORD, false));
    g_assert_true(refused(qts, PORT_WORD, true));
    g_assert_cmphex(rr(qts, PORT_WORD), ==, 0);
    /* A zero write to the link status is accepted and dropped on SN1. */
    g_assert_false(refused(qts, b + PORT_STATUS, true));
    g_assert_cmphex(rr(qts, b + PORT_STATUS), ==, 0);
    g_assert_true(refused(qts, REG_50000, false));
    g_assert_true(refused(qts, MBOX_RX_STATUS, false));
    rw(qts, b + LOCAL_TABLE, 0xfffff5);
    g_assert_cmphex(rr(qts, b + LOCAL_TABLE), ==, 0xff5);
    rw(qts, b + GLOBAL_TABLE, 0xfffff5);
    g_assert_cmphex(rr(qts, b + GLOBAL_TABLE), ==, 0x5);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-nl3-router/register0", test_register0);
    qtest_add_func("/sgi-nl3-router/global-registers",
                   test_global_registers);
    qtest_add_func("/sgi-nl3-router/lock", test_lock);
    qtest_add_func("/sgi-nl3-router/port-blocks", test_port_blocks);
    qtest_add_func("/sgi-nl3-router/tables", test_tables);
    qtest_add_func("/sgi-nl3-router/forwarding/absolute-port",
                   test_forwarding_by_absolute_port);
    qtest_add_func("/sgi-nl3-router/forwarding/node-by-nasid",
                   test_node_found_through_router);
    qtest_add_func("/sgi-nl3-router/mailbox/registers", test_mailbox_registers);
    qtest_add_func("/sgi-nl3-router/mailbox/reaches-the-l1",
                   test_mailbox_reaches_the_l1);
    qtest_add_func("/sgi-nl3-router/reset", test_reset);
    qtest_add_func("/sgi-nl3-router/reset/mailbox", test_reset_clears_mailbox);
    qtest_add_func("/sgi-nl3-router/conflicts", test_conflicts);
    qtest_add_func("/sgi-nl3-router/migration/on-to-on",
                   test_migrate_on_to_on);
    qtest_add_func("/sgi-nl3-router/migration/off-to-on",
                   test_migrate_off_to_on);
    qtest_add_func("/sgi-nl3-router/migration/sn2-reply-word",
                   test_migrate_reply_word);
    qtest_add_func("/sgi-nl3-router/migration/off-to-off",
                   test_migrate_off_to_off);
    qtest_add_func("/sgi-nl3-router/migration/on-to-off",
                   test_migrate_on_to_off);
    qtest_add_func("/sgi-nl3-router/origin-router-unchanged",
                   test_origin_router_unchanged);
    return g_test_run();
}
