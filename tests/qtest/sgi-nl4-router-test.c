/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The NUMAlink 4 router, reached by a SHub's vector requests.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/crc-ccitt.h"
#include "qobject/qdict.h"

#define LOCAL 0x8000000000ULL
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
#define MBOX_TX_STATUS 0x30
#define MBOX_TX_DATA 0x38
#define MBOX_RX_STATUS 0x40
#define MBOX_RX_DATA 0x48
#define SCRATCH(n) (0x1000 + 0x10 * (n))
#define LOCK_ALIAS 0x1038
#define PORT_BLOCK(p) (0x8000000ULL + ((p) - 1) * 0x1000000ULL)
#define LOCAL_TABLE 0x0
#define GLOBAL_TABLE 0x1000
#define NEIGHBOUR_TABLE 0x1800
#define LLP_STATE 0x1898
#define LB_ERROR_CLEAR 0x2018
#define ENTRY_BIT (1ULL << 63)

static char *tmp_dir;
static char *unimp_log;
static unsigned unimp_serial;

static QTestState *start_with(const char *args)
{
    g_free(unimp_log);
    unimp_log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, unimp_serial++);
    QTestState *qts = qtest_initf("-machine x-nl4-router-test%s "
                                  "-d unimp -D %s", args, unimp_log);

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return qts;
}

static unsigned unimp_count_of(const char *needle)
{
    g_autofree char *contents = NULL;
    const char *p;
    unsigned n = 0;

    if (!g_file_get_contents(unimp_log, &contents, NULL, NULL)) {
        return 0;
    }
    for (p = contents; (p = strstr(p, needle)); p++) {
        n++;
    }
    return n;
}

/*
 * A vector request out of the SHub's NI0: @route is the nibbles after the
 * first. True when a reply came.
 */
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

/* Register 0: the part, the port the request came in on, the pins. */
static void test_register0(void)
{
    QTestState *qts = start_with(",router-port=5,peer=on,peer-router-port=2");
    uint64_t word = rr(qts, REG0);

    /* The whole low word, and no error or power bit, as a BX2 router reads. */
    g_assert_cmphex(word & 0xffffffff, ==, 0x10239049);
    g_assert_cmphex(word >> 48, ==, 0);
    g_assert_cmphex(word >> 40 & 0xf, ==, 5);
    g_assert_cmphex(word >> 44 & 0xf, ==, 0xf);
    /* Link-up flags for the two cabled ports, ports 5 and 2. */
    g_assert_cmphex(word >> 32 & 0xff, ==, 1 << 4 | 1 << 1);
    /* The link state word of each port agrees. */
    for (unsigned p = 1; p <= 8; p++) {
        g_assert_cmphex(rr(qts, PORT_BLOCK(p) + LLP_STATE), ==,
                        p == 5 || p == 2 ? 0x514e : 0x7f3);
    }
    /* The error clear takes a write and has nothing to read. */
    rw(qts, LB_ERROR_CLEAR, UINT64_MAX);
    g_assert_cmphex(rr(qts, LB_ERROR_CLEAR), ==, 0);
    qtest_quit(qts);

    qts = start_with(",router-port=8");
    word = rr(qts, REG0);
    g_assert_cmphex(word >> 40 & 0xf, ==, 8);
    g_assert_cmphex(word >> 32 & 0xff, ==, 1 << 7);
    qtest_quit(qts);
}

/* The chip-word address, bit 32, is register 0; nothing else has it set. */
static void test_chip_word_is_register0(void)
{
    QTestState *qts = start_with("");

    g_assert_cmphex(rr(qts, SHUB_CHIP_WORD), ==, rr(qts, REG0));
    g_assert_true(refused(qts, SHUB_CHIP_WORD + 8, false));
    g_assert_true(refused(qts, SHUB_CHIP_WORD, true));
    g_assert_true(refused(qts, REG0, true));
    qtest_quit(qts);
}

/* The first scratch word reads 0, keeps 64 bits; narrower ones keep theirs. */
static void test_scratch(void)
{
    QTestState *qts = start_with("");

    g_assert_cmphex(rr(qts, SCRATCH(0)), ==, 0);
    rw(qts, SCRATCH(0), 1ULL << 40 | 0x1234);
    g_assert_cmphex(rr(qts, SCRATCH(0)), ==, 1ULL << 40 | 0x1234);
    rw(qts, SCRATCH(5), 0x1ff);
    g_assert_cmphex(rr(qts, SCRATCH(5)), ==, 0xff);
    rw(qts, SCRATCH(3), 0xff);
    g_assert_cmphex(rr(qts, SCRATCH(3)), ==, 1);
    rw(qts, SCRATCH(4), 0xfe);
    g_assert_cmphex(rr(qts, SCRATCH(4)), ==, 0);
    rw(qts, SCRATCH(4), 0xff);
    g_assert_cmphex(rr(qts, SCRATCH(4)), ==, 1);
    g_assert_cmphex(rr(qts, SCRATCH(0)), ==, 1ULL << 40 | 0x1234);
    qtest_quit(qts);
}

/* A read of the alias takes the lock; a write of 0 to the word frees it. */
static void test_lock(void)
{
    QTestState *qts = start_with("");

    g_assert_cmphex(rr(qts, SCRATCH(3)) & 1, ==, 0);
    g_assert_cmphex(rr(qts, LOCK_ALIAS) & 1, ==, 0);
    g_assert_cmphex(rr(qts, LOCK_ALIAS) & 1, ==, 1);
    g_assert_cmphex(rr(qts, SCRATCH(3)) & 1, ==, 1);
    rw(qts, SCRATCH(3), 0);
    g_assert_cmphex(rr(qts, LOCK_ALIAS) & 1, ==, 0);
    g_assert_cmphex(rr(qts, LOCK_ALIAS) & 1, ==, 1);
    /* No source gives the other aliases' behaviour, or a write's. */
    g_assert_true(refused(qts, LOCK_ALIAS, true));
    g_assert_true(refused(qts, SCRATCH(0) + 8, false));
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

/* A request the PROM sends for its module id: the frame of a capture. */
static void test_mailbox_frame_and_reply(void)
{
    QTestState *qts = start_with(",l1=on");
    static const uint8_t request[] = { 0x05, 0x0f, 0xff, 0xf0, 0x06, 0, 3 };
    uint8_t frame[32], payload[256];
    unsigned n = frame_build(frame, request, sizeof(request));

    /* The check bytes of the PROM's own first frame. */
    g_assert_cmphex(frame[8], ==, 0x69);
    g_assert_cmphex(frame[9], ==, 0x27);
    /* The PROM clears the receive status once at start. */
    rw(qts, MBOX_RX_STATUS, 0);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS) & 1, ==, 0);
    mailbox_send(qts, frame, n);
    g_assert_cmpuint(mailbox_reply(qts, payload), ==, 16);
    /* The reply header is 0x20 plus the handle, status 0, two integers. */
    g_assert_cmphex(payload[0], ==, 0x25);
    g_assert_cmphex(ldl_be_p(payload + 1), ==, 0);
    g_assert_cmpuint(payload[5], ==, 2);
    g_assert_cmphex(ldl_be_p(payload + 7), ==, 1 << 6 | 1);
    g_assert_cmphex(ldl_be_p(payload + 12), ==, 'O');
    /* Every word taken: nothing waits, and the next request works. */
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS) & 1, ==, 0);
    n = frame_build(frame, (const uint8_t[]) { 0x05, 0x0f, 0xff, 0xf0, 0x06,
                                               0, 0x0e }, 7);
    mailbox_send(qts, frame, n);
    g_assert_cmpuint(mailbox_reply(qts, payload), ==, 11);
    g_assert_cmpuint(payload[5], ==, 1);
    g_assert_cmphex(ldl_be_p(payload + 7), ==, 0);
    qtest_quit(qts);
}

/* With no L1 the words go nowhere and no reply ever waits. */
static void test_mailbox_without_an_l1(void)
{
    QTestState *qts = start_with("");

    rw(qts, MBOX_TX_DATA, 0x7e7e7e7e7e7e7e7eULL);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS) & 1, ==, 0);
    g_assert_cmpuint(unimp_count_of("no L1"), ==, 1);
    /* The status registers take no other writes. */
    g_assert_true(refused(qts, MBOX_TX_STATUS, true));
    g_assert_true(refused(qts, MBOX_RX_DATA, true));
    g_assert_false(vec_request(qts, ROUTE_END, MBOX_RX_STATUS, true, 1,
                               &(uint64_t) { 0 }));
    qtest_quit(qts);
}

/* A route nibble names the absolute port the router sends it out of. */
static void test_forwarding_by_absolute_port(void)
{
    QTestState *qts = start_with(",router-port=3,peer=on,peer-router-port=6");
    uint64_t word;

    /* Out of port 6: the second SHub answers, arrived on its NI0. */
    g_assert_true(vec_request(qts, 6, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    g_assert_cmphex(word >> 32 & 0x7ff, ==, 2);
    g_assert_cmphex(word >> 56, ==, 0);
    g_assert_true(vec_request(qts, 6, SHUB_SCRATCH1, true, 0x1234, &word));
    g_assert_true(vec_request(qts, 6, SHUB_SCRATCH1, false, 0, &word));
    g_assert_cmphex(word, ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SHUB_SCRATCH1), ==, 0);
    /* Out of port 3: back to the issuer, which answers itself. */
    g_assert_true(vec_request(qts, 3, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    g_assert_cmphex(word >> 32 & 0x7ff, ==, 0);
    /* On: the second SHub's nibble 1 is its NI0, back into router port 6. */
    g_assert_true(vec_request(qts, 0x16, REG0, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x239);
    g_assert_cmphex(word >> 40 & 0xf, ==, 6);
    qtest_quit(qts);
}

/* A port with no cable, a down cable and a port that is not one: no reply. */
static void test_route_to_a_down_port(void)
{
    QTestState *qts = start_with(",peer=on,peer-router-port=6");
    uint64_t word;

    g_assert_false(vec_request(qts, 7, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_false(vec_request(qts, 9, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_true(vec_request(qts, 6, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(rr(qts, REG0) >> 32 & 0xff, ==, 1 << 0 | 1 << 5);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/peer-cable', 'property': 'down', "
        "'value': true}}");
    g_assert_false(vec_request(qts, 6, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_RDDATA), ==, NO_REPLY);
    g_assert_cmphex(rr(qts, REG0) >> 32 & 0xff, ==, 1 << 0);
    /* The router itself still answers on its own cable. */
    g_assert_cmphex(rr(qts, REG0) >> 12 & 0xffff, ==, 0x239);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable', 'property': 'down', 'value': true}}");
    g_assert_true(refused(qts, REG0, false));
    qtest_quit(qts);
}

/* The PROM's write-everything pass: every table entry is accepted. */
static void test_table_writes(void)
{
    QTestState *qts = start_with(",peer=on,peer-router-port=6");
    uint64_t block = PORT_BLOCK(3);
    uint64_t word;

    for (unsigned i = 0; i < 512; i++) {
        rw(qts, block + LOCAL_TABLE + 8 * i, ENTRY_BIT | i % 8);
    }
    for (unsigned i = 0; i < 256; i++) {
        rw(qts, block + GLOBAL_TABLE + 8 * i, ENTRY_BIT | 0x10 | i % 8);
    }
    for (unsigned i = 0; i < 8; i++) {
        rw(qts, block + NEIGHBOUR_TABLE + 8 * i, ENTRY_BIT | (0x100 + i));
    }
    for (unsigned i = 0; i < 512; i++) {
        g_assert_cmphex(rr(qts, block + LOCAL_TABLE + 8 * i), ==,
                        ENTRY_BIT | i % 8);
    }
    for (unsigned i = 0; i < 256; i++) {
        g_assert_cmphex(rr(qts, block + GLOBAL_TABLE + 8 * i), ==,
                        ENTRY_BIT | 0x10 | i % 8);
    }
    for (unsigned i = 0; i < 8; i++) {
        g_assert_cmphex(rr(qts, block + NEIGHBOUR_TABLE + 8 * i), ==,
                        ENTRY_BIT | (0x100 + i));
    }
    /* The neighbouring ports' tables are their own. */
    g_assert_cmphex(rr(qts, PORT_BLOCK(2) + LOCAL_TABLE), ==, 0);
    g_assert_cmphex(rr(qts, PORT_BLOCK(4) + LOCAL_TABLE), ==, 0);
    g_assert_cmphex(rr(qts, PORT_BLOCK(2) + NEIGHBOUR_TABLE + 56), ==, 0);
    /* A route is still the nibbles, whatever the tables say. */
    g_assert_true(vec_request(qts, 6, SHUB_CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    /* The table is stored and logged once, not used for routing. */
    g_assert_cmpuint(unimp_count_of("not used for routing"), ==, 1);
    /* Between two registers of a port block nothing answers. */
    g_assert_true(refused(qts, block + 0x1870, false));
    g_assert_true(refused(qts, block + 0x3000, true));
    qtest_quit(qts);
}

/*
 * A port with nothing on it reads POWER_NOT_OK in its error summary and first
 * error, whatever is cleared. The clear words clear the ones written to them.
 */
static void test_error_words(void)
{
    QTestState *qts = start_with("");
    unsigned open = 0;

    for (unsigned port = 1; port <= 8; port++) {
        uint64_t block = PORT_BLOCK(port);
        uint64_t down = rr(qts, block + 0x1898) != 0x514e;

        open += down;
        g_assert_cmphex(rr(qts, block + 0x2200), ==, down);
        g_assert_cmphex(rr(qts, block + 0x2210), ==, down);
        /* The PROM's write. */
        rw(qts, block + 0x2208, 1);
        g_assert_cmphex(rr(qts, block + 0x2200), ==, down);
        rw(qts, block + 0x2200, 0xf0);
        rw(qts, block + 0x2208, 0x30);
        g_assert_cmphex(rr(qts, block + 0x2200), ==, 0xc0 | down);
        g_assert_cmphex(rr(qts, block + 0x2208), ==, 0xc0 | down);
    }
    /* Both kinds were seen. */
    g_assert_cmpuint(open, >, 0);
    g_assert_cmpuint(open, <, 8);
    rw(qts, 0x2010, 0xf);
    rw(qts, LB_ERROR_CLEAR, 5);
    g_assert_cmphex(rr(qts, 0x2010), ==, 0xa);
    g_assert_cmphex(rr(qts, LB_ERROR_CLEAR), ==, 0xa);
    qtest_quit(qts);
}

/* A reset clears the scratch words, the lock and any reply. */
static void test_reset(void)
{
    QTestState *qts = start_with(",l1=on");
    static const uint8_t request[] = { 0x05, 0x0f, 0xff, 0xf0, 0x06, 0, 3 };
    uint8_t frame[32];
    unsigned n = frame_build(frame, request, sizeof(request));

    rw(qts, SCRATCH(0), 1ULL << 40);
    g_assert_cmphex(rr(qts, LOCK_ALIAS) & 1, ==, 0);
    mailbox_send(qts, frame, n);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS) & 1, ==, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(rr(qts, SCRATCH(0)), ==, 0);
    g_assert_cmphex(rr(qts, LOCK_ALIAS) & 1, ==, 0);
    g_assert_cmphex(rr(qts, MBOX_RX_STATUS) & 1, ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-nl4-router-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-nl4-router/register0", test_register0);
    qtest_add_func("/sgi-nl4-router/chip-word-is-register0",
                   test_chip_word_is_register0);
    qtest_add_func("/sgi-nl4-router/scratch", test_scratch);
    qtest_add_func("/sgi-nl4-router/lock", test_lock);
    qtest_add_func("/sgi-nl4-router/mailbox/frame-and-reply",
                   test_mailbox_frame_and_reply);
    qtest_add_func("/sgi-nl4-router/mailbox/without-an-l1",
                   test_mailbox_without_an_l1);
    qtest_add_func("/sgi-nl4-router/forwarding/absolute-port",
                   test_forwarding_by_absolute_port);
    qtest_add_func("/sgi-nl4-router/forwarding/down-port",
                   test_route_to_a_down_port);
    qtest_add_func("/sgi-nl4-router/tables/write-everything",
                   test_table_writes);
    qtest_add_func("/sgi-nl4-router/error-words", test_error_words);
    qtest_add_func("/sgi-nl4-router/reset", test_reset);
    ret = g_test_run();
    for (unsigned i = 0; i < unimp_serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
