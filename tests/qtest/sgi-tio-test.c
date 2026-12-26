/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The Prism TIO on a fixture with a SHub 1 on its port 0: identity, node
 * number, ports, storage rows and refusals, reached by vector request and by
 * NASID, the corelet and big windows, the coretalk space, plus reset,
 * migration and properties.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-shub-test-util.h"
#include "sgi-migrate.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"

#define LOCAL 0x8000000000ULL
#define GLOBAL 0x800000000ULL
#define NASID_SHIFT 38
#define VEC_DATA 0x110066000ULL
#define VEC_PARMS 0x110066080ULL
#define VEC_ROUTE 0x110066100ULL
#define VEC_RDDATA 0x110074000ULL
#define VEC_STATUS 0x110074100ULL
#define VEC_START (1ULL << 62)
#define VEC_BUSY (1ULL << 63)
#define NO_REPLY 0xdeadbeefdeadbeefULL
#define PEER_NASID 2

#define MEMTX_OK            0
#define MEMTX_ERROR         1
#define MEMTX_DECODE_ERROR  2

#define IDENTITY        0x100000000ULL
#define NODE_ID         0x90060e80ULL
#define LOCK_RELEASE    0x901d0180ULL
#define LOCK_STATUS     0x901d0188ULL
#define LINK            0xd0000000ULL
#define PORT_STATUS     0xd0000048ULL
#define NI_RESET_EN     0xd0000010ULL
#define FLOW            0xd0001040ULL
#define L1_LINK         0x90038000ULL
#define L1_STATUS       0x90038080ULL
#define SLOT_TARGET     0x90001080ULL
#define SLOT_TRIGGER    0x90001000ULL
#define STATUS_WORD     0x90010000ULL
#define ITTE            0xb0008800ULL
#define FPGA_CREDIT     0xb000be18ULL
#define PORT_STRIDE     0x2000ULL
#define BIT35           (1ULL << 35)
#define REVISION        2
#define CARD            "-device sgi-bridge-dma-test,id=card,addr=0"
#define PCI_BAR0        0x100000
#define PCI_BAR1        0x200000
#define REG_INTERRUPT   0x10
#define CA_INTA_DEST    0x38
#define CA_INT_MASK     0x78
#define GC_SRC_CTRL     0x90060700ULL
#define RTC             0x901c0000ULL
#define SHUB_GC_SRC_CTRL 0x110060280ULL
#define SHUB_RTC        0x1101c0000ULL
#define CORETALK        (1ULL << 56)
#define NODE_RAM        0x3000000000ULL
#define CARD_CONFIG     0x1010000
#define LEGACY_WINDOW   0x8000000
#define CARD_BAR1       0x0123456789abcdefULL

static char *tmp_dir;
static char *log_path;
static unsigned log_serial;

static QTestState *start(const char *opts, const char *extra)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u.txt", tmp_dir, log_serial++);
    return qtest_initf("-machine x-tio-test%s %s -d unimp,guest_errors "
                       "-D %s", opts ? opts : "", extra ? extra : "",
                       log_path);
}

static unsigned log_count(const char *needle)
{
    g_autofree char *contents = NULL;
    const char *p;
    unsigned n = 0;

    if (!g_file_get_contents(log_path, &contents, NULL, NULL)) {
        return 0;
    }
    for (p = contents; (p = strstr(p, needle)); p++) {
        n++;
    }
    return n;
}

static unsigned refusals(void)
{
    return log_count("sgi-tio: unsupported");
}

static uint64_t qom_get_u64(QTestState *qts, const char *prop)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine', 'property': %s}}", prop);
    uint64_t v;

    g_assert(qdict_haskey(reply, "return"));
    g_assert_true(qnum_get_try_uint(
        qobject_to(QNum, qdict_get(reply, "return")), &v));
    qobject_unref(reply);
    return v;
}

/* One access in the system space: the transaction result. */
static unsigned probe(QTestState *qts, bool write, uint64_t addr,
                      unsigned size, uint64_t value, uint64_t *data)
{
    g_autofree char *spec = write ?
        g_strdup_printf("w,0x%" PRIx64 ",%u,0x%" PRIx64, addr, size, value) :
        g_strdup_printf("r,0x%" PRIx64 ",%u", addr, size);

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine', 'property': 'probe', "
                             "'value': %s}}", spec);
    if (data) {
        *data = qom_get_u64(qts, "probe-data");
    }
    return qom_get_u64(qts, "probe-result");
}

/* A global window register of the TIO holding @nasid. */
static uint64_t global(unsigned nasid, uint64_t off)
{
    return GLOBAL + ((uint64_t)nasid << NASID_SHIFT) + off;
}

static unsigned read_at(QTestState *qts, uint64_t addr, unsigned size,
                        uint64_t *data)
{
    return probe(qts, false, addr, size, 0, data);
}

/* Send a vector request out of the SHub's NI1; true when a reply came. */
static bool vec_request(QTestState *qts, uint64_t route, uint64_t addr,
                        bool write, uint64_t data, uint64_t *value)
{
    uint64_t parms = VEC_BUSY | VEC_START | 0x1c8ULL << 35 | addr | 1 << 1 |
                     write;

    qtest_writeq(qts, LOCAL + VEC_STATUS, 0);
    qtest_writeq(qts, LOCAL + VEC_RDDATA, NO_REPLY);
    qtest_writeq(qts, LOCAL + VEC_DATA, data);
    qtest_writeq(qts, LOCAL + VEC_ROUTE, route);
    qtest_writeq(qts, LOCAL + VEC_PARMS, parms);
    if (!(qtest_readq(qts, LOCAL + VEC_STATUS) >> 63)) {
        return false;
    }
    if (!write) {
        *value = qtest_readq(qts, LOCAL + VEC_RDDATA);
    }
    return true;
}

static uint64_t vec_rd(QTestState *qts, uint64_t addr)
{
    uint64_t v;

    g_assert_true(vec_request(qts, 0, addr, false, 0, &v));
    return v;
}

static void vec_wr(QTestState *qts, uint64_t addr, uint64_t value)
{
    g_assert_true(vec_request(qts, 0, addr, true, value, NULL));
}

static uint64_t identity_word(unsigned revision)
{
    return 0x4422ULL << 12 | 0x24 << 1 | 1 | (uint64_t)revision << 28;
}

/* Number the TIO as the PROM does, over the route and not by NASID. */
static void set_nasid(QTestState *qts, unsigned nasid)
{
    vec_wr(qts, NODE_ID, REVISION << 28 | (uint64_t)nasid << 32);
}

/* What a real Prism's TIOs read after a reset, by the store's offset. */
static uint64_t reset_value(uint32_t off)
{
    static const struct { uint32_t base, count, step; uint64_t value; } t[] = {
        { 0x90060000, 4, 0x80, ~0ULL }, { 0xb0008880, 8, 8, ~0ULL },
        { 0xd0000020, 2, 0x2000, 0x7fc6ffd00 },
        { 0xd0000010, 2, 0x2000, 1 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(t); i++) {
        for (unsigned n = 0; n < t[i].count; n++) {
            if (off == t[i].base + n * t[i].step) {
                return t[i].value;
            }
        }
    }
    return 0;
}

static void test_identity(void)
{
    static const unsigned revisions[] = { 1, 2, 5 };

    for (unsigned i = 0; i < ARRAY_SIZE(revisions); i++) {
        g_autofree char *opts = g_strdup_printf(",revision=%u", revisions[i]);
        QTestState *qts = start(opts, NULL);

        g_assert_cmphex(vec_rd(qts, IDENTITY), ==,
                        identity_word(revisions[i]));
        g_assert_cmpuint(refusals(), ==, 0);
        /* Read-only: the write gets no reply and one refusal. */
        g_assert_false(vec_request(qts, 0, IDENTITY, true, ~0ULL, NULL));
        g_assert_cmpuint(refusals(), ==, 1);
        qtest_quit(qts);
    }
}

static void test_node_id(void)
{
    QTestState *qts = start(NULL, NULL);
    const uint64_t keep = 3ULL << 46 | 5ULL << 28 | 0x123;
    uint64_t v;

    /* NASID 1 and 0x20 nodes a bit, as a real one comes out of reset. */
    g_assert_cmphex(vec_rd(qts, NODE_ID), ==,
                    0x0020000100000000ULL | identity_word(REVISION));
    set_nasid(qts, 0);
    vec_wr(qts, NODE_ID, keep);
    /* The PROM's one read-modify-write: the NASID, then a power of two. */
    v = vec_rd(qts, NODE_ID);
    v = (v & ~(0x3fffULL << 32)) | 7ULL << 32;
    v = (v & ~(0x3fULL << 48)) | 2ULL << 48;
    vec_wr(qts, NODE_ID, v);
    v = vec_rd(qts, NODE_ID);
    /* The low half is fixed, whatever a write puts there. */
    g_assert_cmphex(v & 0xffffffffULL, ==, identity_word(REVISION));
    g_assert_cmphex((v >> 32) & 0x3fff, ==, 7);
    g_assert_cmphex((v >> 46) & 3, ==, 3);
    g_assert_cmphex((v >> 48) & 0x3f, ==, 2);

    g_assert_cmpuint(read_at(qts, global(1, IDENTITY), 8, &v), ==,
                     MEMTX_DECODE_ERROR);
    set_nasid(qts, 1);
    g_assert_cmpuint(read_at(qts, global(1, IDENTITY), 8, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, identity_word(REVISION));
    /* Moving it takes the old number away. */
    set_nasid(qts, 3);
    g_assert_cmpuint(read_at(qts, global(1, IDENTITY), 8, &v), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(read_at(qts, global(3, IDENTITY), 8, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, identity_word(REVISION));
    /* An even NASID names a SHub, so a TIO holding one is not reached. */
    set_nasid(qts, 4);
    g_assert_cmpuint(read_at(qts, global(4, IDENTITY), 8, &v), !=, MEMTX_OK);

    /* Bit 35 of port status is cleared by a write that leaves it out. */
    vec_wr(qts, PORT_STATUS, BIT35 | 0x10);
    g_assert_cmphex(vec_rd(qts, PORT_STATUS), ==, BIT35 | 0x10);
    vec_wr(qts, PORT_STATUS, 0x10);
    g_assert_cmphex(vec_rd(qts, PORT_STATUS), ==, 0x10);
    vec_wr(qts, PORT_STATUS, 0);
    g_assert_cmphex(vec_rd(qts, PORT_STATUS), ==, 0);
    g_assert_cmphex(vec_rd(qts, LINK) & 0xf, ==, 9);
    g_assert_cmpuint(refusals(), ==, 0);
    qtest_quit(qts);
}

static void test_vector_forward(void)
{
    QTestState *qts = start(",peer=1", NULL);
    uint64_t v = 0;

    g_assert_cmphex(vec_rd(qts, IDENTITY), ==, identity_word(REVISION));
    /* Nibble 2 leaves by the TIO's port 1, to the second SHub's chip word. */
    g_assert_true(vec_request(qts, 2, IDENTITY, false, 0, &v));
    g_assert_cmpuint((v >> 32) & 0x7ff, ==, PEER_NASID);
    /* Nibble 1 leaves by port 0, back to the first SHub, which is NASID 0. */
    g_assert_true(vec_request(qts, 1, IDENTITY, false, 0, &v));
    g_assert_cmpuint((v >> 32) & 0x7ff, ==, 0);
    /* No other nibble names a port. */
    g_assert_false(vec_request(qts, 3, IDENTITY, false, 0, &v));
    qtest_quit(qts);
}

/*
 * A vector read of either identity word carries the port it came in on, bit
 * 56, and a write that puts the bit back does not make it stay.
 */
static void test_arrival_port(void)
{
    QTestState *qts = start(",tio-port=1", NULL);
    uint64_t v;

    g_assert_cmphex(vec_rd(qts, IDENTITY), ==,
                    identity_word(REVISION) | 1ULL << 56);
    v = vec_rd(qts, NODE_ID);
    g_assert_cmphex(v >> 56, ==, 1);
    vec_wr(qts, NODE_ID, v);
    g_assert_cmphex(qtest_readq(qts, global(1, NODE_ID)), ==,
                    v & ~(1ULL << 56));
    qtest_quit(qts);

    qts = start(NULL, NULL);
    g_assert_cmphex(vec_rd(qts, NODE_ID) >> 56, ==, 0);
    qtest_quit(qts);
}

/* The counter holds until the clock control has a count limit, then runs. */
static void test_rtc(void)
{
    static const struct { uint64_t control; bool runs; } t[] = {
        { 0, false }, { 2ULL << 32, false },
        /* What the PROM leaves on a Prism's two TIOs. */
        { 2ULL << 32 | 0x40, true }, { 0x40, true },
        /* The internal clock is not modelled. */
        { 1ULL << 32 | 0x40, false },
    };
    QTestState *qts = start(NULL, NULL);
    uint64_t before, shub;

    set_nasid(qts, 1);
    /* The SHub's own, as the PROM starts it on the master. */
    qtest_writeq(qts, LOCAL + SHUB_GC_SRC_CTRL, 1ULL << 32 | 0x41);
    qtest_writeq(qts, global(1, RTC), 0x1234);
    for (unsigned i = 0; i < ARRAY_SIZE(t); i++) {
        qtest_writeq(qts, global(1, GC_SRC_CTRL), t[i].control);
        before = qtest_readq(qts, global(1, RTC));
        qtest_clock_step(qts, 1000 * 1000);
        if (t[i].runs) {
            /* In step with the SHub's, a tick apart at most. */
            g_assert_cmphex(qtest_readq(qts, global(1, RTC)), >, before);
            shub = qtest_readq(qts, LOCAL + SHUB_RTC);
            g_assert_cmphex(qtest_readq(qts, global(1, RTC)) - shub, <=, 1);
        } else {
            g_assert_cmphex(before, ==, 0x1234);
            g_assert_cmphex(qtest_readq(qts, global(1, RTC)), ==, 0x1234);
        }
    }
    qtest_quit(qts);
}

static void cable_down(QTestState *qts, const char *name, bool down)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': %s, 'property': 'down', "
                             "'value': %i}}", name, down);
}

static void test_link_status(void)
{
    QTestState *qts = start(NULL, NULL);

    g_assert_cmphex(vec_rd(qts, LINK) & 0xf, ==, 9);
    g_assert_cmphex(vec_rd(qts, LINK + PORT_STRIDE), ==, 3);
    g_assert_false(vec_request(qts, 0, LINK, true, 0, NULL));
    g_assert_cmpuint(refusals(), ==, 1);
    g_assert_cmphex(vec_rd(qts, LINK) & 0xf, ==, 9);
    g_assert_cmphex(vec_rd(qts, FLOW + 0x30), ==, 0x181800);
    g_assert_cmphex(vec_rd(qts, FLOW + PORT_STRIDE), ==, 0x1800);
    g_assert_false(vec_request(qts, 0, FLOW, true, 0, NULL));
    qtest_quit(qts);

    /* A down cable on port 1 only; port 0 carries the requests. */
    qts = start(",peer=1", NULL);
    g_assert_cmphex(vec_rd(qts, LINK + PORT_STRIDE) & 0xf, ==, 9);
    for (unsigned k = 0; k < 4; k++) {
        g_assert_cmphex(vec_rd(qts, FLOW + PORT_STRIDE + 0x10 * k), ==,
                        0x181800);
    }
    cable_down(qts, "/machine/cable2", true);
    g_assert_cmphex(vec_rd(qts, LINK + PORT_STRIDE), ==, 3);
    g_assert_cmphex(vec_rd(qts, FLOW + PORT_STRIDE), ==, 0x1800);
    g_assert_cmphex(vec_rd(qts, LINK) & 0xf, ==, 9);
    cable_down(qts, "/machine/cable2", false);
    g_assert_cmphex(vec_rd(qts, LINK + PORT_STRIDE) & 0xf, ==, 9);
    qtest_quit(qts);
}

/* Offsets of storage: base, how many, and the step between them. */
static const struct Group {
    uint32_t base;
    unsigned count;
    unsigned step;
} groups[] = {
    { 0xd0000048, 2, 0x2000 },
    { 0xd0000010, 2, 0x2000 },
    { 0x90001080, 8, 0x100 },
    { 0x90001800, 8, 0x80 },
    { 0xb0008800, 8, 8 },
    { 0x90060000, 4, 0x80 },
    { 0x90060280, 4, 0x80 },
    { 0x90060800, 4, 0x80 },
    { 0x90060a00, 4, 0x80 },
    { 0xb0008880, 4, 8 },
    { 0xb00088a0, 4, 8 },
    { 0xd0024000, 513, 8 },
    { 0xd0026000, 513, 8 },
    { 0xd0000020, 2, 0x2000 },
    { 0xd0030490, 2, 0x200 },
    { 0xd00304b0, 2, 0x200 },
    { 0xd00304c0, 2, 0x200 },
    { 0xd0030500, 2, 0x200 },
    { 0xd0030520, 2, 0x200 },
    { 0xd0020000, 513, 8 },
};

static const uint32_t words[] = {
    0x90060700, 0x90060f00, 0x901d0080, 0x901d0100,
    0x90071a00, 0xb0006100, 0xb0008100, 0x90000300, 0x90000480, 0x90000500,
    0x90000980, 0x90000a00, 0x901d0000,
    /* The early set-up tables; 0xd0000048 and 0xd0002048 are port status. */
    0x90010008, 0x90010088, 0x90050280, 0x90050300, 0x90050380, 0x90050400,
    0x90050480, 0x90050508, 0x90050588, 0x90050600, 0x90071000, 0x90071100,
    0x90071380, 0x90071900, 0xb0000008, 0xb0000018, 0xb0000020, 0xb0000028,
    0xb0002008, 0xb0002020, 0xb0002040, 0xb0002048, 0xb0004008, 0xb0004020,
    0xb0004040, 0xb0004048, 0xb0004060, 0xb0004068, 0xb0006008, 0xb0006020,
    0xb0006040, 0xb0006048, 0xb0006060, 0xb0006068, 0xb0008008, 0xb0008020,
    0xb0008040, 0xb0008048, 0xb0008050, 0xb0008058, 0xb0008060, 0xb000a008,
    0xb000a020, 0xb000a060, 0xb000a068, 0xb000b008, 0xb000b018, 0xb000b020,
    0xb000e008, 0xb000e018, 0xb000e020, 0xd0000048, 0xd0002048, 0xd0040008,
    0xd0040028, 0xd0040040, 0xd0040060, 0xd0040130, 0xd0040140, 0xd0040150,
    0xd0040160, 0xd0040170, 0xd0040208, 0xd0040218, 0xd0040228, 0xd0040238,
    0xd0040240, 0xd0040250, 0xd0040260, 0xd0040270, 0xd0040508, 0xd0040518,
    0xd0040528, 0xd0040538, 0xd0040540, 0xd0040550, 0xd0040560, 0xd0040570,
    0xd0040580, 0xd0040590, 0xd0040608, 0xd0040618, 0xd0040628, 0xd0040638,
    0xd0040640, 0xd0040650, 0xd0040660, 0xd0040670, 0xd0040680, 0xd0040690,
};

/* Next to a run, and a register of its own in SGI's description. */
static const uint32_t named_edges[] = {
    0x90060200, 0x90060480, 0xb0008840, 0xb0008878, 0xb00088c0,
    0xd0000008, 0xd0000018, 0xd0000028, 0xd0000040,
};

static GHashTable *storage_offsets(void)
{
    GHashTable *set = g_hash_table_new(g_direct_hash, g_direct_equal);

    for (unsigned i = 0; i < ARRAY_SIZE(groups); i++) {
        for (unsigned n = 0; n < groups[i].count; n++) {
            g_hash_table_add(set, GUINT_TO_POINTER(groups[i].base +
                                                   n * groups[i].step));
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(words); i++) {
        g_hash_table_add(set, GUINT_TO_POINTER(words[i]));
    }
    return set;
}

static uint64_t pattern(uint64_t off)
{
    return 0x5a5a000000000000ULL ^ (off * 0x9e3779b97f4a7c15ULL);
}

static void test_storage(void)
{
    QTestState *qts = start(NULL, NULL);
    GHashTable *set = storage_offsets();
    GHashTableIter it;
    gpointer key;

    set_nasid(qts, 1);
    g_assert_cmpuint(g_hash_table_size(set), ==, 1704);
    g_hash_table_iter_init(&it, set);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        uint64_t off = GPOINTER_TO_UINT(key);

        g_assert_cmphex(qtest_readq(qts, global(1, off)), ==,
                        reset_value(off));
        qtest_writeq(qts, global(1, off), pattern(off));
    }
    g_hash_table_iter_init(&it, set);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        uint64_t off = GPOINTER_TO_UINT(key);

        g_assert_cmphex(qtest_readq(qts, global(1, off)), ==, pattern(off));
    }
    /* Each run ends where it ends: the word before, after and between. */
    for (unsigned i = 0; i < ARRAY_SIZE(groups); i++) {
        const struct Group *g = &groups[i];
        uint64_t edge[] = { g->base - 8, g->base + (uint64_t)g->count * g->step,
                            g->base + 8 };

        for (unsigned e = 0; e < ARRAY_SIZE(edge); e++) {
            bool named = e == 2 && g->step == 8;

            for (unsigned n = 0; n < ARRAY_SIZE(named_edges); n++) {
                named |= edge[e] == named_edges[n];
            }
            if (named) {
                continue;
            }
            if (!g_hash_table_contains(set, GUINT_TO_POINTER(edge[e]))) {
                g_assert_cmpuint(read_at(qts, global(1, edge[e]), 8, NULL), ==,
                                 MEMTX_DECODE_ERROR);
            }
        }
    }
    g_hash_table_destroy(set);
    qtest_quit(qts);
}

static void test_ni_reset_en(void)
{
    QTestState *qts = start(NULL, NULL);
    uint64_t r = global(1, NI_RESET_EN + PORT_STRIDE);

    set_nasid(qts, 1);
    g_assert_cmphex(qtest_readq(qts, r), ==, 1);
    qtest_writeq(qts, r, 0);
    g_assert_cmphex(qtest_readq(qts, r), ==, 0);
    g_assert_cmpuint(probe(qts, true, r, 4, 1, NULL), ==, MEMTX_ERROR);
    /* The word before it is a register of its own and does not follow it. */
    g_assert_cmphex(qtest_readq(qts, r - 8), ==, 0);
    qtest_writeq(qts, r - 8, 0x55);
    g_assert_cmphex(qtest_readq(qts, r), ==, 0);
    qtest_system_reset(qts);
    g_assert_cmphex(vec_rd(qts, NI_RESET_EN), ==, 1);
    g_assert_cmphex(vec_rd(qts, NI_RESET_EN + PORT_STRIDE), ==, 1);
    qtest_quit(qts);
}

static void test_refusals(void)
{
    QTestState *qts = start(NULL, NULL);
    uint64_t v = 1;
    unsigned seen = 0;

    set_nasid(qts, 1);
#define REFUSED(call, result) \
    do { \
        g_assert_cmpuint(call, ==, result); \
        g_assert_cmpuint(refusals(), ==, ++seen); \
    } while (0)
    REFUSED(read_at(qts, global(1, NODE_ID + 8), 8, NULL), MEMTX_DECODE_ERROR);
    REFUSED(read_at(qts, global(1, NODE_ID), 4, NULL), MEMTX_ERROR);
    REFUSED(read_at(qts, global(1, NODE_ID + 4), 8, NULL), MEMTX_ERROR);
    REFUSED(probe(qts, true, global(1, IDENTITY), 8, 1, NULL), MEMTX_ERROR);
    REFUSED(probe(qts, true, global(1, LINK), 8, 0, NULL), MEMTX_ERROR);
    REFUSED(probe(qts, true, global(1, STATUS_WORD), 8, 1, NULL), MEMTX_ERROR);
    REFUSED(probe(qts, true, global(1, FPGA_CREDIT), 8, 1, NULL), MEMTX_ERROR);
    REFUSED(read_at(qts, global(1, SLOT_TRIGGER + 0x300), 8, NULL),
            MEMTX_ERROR);
    REFUSED(probe(qts, true, global(1, SLOT_TRIGGER), 8, 1, NULL), MEMTX_ERROR);
    /* Widget space holds no register: big window 4 has no valid entry. */
    REFUSED(read_at(qts, (1ULL << NASID_SHIFT) + IDENTITY, 8, NULL),
            MEMTX_DECODE_ERROR);
    /* The second lock pair: a read takes the lock, a write of 0 frees it. */
    g_assert_cmphex(qtest_readq(qts, global(1, LOCK_STATUS)), ==, 0);
    g_assert_cmphex(qtest_readq(qts, global(1, LOCK_STATUS)), ==, 1);
    REFUSED(probe(qts, true, global(1, LOCK_STATUS), 8, 1, NULL), MEMTX_ERROR);
    REFUSED(probe(qts, true, global(1, LOCK_RELEASE), 8, 1, NULL), MEMTX_ERROR);
    qtest_writeq(qts, global(1, LOCK_RELEASE), 0);
    g_assert_cmphex(qtest_readq(qts, global(1, LOCK_STATUS)), ==, 0);
    g_assert_cmpuint(log_count("a lock read takes the lock"), ==, 1);
    /* These read 0 without a refusal. */
    for (uint64_t off = STATUS_WORD; off <= STATUS_WORD + 0x80; off += 0x80) {
        g_assert_cmpuint(read_at(qts, global(1, off), 8, &v), ==, MEMTX_OK);
        g_assert_cmphex(v, ==, 0);
    }
    g_assert_cmpuint(refusals(), ==, seen);
    /* A real TIO with nothing on corelet 3 has 3 credits for it. */
    g_assert_cmpuint(read_at(qts, global(1, FPGA_CREDIT), 8, &v), ==,
                     MEMTX_OK);
    g_assert_cmphex(v, ==, 3);
    g_assert_cmpuint(refusals(), ==, seen);
    g_assert_cmpuint(read_at(qts, global(1, L1_STATUS), 8, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, 0);
    REFUSED(probe(qts, true, global(1, L1_STATUS), 8, 1, NULL), MEMTX_ERROR);
    REFUSED(read_at(qts, global(1, L1_STATUS + 8), 8, NULL),
            MEMTX_DECODE_ERROR);
    qtest_writeq(qts, global(1, L1_LINK), 1);
    qtest_writeq(qts, global(1, L1_LINK), 2);
    g_assert_cmpuint(log_count("L1 transmit word dropped"), ==, 1);
#undef REFUSED
    qtest_quit(qts);
}

/* A widget space address of the TIO at NASID 1. */
static uint64_t widget(uint64_t off)
{
    return (1ULL << NASID_SHIFT) + off;
}

/* What a PROM does to the card behind corelet 2: place BAR 1, enable it. */
static void place_card(QTestState *qts)
{
    uint64_t cfg = widget(2ULL << 28) + CARD_CONFIG;

    qtest_writel(qts, cfg + 0x10, PCI_BAR0);
    qtest_writel(qts, cfg + 0x14, PCI_BAR1);
    qtest_writew(qts, cfg + 0x04, 7);
}

/* Entry: bit 16 valid, 13:12 the corelet, 7:0 the widget GiB it maps. */
#define ENTRY(corelet, gib) (1ULL << 16 | (uint64_t)(corelet) << 12 | (gib))

static void test_corelets(void)
{
    QTestState *qts = start(",with-tioca=1", CARD);
    uint64_t card = widget(2ULL << 28), v = 1;
    unsigned seen = 0, refused = 0;
    /*
     * Window w, 1 to 7, reads at w GiB and takes entry w - 1; the BAR is 1 GiB
     * up in the corelet.
     */
    static const struct { unsigned w; uint64_t entry; } bad[] = {
        { 1, 0 }, { 3, 2 << 12 | 1 }, { 5, 2 << 12 | 1 },
        { 6, ENTRY(2, 4) }, { 7, 2 << 12 | 1 },
    };
    static const struct { uint64_t off; unsigned size; } unlinked[] = {
        { 0, 8 }, { 0, 4 }, { 8, 8 },
    };

    set_nasid(qts, 1);
    place_card(qts);
    g_assert_cmpuint(read_at(qts, card, 8, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, 0xe020ULL << 12 | 0x24 << 1 | 1);
    /* The PROM loads the ID word at 4 bytes: the same low half. */
    v = 1;
    g_assert_cmpuint(read_at(qts, card, 4, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, 0xe020ULL << 12 | 0x24 << 1 | 1);
    /* Corelets 0, 1 and 3 hold nothing: reads of 4 or 8 bytes give 0. */
    for (unsigned n = 0; n < 4; n++) {
        uint64_t base = widget((uint64_t)n << 28);

        if (n == 2) {
            continue;
        }
        for (unsigned i = 0; i < ARRAY_SIZE(unlinked); i++) {
            v = 1;
            g_assert_cmpuint(read_at(qts, base + unlinked[i].off,
                                     unlinked[i].size, &v), ==, MEMTX_OK);
            g_assert_cmphex(v, ==, 0);
            g_assert_cmpuint(log_count("no corelet linked: ID word read as 0"),
                             ==, ++seen);
        }
        g_assert_cmpuint(probe(qts, true, base, 8, 1, NULL), ==,
                         MEMTX_DECODE_ERROR);
        g_assert_cmpuint(refusals(), ==, ++refused);
    }
    /* Widths reach the card as they are: BAR 1 holds 0x0123456789abcdef. */
    card += LEGACY_WINDOW + PCI_BAR1;
    g_assert_cmpuint(read_at(qts, card + 1, 1, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, 0xcd);
    /* A function nobody answers reads all ones, at the width asked. */
    card = widget(2ULL << 28) + CARD_CONFIG + 0x100;
    g_assert_cmpuint(read_at(qts, card, 2, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, 0xffff);
    g_assert_cmpuint(read_at(qts, card, 4, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, 0xffffffff);

    /* Entry w - 1 serves window w, for every w from 1 to 7. */
    for (unsigned w = 1; w < 8; w++) {
        qtest_writeq(qts, global(1, ITTE + 8 * (w - 1)), ENTRY(2, 1));
        g_assert_cmpuint(read_at(qts, widget((uint64_t)w << 30 | PCI_BAR1), 8,
                                 &v), ==, MEMTX_OK);
        g_assert_cmphex(v, ==, CARD_BAR1);
        /* Not the next window, which has its own entry. */
        if (w < 7) {
            g_assert_cmpuint(read_at(qts, widget((uint64_t)(w + 1) << 30 |
                                                 PCI_BAR1), 8, NULL), ==,
                             MEMTX_DECODE_ERROR);
            g_assert_cmpuint(refusals(), ==, ++refused);
        }
        qtest_writeq(qts, global(1, ITTE + 8 * (w - 1)), 0);
    }
    /* Widths and writes reach the card as they are, through window 7. */
    qtest_writeq(qts, global(1, ITTE + 8 * 6), ENTRY(2, 1));
    for (unsigned size = 1; size <= 8; size *= 2) {
        unsigned skip = size == 8 ? 0 : 1;

        v = 1;
        g_assert_cmpuint(read_at(qts, widget(7ULL << 30 | (PCI_BAR1 + skip)),
                                 size, &v), ==, MEMTX_OK);
        g_assert_cmphex(v, ==,
                        (CARD_BAR1 >> (8 * skip)) & (~0ULL >> (64 - 8 * size)));
    }
    /* The entry's corelet field picks the corelet: 3 holds nothing. */
    qtest_writeq(qts, global(1, ITTE + 8 * 6), ENTRY(3, 1));
    v = 1;
    g_assert_cmpuint(read_at(qts, widget(7ULL << 30 | PCI_BAR1), 8, &v), ==,
                     MEMTX_OK);
    g_assert_cmphex(v, ==, 0);
    g_assert_cmpuint(log_count("no corelet linked: ID word read as 0"), ==,
                     ++seen);
    /* An invalid entry, and a target past the corelet's 4 GiB. */
    refused = refusals();
    for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
        qtest_writeq(qts, global(1, ITTE + 8 * (bad[i].w - 1)), bad[i].entry);
        g_assert_cmpuint(read_at(qts, widget((uint64_t)bad[i].w << 30 |
                                             PCI_BAR1), 8, NULL), ==,
                         MEMTX_DECODE_ERROR);
        g_assert_cmpuint(refusals(), ==, ++refused);
    }
    /* Entry 7 serves the high window, 8 GiB up, whose meaning is unknown. */
    qtest_writeq(qts, global(1, ITTE + 8 * 7), ENTRY(2, 1));
    qtest_writeq(qts, global(1, ITTE), ENTRY(2, 1));
    g_assert_cmpuint(read_at(qts, widget(8ULL << 30 | PCI_BAR1), 8, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(refusals(), ==, ++refused);
    g_assert_cmpuint(read_at(qts, widget(10ULL << 30 | PCI_BAR1), 8, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(refusals(), ==, ++refused);
    qtest_quit(qts);
}

/* An address in the TIO's coretalk space, as the fixture maps it. */
static uint64_t coretalk(uint64_t nasid, unsigned chiplet, uint64_t off)
{
    return CORETALK + (nasid << 40 | (uint64_t)chiplet << 38 | off);
}

static void test_coretalk_memory(void)
{
    QTestState *qts = start(NULL, NULL);
    const uint64_t node[] = { NODE_RAM, NODE_RAM + (2ULL << NASID_SHIFT) };
    const uint64_t bad[] = {
        coretalk(3, 0, 0x1000), coretalk(0x800, 0, 0x1000),
        coretalk(0, 1, 0x1000), coretalk(0, 2, 0x1000),
        coretalk(0, 0, 1ULL << 36), coretalk(0, 0, 1ULL << 37),
    };
    uint64_t v;

    set_nasid(qts, 1);
    /* Memory of nodes 0 and 2 sits at their cacheable range, offset kept. */
    for (unsigned n = 0; n < 2; n++) {
        g_assert_cmpuint(probe(qts, true, coretalk(n * 2, 0, 0x1008), 8,
                               pattern(n), NULL), ==, MEMTX_OK);
        g_assert_cmphex(qtest_readq(qts, node[n] + 0x1008), ==, pattern(n));
    }
    g_assert_cmpuint(read_at(qts, coretalk(2, 0, 0x100a), 2, &v), ==,
                     MEMTX_OK);
    g_assert_cmphex(v, ==, pattern(1) >> 16 & 0xffff);
    /*
     * Odd and high NASIDs, chiplets 1 and 2, and bits 37:36. Each is logged at
     * least once: the memory core may translate an address more than once.
     */
    for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
        unsigned seen = refusals();

        g_assert_cmpuint(read_at(qts, bad[i], 8, NULL), ==,
                         MEMTX_DECODE_ERROR);
        g_assert_cmpuint(refusals(), >, seen);
    }
    /* Even NASID 4 passes the checks, but no memory is behind it. */
    g_assert_cmpuint(read_at(qts, coretalk(4, 0, 0x1000), 8, NULL), !=,
                     MEMTX_OK);
    qtest_quit(qts);
}

/* Slot target: the NASID in bits 63:50, the processor id in 19:4. */
#define TARGET(nasid, pid) ((uint64_t)(nasid) << 50 | (uint64_t)(pid) << 4)
#define TRIGGER(slot) coretalk(1, 1, SLOT_TRIGGER + 0x100 * (slot))
#define SLOT(slot) (0x100 * (slot))

static void test_slot_trigger(void)
{
    QTestState *qts = start(",with-tioca=1,peer=1", CARD " -smp 2");
    const struct { uint64_t addr; bool write; unsigned size, result; } bad[] = {
        { coretalk(1, 0, SLOT_TRIGGER + SLOT(3)), true, 8, MEMTX_DECODE_ERROR },
        { coretalk(1, 2, SLOT_TRIGGER + SLOT(3)), true, 8, MEMTX_DECODE_ERROR },
        { coretalk(1, 3, SLOT_TRIGGER + SLOT(3)), true, 8, MEMTX_DECODE_ERROR },
        { coretalk(1, 1, SLOT_TARGET + SLOT(3)), true, 8, MEMTX_DECODE_ERROR },
        { TRIGGER(3), false, 8, MEMTX_ERROR },
        { TRIGGER(3), true, 4, MEMTX_ERROR },
        /* Slot 4 targets NASID 6, which no SHub holds. */
        { TRIGGER(4), true, 8, MEMTX_ERROR },
    };

    set_nasid(qts, 1);
    qtest_writeq(qts, global(1, SLOT_TARGET + SLOT(3)), TARGET(0, 0x100));
    qtest_writeq(qts, global(1, SLOT_TARGET + SLOT(4)), TARGET(6, 0x100));
    for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
        g_assert_cmpuint(probe(qts, bad[i].write, bad[i].addr, bad[i].size,
                               0x50ULL << 56, NULL), ==, bad[i].result);
        g_assert_cmpuint(refusals(), ==, i + 1);
    }
    /* Slot 3's target id names processor 1. */
    g_assert_cmpuint(probe(qts, true, TRIGGER(3), 8, 0x41ULL << 56, NULL), ==,
                     MEMTX_OK);
    wait_vector(qts, 1, 0x41);
    /* NASID 2 is a SHub with no processors: found, then refused by it. */
    qtest_writeq(qts, global(1, SLOT_TARGET + SLOT(6)), TARGET(2, 0));
    g_assert_cmpuint(probe(qts, true, TRIGGER(6), 8, 0x43ULL << 56, NULL), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(log_count("sgi-shub: vector 0x43"), ==, 1);

    /* A card's INTA stores its vector at slot 5's trigger, via the TIOCA. */
    place_card(qts);
    qtest_writeq(qts, global(1, SLOT_TARGET + SLOT(5)), TARGET(0, 0x100));
    qtest_writeq(qts, global(1, ITTE), ENTRY(2, 1));
    qtest_writeq(qts, widget(2ULL << 28) + CA_INT_MASK, 0);
    qtest_writeq(qts, widget(2ULL << 28) + CA_INTA_DEST,
                 0x45ULL << 56 | (TRIGGER(5) - CORETALK));
    qtest_writel(qts, widget(1ULL << 30 | (PCI_BAR0 + REG_INTERRUPT)), 1);
    wait_vector(qts, 1, 0x45);
    qtest_quit(qts);
}

static void test_reset(void)
{
    g_autofree char *path = g_strdup_printf("%s/l1.sock", tmp_dir);
    g_autofree char *chr = g_strdup_printf("-chardev socket,id=l1,path=%s",
                                           path);
    int srv = qtest_socket_server(path), fd;
    QTestState *qts = start(",l1-chardev=l1", chr);
    uint64_t v, before;

    fd = accept(srv, NULL, NULL);
    set_nasid(qts, 1);
    qtest_writeq(qts, global(1, 0x90060700), 0x1234);
    qtest_writeq(qts, global(1, ITTE + 16), 0x10200);
    qtest_writeq(qts, global(1, PORT_STATUS), BIT35);
    qtest_writeq(qts, global(1, SLOT_TARGET), 0x77);
    qtest_readq(qts, global(1, LOCK_STATUS));
    g_assert_cmpuint(read_at(qts, global(1, IDENTITY), 8, &v), ==, MEMTX_OK);
    qtest_writeq(qts, global(1, L1_LINK), 0x0807060504030201ULL);
    g_assert_cmpint(recv(fd, &v, 8, MSG_WAITALL), ==, 8);
    g_assert_cmphex(GUINT64_FROM_LE(v), ==, 0x0807060504030201ULL);
    g_assert_cmpint(write(fd, "\1\2\3\4\5\6\7\10\11", 9), ==, 9);
    for (int i = 0; i < 500 && !vec_rd(qts, L1_LINK + 0x180); i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(vec_rd(qts, L1_LINK + 0x100), ==, 0x0807060504030201ULL);
    set_nasid(qts, 3);
    before = qom_get_u64(qts, "nasid-generation");
    qtest_system_reset(qts);
    /* The SHub's reset tells the map once; the TIO's is the second. */
    g_assert_cmpuint(qom_get_u64(qts, "nasid-generation"), >=, before + 2);
    g_assert_cmpuint(read_at(qts, global(3, IDENTITY), 8, &v), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmphex(vec_rd(qts, NODE_ID), ==,
                    0x0020000100000000ULL | identity_word(REVISION));
    g_assert_cmphex(vec_rd(qts, 0x90060700), ==, 0);
    g_assert_cmphex(vec_rd(qts, ITTE + 16), ==, 0);
    g_assert_cmphex(vec_rd(qts, PORT_STATUS), ==, 0);
    g_assert_cmphex(vec_rd(qts, SLOT_TARGET), ==, 0);
    g_assert_cmphex(vec_rd(qts, LOCK_STATUS), ==, 0);
    /* Reset dropped the held word and its queue: a lone byte is padded. */
    g_assert_cmpint(write(fd, "\x55", 1), ==, 1);
    for (int i = 0; i < 500 && !vec_rd(qts, L1_LINK + 0x180); i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(vec_rd(qts, L1_LINK + 0x100), ==, 0x7e7e7e7e7e7e7e55ULL);
    vec_wr(qts, L1_LINK + 0x180, 0);
    g_assert_cmphex(vec_rd(qts, L1_LINK + 0x180), ==, 0);
    qtest_quit(qts);
}

static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-tio-migration-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start(NULL, "-S");
    QTestState *to;
    uint64_t before, v;

    set_nasid(from, 1);
    qtest_writeq(from, global(1, 0x90060700), 0x1234);
    qtest_writeq(from, global(1, ITTE + 16), 0x10200);
    qtest_writeq(from, global(1, SLOT_TARGET + 0x200), 0x77);
    qtest_readq(from, global(1, LOCK_STATUS));

    to = start(NULL, "-S -incoming defer");
    before = qom_get_u64(to, "nasid-generation");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration_status(to, "completed", 30);

    /* Tells the map once for the SHub, four times for the cable, once here. */
    g_assert_cmpuint(qom_get_u64(to, "nasid-generation"), >=, before + 6);
    g_assert_cmpuint(read_at(to, global(1, IDENTITY), 8, &v), ==, MEMTX_OK);
    g_assert_cmphex(v, ==, identity_word(REVISION));
    g_assert_cmphex(qtest_readq(to, global(1, 0x90060700)), ==, 0x1234);
    g_assert_cmphex(qtest_readq(to, global(1, ITTE + 16)), ==, 0x10200);
    g_assert_cmphex(qtest_readq(to, global(1, SLOT_TARGET + 0x200)), ==, 0x77);
    g_assert_cmphex(qtest_readq(to, global(1, LOCK_STATUS)), ==, 1);

    qtest_quit(to);
    qtest_quit(from);
    /* Incoming migration cleanup may already have removed its listener. */
    if (unlink(socket) < 0) {
        g_assert_cmpint(errno, ==, ENOENT);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static unsigned try_realize(QTestState *qts, const char *spec)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine', 'property': 'try-realize', "
                             "'value': %s}}", spec);
    return qom_get_u64(qts, "try-result");
}

static void test_properties(void)
{
    QTestState *qts = start(NULL, NULL);

    g_assert_cmpuint(try_realize(qts, "-,m"), ==, 0);
    g_assert_cmpuint(try_realize(qts, "16,m"), ==, 0);
    g_assert_cmpuint(try_realize(qts, "2,-"), ==, 0);
    g_assert_cmpuint(try_realize(qts, "15,m"), ==, 1);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;
    GError *err = NULL;

    g_test_init(&argc, &argv, NULL);
    if (!qtest_has_machine("x-tio-test")) {
        g_test_message("x-tio-test is not built in");
        return 0;
    }
    tmp_dir = g_dir_make_tmp("sgi-tio-test-XXXXXX", &err);
    g_assert_no_error(err);

    qtest_add_func("/sgi-tio/identity", test_identity);
    qtest_add_func("/sgi-tio/node-id/rmw", test_node_id);
    qtest_add_func("/sgi-tio/vector/read-and-forward", test_vector_forward);
    qtest_add_func("/sgi-tio/vector/arrival-port", test_arrival_port);
    qtest_add_func("/sgi-tio/registers/rtc", test_rtc);
    qtest_add_func("/sgi-tio/ports/link-status", test_link_status);
    qtest_add_func("/sgi-tio/registers/storage", test_storage);
    qtest_add_func("/sgi-tio/registers/ni-reset-enable", test_ni_reset_en);
    qtest_add_func("/sgi-tio/registers/refusals", test_refusals);
    qtest_add_func("/sgi-tio/corelet", test_corelets);
    qtest_add_func("/sgi-tio/coretalk/memory", test_coretalk_memory);
    qtest_add_func("/sgi-tio/interrupts/slot-trigger", test_slot_trigger);
    qtest_add_func("/sgi-tio/reset", test_reset);
    qtest_add_func("/sgi-tio/migration", test_migration);
    qtest_add_func("/sgi-tio/properties", test_properties);

    ret = g_test_run();
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
    return ret;
}
