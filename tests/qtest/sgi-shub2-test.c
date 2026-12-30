/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SHub 2 identity rows, on the x-shub2-test fixture machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "sgi-shub-test-util.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "qobject/qdict.h"

#define LOCAL 0x200000000ULL
#define GLOBAL 0x300000000ULL       /* NASID 0 */
#define CHIP_WORD 0x0ULL
#define SLICE_PRESENT 0x20020010ULL
#define ADDRESS_MODE_WORD 0x20110000ULL
#define PROCESSOR_TYPE_WORD 0x20110010ULL
#define NODE_WORD 0x10060f00ULL
#define CHIP_WORD_VALUE 0x254000ULL /* part 0x254 in bits 27:12 */
#define NODE_WORD_WRITABLE (0xffffffULL << 32)
#define NASID(n) ((uint64_t)(n) << 32)
#define GLOBAL_OF(nasid, shift) (GLOBAL | (uint64_t)(nasid) << (shift))

#define HARD_RESET 0x10060780ULL
#define RTC_CTL 0x10060700ULL
#define RTC 0x101c0000ULL
#define ELECT 0x101d0080ULL
#define ELECT_ALIAS 0x101d0088ULL
/* The clock control the PROM writes: enabled, count 4, so 50 ns a tick. */
#define RTC_CTL_PROM 0x100000041ULL

#define L1_TX_DATA 0x10038000ULL
#define L1_TX_STATUS 0x10038080ULL
#define L1_RX_DATA 0x10038100ULL
#define L1_RX_STATUS 0x10038180ULL
#define RACK_SLOT 0x10038200ULL

/* MemTxResult values, as the fixture's probe reports them. */
#define TX_OK 0
#define TX_ERROR 1
#define TX_DECODE_ERROR 2

static const uint64_t rows[] = {
    CHIP_WORD, SLICE_PRESENT, ADDRESS_MODE_WORD, PROCESSOR_TYPE_WORD, NODE_WORD,
};

static char *tmp_dir;
static char *unimp_log;
static unsigned unimp_serial;

static QTestState *start_full(const char *args, unsigned cpus,
                              const char *extra)
{
    g_free(unimp_log);
    unimp_log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, unimp_serial++);
    return qtest_initf("-machine x-shub2-test%s%s -smp %u -d unimp -D %s %s",
                       args[0] ? "," : "", args, cpus, unimp_log, extra);
}

static QTestState *start_smp(const char *args, unsigned cpus)
{
    return start_full(args, cpus, "");
}

static QTestState *start(const char *args)
{
    return start_smp(args, 1);
}

/* Occurrences of @needle in the -d unimp log so far. */
static unsigned log_count(const char *needle)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(unimp_log, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, needle)); p++) {
            n++;
        }
    }
    return n;
}

/* The MemTxResult of an access, which a qtest read or write hides. */
static unsigned probe(QTestState *qts, bool write, uint64_t addr,
                      unsigned size, uint64_t value)
{
    g_autofree char *spec = g_strdup_printf("%c,0x%" PRIx64 ",%u,0x%" PRIx64,
                                            write ? 'w' : 'r', addr, size,
                                            value);
    QDict *reply;
    unsigned result;

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine', 'property': 'probe', 'value': %s}}", spec);
    reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                      "{'path': '/machine', 'property': 'probe-result'}}");
    result = qdict_get_int(reply, "return");
    qobject_unref(reply);
    return result;
}

/* A value the node word would take, so a read-only row's refusal is its own. */
static void assert_write_refused(QTestState *qts, uint64_t addr)
{
    g_assert_cmpuint(probe(qts, true, addr, 8, NASID(2)), ==, TX_ERROR);
}

static uint32_t fixture_count(QTestState *qts, const char *name)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine', 'property': %s}}", name);
    uint32_t value = qdict_get_int(reply, "return");

    qobject_unref(reply);
    return value;
}

/* The word reads address-mode, whatever the machine was given. */
static void test_address_mode(void)
{
    static const unsigned modes[] = { 0, 3, 4 };

    for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
        g_autofree char *args = g_strdup_printf("address-mode=%u", modes[i]);
        QTestState *qts = start(args);

        g_assert_cmphex(qtest_readq(qts, LOCAL + ADDRESS_MODE_WORD), ==,
                        modes[i]);
        g_assert_cmpuint(probe(qts, false, LOCAL + ADDRESS_MODE_WORD, 8, 0), ==,
                         TX_OK);
        assert_write_refused(qts, LOCAL + ADDRESS_MODE_WORD);
        g_assert_cmphex(qtest_readq(qts, LOCAL + ADDRESS_MODE_WORD), ==,
                        modes[i]);
        qtest_quit(qts);
    }
}

static void test_chip_word(void)
{
    QTestState *qts = start("");
    uint64_t word = qtest_readq(qts, LOCAL + CHIP_WORD);

    g_assert_cmphex(word, ==, CHIP_WORD_VALUE);
    g_assert_cmphex((word >> 12) & 0xffff, ==, 0x254);
    g_assert_cmphex((word >> 28) & 0xf, ==, 0);
    assert_write_refused(qts, LOCAL + CHIP_WORD);
    g_assert_cmphex(qtest_readq(qts, LOCAL + CHIP_WORD), ==, CHIP_WORD_VALUE);
    qtest_quit(qts);
}

/* A refused read returns 0 too, so the read must be accepted. */
static void test_processor_type(void)
{
    QTestState *qts = start("");

    g_assert_cmpuint(probe(qts, false, LOCAL + PROCESSOR_TYPE_WORD, 8, 0), ==,
                     TX_OK);
    g_assert_cmphex(qtest_readq(qts, LOCAL + PROCESSOR_TYPE_WORD), ==, 0);
    assert_write_refused(qts, LOCAL + PROCESSOR_TYPE_WORD);
    g_assert_cmpuint(log_count("unsupported"), ==, 1);
    qtest_quit(qts);
}

static void check_window_follows_nasid(unsigned mode)
{
    g_autofree char *args = g_strdup_printf("address-mode=%u", mode);
    unsigned shift = 40 - mode;
    QTestState *qts = start(args);
    uint32_t base = fixture_count(qts, "nasid-notified");
    uint64_t moved = GLOBAL_OF(2, shift);

    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 0);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    qtest_writeq(qts, LOCAL + NODE_WORD, NASID(2));
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, NASID(2));
    g_assert_cmphex(qtest_readq(qts, moved + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    g_assert_cmphex(qtest_readq(qts, moved + NODE_WORD), ==, NASID(2));
    /* The old address no longer reaches the device, so nothing is logged. */
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==, 0);
    g_assert_cmpuint(probe(qts, false, GLOBAL + CHIP_WORD, 8, 0), ==,
                     TX_DECODE_ERROR);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, base + 1);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 2);
    /* A write through the moved window reaches the same word. */
    qtest_writeq(qts, moved + NODE_WORD, NASID(5));
    g_assert_cmphex(qtest_readq(qts, GLOBAL_OF(5, shift) + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    g_assert_cmphex(qtest_readq(qts, moved + CHIP_WORD), ==, 0);
    qtest_quit(qts);
}

/* The window sits at 0x3_0000_0000 | NASID << (40 - address-mode). */
static void test_nasid_moves_the_global_window(void)
{
    check_window_follows_nasid(0);
    check_window_follows_nasid(2);
}

/* Bits 55:32 take a write; a write that changes any other bit fails. */
static void test_node_word_writable_bits(void)
{
    static const unsigned refused[] = { 0, 11, 28, 31, 56, 58, 63 };
    QTestState *qts = start("");
    uint32_t notified = fixture_count(qts, "nasid-notified");
    unsigned lines = 0;

    /* Sharing fields and the range check leave the NASID, and the window. */
    qtest_writeq(qts, LOCAL + NODE_WORD, 1ULL << 46);
    qtest_writeq(qts, LOCAL + NODE_WORD, (1ULL << 46) | (1ULL << 55));
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==,
                    (1ULL << 46) | (1ULL << 55));
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    qtest_writeq(qts, LOCAL + NODE_WORD, (1ULL << 48) | (1ULL << 53));
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==,
                    (1ULL << 48) | (1ULL << 53));
    /* The sharing-domain size bit, which the node set-up method sets. */
    qtest_writeq(qts, LOCAL + NODE_WORD, 1ULL << 54);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 1ULL << 54);
    qtest_writeq(qts, LOCAL + NODE_WORD, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, notified + 5);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);

    for (unsigned i = 0; i < ARRAY_SIZE(refused); i++) {
        g_assert_cmpuint(probe(qts, true, LOCAL + NODE_WORD, 8,
                               1ULL << refused[i]), ==, TX_ERROR);
        /* A NASID in the same write is not applied either. */
        g_assert_cmpuint(probe(qts, true, LOCAL + NODE_WORD, 8,
                               NASID(2) | (1ULL << refused[i])), ==, TX_ERROR);
        g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 0);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                        CHIP_WORD_VALUE);
        lines += 2;
        g_assert_cmpuint(log_count("unsupported write at 0x10060f00"), ==,
                         lines);
    }
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, notified + 5);

    /* Every writable bit at once. */
    qtest_writeq(qts, LOCAL + NODE_WORD, NODE_WORD_WRITABLE);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==,
                    NODE_WORD_WRITABLE);
    qtest_quit(qts);
}

static void test_node_word_width_and_reset(void)
{
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + NODE_WORD, NASID(2));
    g_assert_cmpuint(probe(qts, true, LOCAL + NODE_WORD, 4, NASID(2) >> 32), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + NODE_WORD, 4, 0), ==, TX_ERROR);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, NASID(2));
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 0);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_OF(2, 40) + CHIP_WORD), ==, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 0);
    qtest_quit(qts);
}

/* Bits 1:0 are the slices with a processor; bit 2 says they are ready. */
static void check_slice_presence(const char *args, unsigned cpus,
                                 uint64_t expected)
{
    QTestState *qts = start_smp(args, cpus);

    g_assert_cmpuint(probe(qts, false, LOCAL + SLICE_PRESENT, 8, 0), ==,
                     TX_OK);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SLICE_PRESENT), ==, expected);
    assert_write_refused(qts, LOCAL + SLICE_PRESENT);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SLICE_PRESENT), ==, expected);
    qtest_quit(qts);
}

static void test_slice_presence(void)
{
    check_slice_presence("slice-cpus=0-", 1, 5);
    check_slice_presence("slice-cpus=-0", 1, 6);
    check_slice_presence("slice-cpus=01", 2, 7);
    check_slice_presence("slice-cpus=--", 1, 0);
    /* Processors that are not linked are not present. */
    check_slice_presence("", 2, 0);
}

/* No row is a decode error and a bad width a bus error; each logs once. */
static void test_refusals(void)
{
    static const uint64_t unlisted[] = {
        0x8, CHIP_WORD + 0x10, SLICE_PRESENT + 4, PROCESSOR_TYPE_WORD + 4,
        NODE_WORD + 8, 0x80000000,
    };
    QTestState *qts = start("");
    unsigned lines = 0;

    for (unsigned i = 0; i < ARRAY_SIZE(unlisted); i++) {
        g_assert_cmpuint(probe(qts, false, LOCAL + unlisted[i], 8, 0), ==,
                         TX_DECODE_ERROR);
        g_assert_cmpuint(probe(qts, true, GLOBAL + unlisted[i], 8, 1), ==,
                         TX_DECODE_ERROR);
        lines += 2;
        g_assert_cmpuint(log_count("register not modelled"), ==, lines);
    }
    g_assert_cmpuint(log_count("sgi-shub2: unsupported read at 0x8 size 8 "
                               "value 0x0: register not modelled"), ==, 1);
    g_assert_cmpuint(log_count("sgi-shub2: unsupported write at 0x8 size 8 "
                               "value 0x1: register not modelled"), ==, 1);
    lines = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
        for (unsigned size = 1; size < 8; size *= 2) {
            g_assert_cmpuint(probe(qts, false, LOCAL + rows[i], size, 0), ==,
                             TX_ERROR);
            g_assert_cmpuint(probe(qts, true, GLOBAL + rows[i], size, 0), ==,
                             TX_ERROR);
            lines += 2;
            g_assert_cmpuint(log_count("register is 64 bits wide"), ==, lines);
        }
    }
    g_assert_cmpuint(log_count("size 4 value 0x0: register is 64 bits wide"),
                     ==, 10);
    qtest_quit(qts);
}

/* Both windows answer every row at the same offset. */
static void test_rows_in_both_windows(void)
{
    QTestState *qts = start_smp("address-mode=3,slice-cpus=01", 2);
    const uint64_t expected[] = { CHIP_WORD_VALUE, 7, 3, 0, 0 };

    for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
        g_assert_cmpuint(probe(qts, false, GLOBAL + rows[i], 8, 0), ==, TX_OK);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + rows[i]), ==, expected[i]);
        g_assert_cmphex(qtest_readq(qts, LOCAL + rows[i]), ==, expected[i]);
    }
    assert_write_refused(qts, GLOBAL + ADDRESS_MODE_WORD);
    g_assert_cmpuint(probe(qts, true, GLOBAL + NODE_WORD, 8, 1ULL << 56), ==,
                     TX_ERROR);
    qtest_quit(qts);
}


/* The tests below name every offset from the datasheet, not from the model. */
typedef struct Group {
    uint64_t base;
    unsigned count;
    unsigned step;
} Group;

#define ONE(o) { o, 1, 0 }

static const uint64_t firmware_words[] = {
    0x101d0100, 0x101d0280, 0x101d0300, 0x101d0380, 0x101d0c00,
    0x101d0400, 0x101d0480, 0x50031570,
    0x500315e0, 0x500315f0, 0x50031590, 0x500315b0, 0x10068300,
};

/* Per port p = 0, 1: the words at base + 0x2000 * p or base + 0x200 * p. */
static const Group port_words[] = {
    { 0x50000020, 2, 0x2000 }, { 0x50030490, 2, 0x200 },
    { 0x500304b0, 2, 0x200 }, { 0x500304c0, 2, 0x200 },
    { 0x500304d0, 2, 0x200 }, { 0x500304e0, 2, 0x200 },
    { 0x50030500, 2, 0x200 }, { 0x50030520, 2, 0x200 },
};

/* The 27 interrupt configuration and enable pairs. */
static const uint64_t int_pairs[][2] = {
    { 0x10000480, 0x10000500 }, { 0x10000580, 0x10000600 },
    { 0x10000680, 0x10000700 }, { 0x10000780, 0x10000800 },
    { 0x10000880, 0x10000900 }, { 0x10000980, 0x10000a00 },
    { 0x10000a80, 0x10000b00 }, { 0x10000b80, 0x10000c00 },
    { 0x10000c80, 0x10000d00 }, { 0x10000d80, 0x10000e00 },
    { 0x10001780, 0x10001800 }, { 0x10001880, 0x10001900 },
    { 0x10001980, 0x10001a00 }, { 0x10001a80, 0x10001b00 },
    { 0x10000080, 0x10000200 }, { 0x10000180, 0x10000280 },
    { 0x10000f80, 0x10001100 }, { 0x10001080, 0x10001180 },
    { 0x10001b80, 0x10001c00 }, { 0x10001c80, 0x10001d00 },
    { 0x10001d80, 0x10001e00 }, { 0x10001e80, 0x10001f00 },
    { 0x10001280, 0x10001300 }, { 0x10001380, 0x10001400 },
    { 0x10001480, 0x10001500 }, { 0x10001580, 0x10001600 },
    { 0x10001680, 0x10001700 },
};

/* The offsets the firmware's initial register writes use, in table order. */
static const Group init_writes[] = {
    /* Three tables of four words */
    ONE(0x500315c0), ONE(0x50031b50), ONE(0x500312c0), ONE(0x50031280),
    ONE(0x500315d0), ONE(0x50031b40), ONE(0x500312d0), ONE(0x50031290),
    ONE(0x50031700), ONE(0x50031710), ONE(0x50031800), ONE(0x50031810),
    /* Three words and five lists */
    ONE(0x50031110), ONE(0x50031360), ONE(0x50031370),
    { 0x50031120, 6, 0x10 }, ONE(0x50031820), ONE(0x50031830),
    ONE(0x50031b60), ONE(0x50031b70), { 0x50031a00, 4, 0x10 },
    { 0x50031bc0, 4, 0x10 }, { 0x50031300, 6, 0x10 },
    { 0x500317d0, 3, 0x10 }, ONE(0x500319e0), ONE(0x500319f0),
    ONE(0x50031380), ONE(0x50031390), { 0x50031900, 8, 0x10 },
    ONE(0x500319c0), ONE(0x500319d0),
    /* The table of 96 pairs, less the two event offsets */
    ONE(0x20060688), ONE(0x20060608), ONE(0x20060788), ONE(0xc0),
    ONE(0x100), ONE(0xd0), { 0x50040508, 2, 0x20 }, { 0x50040608, 2, 0x20 },
    { 0x50040518, 2, 0x20 }, { 0x50040618, 2, 0x20 }, { 0x50040208, 2, 0x20 },
    { 0x50040218, 2, 0x20 }, { 0x50040308, 2, 0x20 }, { 0x50040408, 2, 0x20 },
    { 0x50040418, 2, 0x20 }, { 0x50040008, 2, 0x20 }, ONE(0x10050688),
    ONE(0x10050608), ONE(0x30000080), ONE(0x30000180),
    ONE(0x10071000), ONE(0x10071380), ONE(0x10071300), ONE(0x10071400),
    ONE(0x90), ONE(0x88), ONE(0xe0), ONE(0xa8), ONE(0xb0), ONE(0xf0),
    ONE(0x98), ONE(0xa0), ONE(0xe8), ONE(0x10071180), ONE(0x10071200),
    ONE(0x10071280), ONE(0x10071100), ONE(0x10071080), ONE(0x10071900),
    ONE(0x10071980), ONE(0x10071880), ONE(0x10050280), ONE(0x10050300),
    ONE(0x10050380), ONE(0x10050400), ONE(0x10050480), ONE(0x10050500),
    ONE(0x10050700), ONE(0x30000200), { 0x50000048, 3, 8 },
    { 0x50002048, 3, 8 }, ONE(0x50040060), ONE(0x50040070), ONE(0x50040080),
    ONE(0x500400a0), ONE(0x500400b0), ONE(0x500400c0), ONE(0x500400d0),
    ONE(0x500400f0), { 0x50040100, 8, 0x10 }, ONE(0x50040260),
    ONE(0x50040270), ONE(0x50040360), ONE(0x50040460), ONE(0x50040470),
    { 0x50040560, 4, 0x10 }, { 0x50040660, 4, 0x10 },
    /* Eight pairs */
    ONE(0x20050a80), ONE(0x20050080), ONE(0x20050500), ONE(0x20060080),
    ONE(0x20060480), ONE(0x20052070), ONE(0x20052060), ONE(0x20052068),
    /* Twenty-seven pairs */
    ONE(0xd8), ONE(0x4a000), ONE(0x6a000), ONE(0x33020), ONE(0x33820),
    ONE(0x53020), ONE(0x53820), ONE(0x33000), ONE(0x33800), ONE(0x53000),
    ONE(0x53800), ONE(0x33040), ONE(0x33840), ONE(0x53040), ONE(0x53840),
    ONE(0x50040040), ONE(0x50040240), ONE(0x50040250), ONE(0x50040340),
    ONE(0x50040440), ONE(0x50040450), ONE(0x50040540), ONE(0x50040550),
    ONE(0x50040640), ONE(0x50040650), ONE(0x10050580), ONE(0x30000280),
};

/* Other registers the firmware sets up, outside the init tables. */
static const uint64_t setup_words[] = {
    0x10020000, 0x100d8, 0x10060c00, 0x10060c80, 0x10060d00, 0x10060d80,
    0x20110008, 0x31000, 0x51000, 0x10000400, 0x10064380, 0x10064400,
    0x10068200,
};

/* A value for the n-th word, so a word that reads another's is caught. */
static uint64_t pattern(unsigned n)
{
    return 0x0123456789abcdefULL ^ ((uint64_t)(n + 1) * 0x0101010101010101ULL);
}

/* The init tables clear error words through their write-1-to-clear aliases. */
static const Group aliases[] = {
    { 0x20060608, 2, 0x80 }, ONE(0x20060788), { 0xc0, 2, 0x10 }, ONE(0x100),
    { 0x50040508, 4, 0x10 }, { 0x50040608, 4, 0x10 }, { 0x50040208, 2, 0x20 },
    { 0x50040308, 2, 0x20 }, { 0x50040408, 2, 0x20 }, { 0x50040008, 2, 0x20 },
    { 0x10050608, 2, 0x80 },
};

/* The two whose register is 0x80 above and not 8 below. */
static const uint64_t bte_aliases[] = { 0x30000080, 0x30000180 };

typedef void (*OffsetFn)(QTestState *qts, uint64_t offset, unsigned n,
                         void *data);

static unsigned for_groups(QTestState *qts, const Group *groups,
                           unsigned ngroups, OffsetFn fn, void *data)
{
    unsigned n = 0;

    for (unsigned i = 0; i < ngroups; i++) {
        for (unsigned j = 0; j < groups[i].count; j++) {
            fn(qts, groups[i].base + j * groups[i].step, n++, data);
        }
    }
    return n;
}

static void assert_reads(QTestState *qts, uint64_t offset, uint64_t expected)
{
    g_assert_cmpuint(probe(qts, false, LOCAL + offset, 8, 0), ==, TX_OK);
    g_assert_cmphex(qtest_readq(qts, LOCAL + offset), ==, expected);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + offset), ==, expected);
}

static void read_zero_cb(QTestState *qts, uint64_t offset, unsigned n, void *d)
{
    assert_reads(qts, offset, 0);
}

static void write_pattern_cb(QTestState *qts, uint64_t offset, unsigned n,
                             void *d)
{
    qtest_writeq(qts, LOCAL + offset, pattern(n));
}

static void read_pattern_cb(QTestState *qts, uint64_t offset, unsigned n,
                            void *d)
{
    assert_reads(qts, offset, pattern(n));
}

static void as_groups(const uint64_t *offsets, unsigned count, Group *out)
{
    for (unsigned i = 0; i < count; i++) {
        out[i] = (Group){ offsets[i], 1, 0 };
    }
}

/* Plain storage: reads 0 from reset, keeps its own value, both windows. */
static void test_storage_rows(void)
{
    Group words[ARRAY_SIZE(firmware_words) + 2 * ARRAY_SIZE(int_pairs) +
                ARRAY_SIZE(port_words)];
    QTestState *qts = start("");
    unsigned count = ARRAY_SIZE(firmware_words);

    as_groups(firmware_words, ARRAY_SIZE(firmware_words), words);
    for (unsigned i = 0; i < ARRAY_SIZE(int_pairs); i++) {
        as_groups(int_pairs[i], 2, &words[count]);
        count += 2;
    }
    memcpy(&words[count], port_words, sizeof(port_words));
    count += ARRAY_SIZE(port_words);

    g_assert_cmpuint(for_groups(qts, words, count, read_zero_cb, NULL), ==,
                     13 + 54 + 16);
    for_groups(qts, words, count, write_pattern_cb, NULL);
    for_groups(qts, words, count, read_pattern_cb, NULL);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    qtest_system_reset(qts);
    for_groups(qts, words, count, read_zero_cb, NULL);
    qtest_quit(qts);
}

/*
 * With no cable the link credit words of both ports read bits 22:16 as 0,
 * which the PROM's NUMAlink test takes as link down. A write changes nothing.
 */
static void test_unlinked_flow_words(void)
{
    QTestState *qts = start("");

    for (unsigned i = 0; i < 8; i++) {
        uint64_t offset = 0x50001040 + 0x2000 * (i / 4) + 0x10 * (i % 4);

        assert_reads(qts, offset, 0x1800);
        g_assert_cmphex(qtest_readq(qts, LOCAL + offset) & 0x7f0000, ==, 0);
        qtest_writeq(qts, LOCAL + offset, ~0ULL);
        assert_reads(qts, offset, 0x1800);
    }
    qtest_quit(qts);
}

/* The PROM sets the low 10 bits of a port's word to 0x190, keeping the rest. */
static void test_port_word_read_modify_write(void)
{
    QTestState *qts = start("");

    for (unsigned p = 0; p < 2; p++) {
        uint64_t addr = LOCAL + 0x50000020 + 0x2000 * p;
        uint64_t old = 0xfedcba9876543210ULL + p;

        qtest_writeq(qts, addr, old);
        qtest_writeq(qts, addr, (qtest_readq(qts, addr) & ~0x3ffULL) | 0x190);
        g_assert_cmphex(qtest_readq(qts, addr), ==, (old & ~0x3ffULL) | 0x190);
    }
    qtest_quit(qts);
}

/* Storage is 64 bits wide: a narrower access fails and changes nothing. */
static void test_storage_width(void)
{
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + 0x101d0c00, pattern(0));
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x101d0c00, 4, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x101d0c00, 4, 0), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x10020000, 4, 1), ==, TX_ERROR);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x101d0c00), ==, pattern(0));
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x10020000), ==, 0);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x20110008, 4, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, GLOBAL + 0x51000, 2, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x10000400, 4, 0), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x10064400, 4, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x50030690, 4, 0), ==, TX_ERROR);
    g_assert_cmpuint(log_count("register is 64 bits wide"), ==, 8);
    qtest_quit(qts);
}

static bool in_groups(const Group *groups, unsigned ngroups, uint64_t offset)
{
    for (unsigned i = 0; i < ngroups; i++) {
        for (unsigned j = 0; j < groups[i].count; j++) {
            if (groups[i].base + j * groups[i].step == offset) {
                return true;
            }
        }
    }
    return false;
}

static bool is_alias(uint64_t offset)
{
    return in_groups(aliases, ARRAY_SIZE(aliases), offset) ||
           offset == bte_aliases[0] || offset == bte_aliases[1];
}

/* Reads 0 from reset, which the log says is not a known value, then stores. */
static void named_word_cb(QTestState *qts, uint64_t offset, unsigned n,
                          void *data)
{
    unsigned *stored = data;

    if (is_alias(offset)) {
        assert_reads(qts, offset, 0);
        return;
    }
    assert_reads(qts, offset, 0);
    qtest_writeq(qts, LOCAL + offset, pattern(n));
    assert_reads(qts, offset, pattern(n));
    (*stored)++;
}

static void read_zero_after_reset_cb(QTestState *qts, uint64_t offset,
                                     unsigned n, void *d)
{
    g_assert_cmphex(qtest_readq(qts, LOCAL + offset), ==, 0);
}

static void test_named_words(void)
{
    Group words[ARRAY_SIZE(setup_words)];
    QTestState *qts = start("");
    unsigned stored = 0;

    as_groups(setup_words, ARRAY_SIZE(setup_words), words);
    /* 187 writes in the firmware's tables, less the two event offsets. */
    g_assert_cmpuint(for_groups(qts, init_writes, ARRAY_SIZE(init_writes),
                                named_word_cb, &stored), ==, 185);
    for_groups(qts, words, ARRAY_SIZE(words), named_word_cb, &stored);
    g_assert_cmpuint(stored, ==, 185 - 26 + ARRAY_SIZE(setup_words));
    /* Three reads of each before its first write. */
    g_assert_cmpuint(log_count("reset value is not known"), ==, 3 * stored);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    qtest_system_reset(qts);
    for_groups(qts, init_writes, ARRAY_SIZE(init_writes),
               read_zero_after_reset_cb, NULL);
    for_groups(qts, words, ARRAY_SIZE(words), read_zero_after_reset_cb, NULL);
    qtest_quit(qts);
}

static void check_alias(QTestState *qts, uint64_t alias, uint64_t reg)
{
    qtest_writeq(qts, LOCAL + reg, 0xff00ff);
    assert_reads(qts, alias, 0xff00ff);
    qtest_writeq(qts, GLOBAL + alias, 0x0f000f);
    assert_reads(qts, reg, 0xf000f0);
    assert_reads(qts, alias, 0xf000f0);
}

static void alias_cb(QTestState *qts, uint64_t offset, unsigned n, void *d)
{
    check_alias(qts, offset, offset - 8);
}

/* An error alias reads its register, and a written 1 clears a bit there. */
static void test_error_aliases(void)
{
    QTestState *qts = start("");

    g_assert_cmpuint(for_groups(qts, aliases, ARRAY_SIZE(aliases), alias_cb,
                                NULL), ==, 24);
    for (unsigned i = 0; i < ARRAY_SIZE(bte_aliases); i++) {
        check_alias(qts, bte_aliases[i], bte_aliases[i] + 0x80);
    }
    /* SH2_SCRATCH5: its alias reads it; what a write does is not known. */
    qtest_writeq(qts, LOCAL + 0x101d0280, 0x55);
    assert_reads(qts, 0x101d0288, 0x55);
    assert_write_refused(qts, LOCAL + 0x101d0288);
    qtest_quit(qts);
}

/* Five units of 256 local, 256 global and one override word, 0x2000 apart. */
static void test_routing_tables(void)
{
    static const uint64_t edges[] = { 0, 0x7f8, 0x800, 0xff8, 0x1000 };
    QTestState *qts = start("");
    unsigned n = 0;

    for (unsigned unit = 0; unit < 5; unit++) {
        for (unsigned i = 0; i < ARRAY_SIZE(edges); i++) {
            uint64_t offset = 0x50020000 + 0x2000 * unit + edges[i];

            assert_reads(qts, offset, 0);
            qtest_writeq(qts, LOCAL + offset, pattern(n));
            assert_reads(qts, offset, pattern(n));
            n++;
        }
        /* The last word before the next unit. */
        g_assert_cmpuint(probe(qts, false, LOCAL + 0x50021ff8 + 0x2000 * unit,
                               8, 0), ==, TX_DECODE_ERROR);
    }
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x5001fff8, 8, 0), ==,
                     TX_DECODE_ERROR);
    qtest_system_reset(qts);
    assert_reads(qts, 0x50024000, 0);
    qtest_quit(qts);
}

/* The front-side-bus configuration word reads 0 and takes no write. */
static void test_fsb_power_on_config(void)
{
    QTestState *qts = start("");

    assert_reads(qts, 0x20010008, 0);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x20010008, 8, 1), ==, TX_ERROR);
    assert_reads(qts, 0x20010008, 0);
    qtest_quit(qts);
}

/* Offsets SGI names no register at stay refused, in both directions. */
static void test_unlisted_offsets(void)
{
    static const uint64_t unlisted[] = {
        0x18, 0x78, 0x10071008, 0x10071a00, 0x20012000, 0x30040200,
        0x30090000, 0x40000000, 0x50040010, 0x50050000, 0x10061800, 0xf0040010,
    };
    QTestState *qts = start("");

    for (unsigned i = 0; i < ARRAY_SIZE(unlisted); i++) {
        g_assert_cmpuint(probe(qts, false, LOCAL + unlisted[i], 8, 0), ==,
                         TX_DECODE_ERROR);
        g_assert_cmpuint(probe(qts, true, GLOBAL + unlisted[i], 8, 1), ==,
                         TX_DECODE_ERROR);
    }
    g_assert_cmpuint(log_count("register not modelled"), ==,
                     2 * ARRAY_SIZE(unlisted));
    qtest_quit(qts);
}

/* The first writer through the alias keeps the word; a direct write wins. */
static void test_election(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readq(qts, LOCAL + ELECT), ==, 0);
    qtest_writeq(qts, LOCAL + ELECT_ALIAS, 3);
    qtest_writeq(qts, GLOBAL + ELECT_ALIAS, 5);
    g_assert_cmphex(qtest_readq(qts, LOCAL + ELECT), ==, 3);
    g_assert_cmpuint(probe(qts, true, LOCAL + ELECT_ALIAS, 8, 6), ==, TX_OK);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + ELECT), ==, 3);
    qtest_writeq(qts, LOCAL + ELECT, 7);
    qtest_writeq(qts, LOCAL + ELECT_ALIAS, 9);
    g_assert_cmphex(qtest_readq(qts, LOCAL + ELECT), ==, 7);
    qtest_writeq(qts, LOCAL + ELECT, 0);
    qtest_writeq(qts, LOCAL + ELECT_ALIAS, 4);
    g_assert_cmphex(qtest_readq(qts, LOCAL + ELECT), ==, 4);
    g_assert_cmpuint(probe(qts, false, LOCAL + ELECT_ALIAS, 8, 0), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(qts, false, GLOBAL + ELECT_ALIAS, 8, 0), ==,
                     TX_ERROR);
    g_assert_cmpuint(log_count("unsupported read at 0x101d0088"), ==, 2);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + ELECT), ==, 0);
    qtest_quit(qts);
}

/* Take side: a read returns the old value and sets it. Release: write 0. */
static void test_locks(void)
{
    static const uint64_t release[] = { 0x101d0180, 0x101d0200 };
    QTestState *qts = start("");

    for (unsigned i = 0; i < 2; i++) {
        uint64_t take = release[i] + 8;
        uint64_t other = release[1 - i] + 8;

        g_assert_cmphex(qtest_readq(qts, LOCAL + take), ==, 0);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + take), ==, 1);
        /* The other lock is its own. */
        g_assert_cmphex(qtest_readq(qts, LOCAL + other), ==, 0);
        g_assert_cmphex(qtest_readq(qts, LOCAL + other), ==, 1);
        qtest_writeq(qts, LOCAL + release[i], 0);
        g_assert_cmphex(qtest_readq(qts, LOCAL + take), ==, 0);
        g_assert_cmphex(qtest_readq(qts, LOCAL + take), ==, 1);
        g_assert_cmphex(qtest_readq(qts, LOCAL + other), ==, 1);
        qtest_writeq(qts, GLOBAL + release[1 - i], 0);
        qtest_writeq(qts, LOCAL + release[i], 0);
        g_assert_cmpuint(log_count("unsupported"), ==, 0);
    }
    /* Other values, reads of the release side and writes to the take side. */
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x101d0188), ==, 0);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x101d0180, 8, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x101d0180, 8, 2), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x101d0180, 8, 0), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x101d0188, 8, 0), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x101d0208, 8, 1), ==, TX_ERROR);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x101d0188), ==, 1);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x101d0188), ==, 0);
    qtest_quit(qts);
}

/* The clock control the PROM writes gives 20 ticks a microsecond. */
static void test_rtc(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC_CTL), ==, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 0);
    /* The PROM's order: a source value, the counter to 0, then the start. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 1ULL << 32);
    qtest_writeq(qts, LOCAL + RTC, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 0);
    qtest_writeq(qts, LOCAL + RTC_CTL, RTC_CTL_PROM);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC_CTL), ==, RTC_CTL_PROM);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 20000);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + RTC), ==, 20000);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 40000);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    qtest_quit(qts);
}

/* The counter is writable, and a control write does not move it. */
static void test_rtc_write_and_control(void)
{
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + RTC, 1000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 1000);
    qtest_writeq(qts, LOCAL + RTC_CTL, RTC_CTL_PROM);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 1020);
    /* A 10 ns tick (count 0), from the count already reached. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 1);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 1020);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 1120);
    /* A 10.24 us tick, count bits 13:4 at their top. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x3ff1);
    qtest_clock_step(qts, 10240);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 1121);
    /* Clearing the enable bit stops it where it is. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x3ff0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 1121);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC_CTL), ==, 0);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 0);
    qtest_quit(qts);
}

/* A counter write while the clock runs sets the count and keeps it running. */
static void test_rtc_write_while_running(void)
{
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + RTC_CTL, RTC_CTL_PROM);
    qtest_clock_step(qts, 1000000);
    qtest_writeq(qts, LOCAL + RTC, 5000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 5000);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, 25000);
    qtest_quit(qts);
}

/* A 16-bit store to a port is accepted and traced; nothing else is. */
static void test_progress_ports(void)
{
    QTestState *qts = start("");

    for (unsigned n = 0; n < 4; n++) {
        uint64_t port = 0xf0000000ULL + 0x10000 * n;
        g_autofree char *line = g_strdup_printf(
            "sgi-shub2: progress at 0x%" PRIx64 " value 0x%x", port, 0x30 + n);

        g_assert_cmpuint(probe(qts, true, (n & 1 ? GLOBAL : LOCAL) + port, 2,
                               0x30 + n), ==, TX_OK);
        g_assert_cmpuint(log_count(line), ==, 1);
        for (unsigned size = 1; size <= 8; size *= 2) {
            g_assert_cmpuint(probe(qts, false, LOCAL + port, size, 0), ==,
                             TX_ERROR);
            if (size != 2) {
                g_assert_cmpuint(probe(qts, true, LOCAL + port, size, 0x40),
                                 ==, TX_ERROR);
            }
        }
        g_assert_cmpuint(log_count("progress at"), ==, n + 1);
    }
    g_assert_cmpuint(log_count("progress stores are 16 bits wide"), ==, 4 * 3);
    g_assert_cmpuint(log_count("unsupported read at 0xf0020000 size 2"), ==, 1);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0xf0040000ULL, 2, 1), ==,
                     TX_ERROR);
    qtest_quit(qts);
}

/* The per-slice progress copy reads 0 and takes no write. */
static void test_progress_copy(void)
{
    QTestState *qts = start("");

    for (unsigned n = 0; n < 4; n++) {
        uint64_t copy = 0x10030000ULL + 0x80 * n;

        assert_reads(qts, copy, 0);
        g_assert_cmpuint(probe(qts, true, LOCAL + copy, 8, 0x35), ==, TX_ERROR);
        g_assert_cmpuint(probe(qts, true, GLOBAL + copy, 8, 0x35), ==,
                         TX_ERROR);
        assert_reads(qts, copy, 0);
    }
    g_assert_cmpuint(log_count("register is read-only"), ==, 8);
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x10030200, 8, 0), ==,
                     TX_DECODE_ERROR);
    qtest_quit(qts);
}

/* A self-test run ends at once and passes: go and reset clear, idle is set. */
static void test_mmrbist(void)
{
    QTestState *qts = start("");

    assert_reads(qts, 0x20088, 1ULL << 42);
    qtest_writeq(qts, LOCAL + 0x20088, (1ULL << 44) | (3ULL << 40) | 0x1234);
    assert_reads(qts, 0x20088, (1ULL << 42) | 0x1234);
    qtest_quit(qts);
}

/* A store of 1 to the hard reset register resets the machine, flash kept. */
static void test_hard_reset(void)
{
    const uint64_t word = LOCAL + 0xff000000ULL + 0x20;
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + 0x101d0100, 0xabcd);
    qtest_writeb(qts, LOCAL + 0xf0040000, 1);
    qtest_writew(qts, word, 0x5a5a);
    g_assert_cmpuint(probe(qts, false, LOCAL + HARD_RESET, 8, 0), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + HARD_RESET, 4, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + HARD_RESET, 8, 3), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, GLOBAL + HARD_RESET, 8, 1ULL << 63), ==,
                     TX_ERROR);
    g_assert_cmpuint(log_count("bits 63:1 are reserved"), ==, 2);
    /* Bit 0 clear is no reset. */
    g_assert_cmpuint(probe(qts, true, LOCAL + HARD_RESET, 8, 0), ==, TX_OK);
    qtest_qmp_assert_success(qts, "{'execute': 'query-status'}");
    qtest_qmp_assert_success(qts, "{'execute': 'query-status'}");
    assert_reads(qts, 0x101d0100, 0xabcd);

    /* The global window reaches the same register. */
    g_assert_cmpuint(probe(qts, true, GLOBAL + HARD_RESET, 8, 1), ==, TX_OK);
    qtest_qmp_eventwait(qts, "RESET");
    assert_reads(qts, 0x101d0100, 0);
    g_assert_cmphex(qtest_readw(qts, word), ==, 0x5a5a);
    qtest_writeq(qts, LOCAL + HARD_RESET, 1);
    qtest_qmp_eventwait(qts, "RESET");
    qtest_quit(qts);
}

/* 16 MiB in both windows, erased, written only while the FPGA allows it. */
static void test_flash(void)
{
    QTestState *qts = start("");
    uint64_t word = 0xff000000ULL + 0x1000;

    g_assert_cmpuint(qtest_readb(qts, LOCAL + 0xf0040008), ==, 0);
    g_assert_cmpuint(probe(qts, true, LOCAL + 0xf0040008, 1, 1), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + 0xf0040000, 8, 0), ==, TX_ERROR);
    g_assert_cmphex(qtest_readq(qts, LOCAL + word), ==, ~0ULL);
    g_assert_cmpuint(probe(qts, true, LOCAL + word, 2, 0x1234), ==, TX_ERROR);
    g_assert_cmpuint(log_count("not write-enabled"), ==, 1);
    qtest_writeb(qts, LOCAL + 0xf0040000, 1);
    g_assert_cmpuint(qtest_readb(qts, GLOBAL + 0xf0040000), ==, 1);
    qtest_writew(qts, LOCAL + word, 0x1234);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + word), ==, 0xffffffffffff1234ULL);
    /* A reset drops the enable and keeps the array. */
    qtest_system_reset(qts);
    g_assert_cmpuint(probe(qts, true, LOCAL + word, 2, 0), ==, TX_ERROR);
    g_assert_cmphex(qtest_readw(qts, LOCAL + word), ==, 0x1234);
    qtest_quit(qts);
}

/* The PROM's variables are the first 4 MiB of the flash, held in a file. */
#define FLASH_FILE_SIZE (4 * MiB)
#define FLASH_FILE_WORD 0x1000

static char *flash_file(const char *name, uint8_t fill)
{
    g_autofree uint8_t *data = g_malloc(FLASH_FILE_SIZE);
    char *path = g_build_filename(tmp_dir, name, NULL);

    memset(data, fill, FLASH_FILE_SIZE);
    g_assert_true(g_file_set_contents(path, (char *)data, FLASH_FILE_SIZE,
                                      NULL));
    return path;
}

static QTestState *flash_start(const char *path, bool incoming)
{
    g_autofree char *extra = g_strdup_printf(
        "-S %s -drive if=pflash,format=raw,file=%s",
        incoming ? "-incoming defer" : "", path);

    return start_full("migratable=on", 1, extra);
}

static void flash_program(QTestState *qts)
{
    qtest_writeb(qts, LOCAL + 0xf0040000, 1);
    qtest_writew(qts, LOCAL + 0xff000000ULL + FLASH_FILE_WORD, 0x1234);
}

/* -drive if=pflash fills the flash's first 4 MiB, and a program is kept. */
static void test_flash_drive(void)
{
    g_autofree char *path = flash_file("flash-drive.raw", 0x5a);
    g_autofree char *after = NULL;
    QTestState *qts = flash_start(path, false);

    g_assert_cmphex(qtest_readq(qts, LOCAL + 0xff000000ULL), ==,
                    0x5a5a5a5a5a5a5a5aULL);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0xff000000ULL + FLASH_FILE_SIZE),
                    ==, ~0ULL);
    flash_program(qts);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &after, NULL, NULL));
    g_assert_cmphex(lduw_le_p(after + FLASH_FILE_WORD), ==, 0x1234);
    g_assert_cmphex(after[0], ==, 0x5a);
    g_unlink(path);
}

/* The flash array migrates; the destination's inactive file is not written. */
static void test_flash_drive_migration(void)
{
    g_autofree char *from_path = flash_file("flash-from.raw", 0x11);
    g_autofree char *to_path = flash_file("flash-to.raw", 0x22);
    g_autofree char *uri = g_strdup_printf("unix:%s/flash-migration.sock",
                                           tmp_dir);
    g_autofree char *after = NULL;
    QTestState *from = flash_start(from_path, false);
    QTestState *to = flash_start(to_path, true);

    flash_program(from);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute': 'migrate', 'arguments': {'uri': %s}}", uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readw(to, LOCAL + 0xff000000ULL + FLASH_FILE_WORD),
                    ==, 0x1234);
    g_assert_cmphex(qtest_readb(to, LOCAL + 0xff000000ULL), ==, 0x11);
    qtest_quit(from);
    qtest_quit(to);
    g_assert_true(g_file_get_contents(to_path, &after, NULL, NULL));
    g_assert_cmphex(after[FLASH_FILE_WORD], ==, 0x22);
    g_unlink(from_path);
    g_unlink(to_path);
}

/* An event alias reads its event word; what clears it is traced. */
static void test_event_clear(void)
{
    static const uint64_t clear[] = { 0x10010008, 0x10010088 };
    QTestState *qts = start("");

    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *line = g_strdup_printf(
            "sgi-shub2: event clear at 0x%" PRIx64 " value 0x180000000",
            clear[i]);

        g_assert_cmpuint(probe(qts, true, LOCAL + clear[i], 8, 0x180000000ULL),
                         ==, TX_OK);
        g_assert_cmpuint(log_count(line), ==, 1);
        assert_reads(qts, clear[i], 0);
        g_assert_cmpuint(probe(qts, false, GLOBAL + clear[i], 4, 0), ==,
                         TX_ERROR);
        g_assert_cmpuint(probe(qts, true, LOCAL + clear[i], 4, 1), ==,
                         TX_ERROR);
    }
    g_assert_cmpuint(log_count("event clear at"), ==, 2);
    /* A one sets an event; one written to the alias clears it. */
    qtest_writeq(qts, LOCAL + 0x10010000, 0x30);
    assert_reads(qts, 0x10010008, 0x30);
    qtest_writeq(qts, LOCAL + 0x10010008, 0x10);
    assert_reads(qts, 0x10010000, 0x20);
    /* No event overflows: that word reads 0 and takes no write. */
    g_assert_cmpuint(probe(qts, true, LOCAL + 0x10010080, 8, 1), ==, TX_ERROR);
    assert_reads(qts, 0x10010080, 0);
    for (unsigned i = 0; i < 2; i++) {
        uint64_t word = 0x10010000ULL + 0x80 * i;

        g_assert_cmpuint(probe(qts, false, GLOBAL + word, 4, 0), ==, TX_ERROR);
    }
    g_assert_cmpuint(probe(qts, false, LOCAL + 0x10010100, 8, 0), ==,
                     TX_DECODE_ERROR);
    qtest_quit(qts);
}

/* A machine whose L1 link is a unix socket this test serves and accepts on. */
typedef struct L1 {
    QTestState *qts;
    int listen_fd, fd;
    char *path;
} L1;

static void l1_start(L1 *l1)
{
    g_autofree char *extra = NULL;

    l1->path = g_strdup_printf("%s/l1-%u.sock", tmp_dir, unimp_serial);
    l1->listen_fd = qtest_socket_server(l1->path);
    extra = g_strdup_printf("-chardev socket,id=l1,path=%s", l1->path);
    l1->qts = start_full("l1-chardev=l1,slice-cpus=0-", 1, extra);
    l1->fd = accept(l1->listen_fd, NULL, NULL);
    g_assert_cmpint(l1->fd, >=, 0);
}

static void l1_stop(L1 *l1)
{
    qtest_quit(l1->qts);
    close(l1->fd);
    close(l1->listen_fd);
    unlink(l1->path);
    g_free(l1->path);
}

/* Bytes the device sent, or fewer when none arrive within @ms. */
static unsigned l1_read(L1 *l1, uint8_t *buf, unsigned n, int ms)
{
    unsigned got = 0;

    while (got < n) {
        GPollFD pfd = { .fd = l1->fd, .events = G_IO_IN };
        ssize_t r;

        if (g_poll(&pfd, 1, ms) <= 0) {
            break;
        }
        r = read(l1->fd, buf + got, n - got);
        g_assert_cmpint(r, >, 0);
        got += r;
    }
    return got;
}

static void l1_send(L1 *l1, const uint8_t *buf, unsigned n)
{
    g_assert_cmpint(write(l1->fd, buf, n), ==, n);
}

/* The reply bytes reach the device from the main loop: poll the status. */
static bool l1_wait_word(QTestState *qts)
{
    for (unsigned i = 0; i < 500; i++) {
        if (qtest_readq(qts, LOCAL + L1_RX_STATUS) & 1) {
            return true;
        }
        g_usleep(10000);
    }
    return false;
}

static uint64_t l1_take(QTestState *qts)
{
    uint64_t word;

    g_assert_true(l1_wait_word(qts));
    word = qtest_readq(qts, LOCAL + L1_RX_DATA);
    qtest_writeq(qts, LOCAL + L1_RX_STATUS, 0);
    return word;
}

/* A word goes out as its eight bytes, first byte from bits 7:0. */
static void test_l1_transmit_word(void)
{
    static const uint8_t first[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static const uint8_t second[] = {
        0x7e, 0xaa, 0x7d, 0x20, 0, 0xff, 0x7e, 9
    };
    uint8_t got[16];
    L1 l1;

    l1_start(&l1);
    qtest_writeq(l1.qts, LOCAL + L1_TX_DATA, 0x0807060504030201ULL);
    g_assert_cmpuint(l1_read(&l1, got, 8, 5000), ==, 8);
    g_assert_cmpmem(got, 8, first, 8);
    /* The other window reaches the same row; the bytes are not altered. */
    qtest_writeq(l1.qts, GLOBAL + L1_TX_DATA, ldq_le_p(second));
    g_assert_cmpuint(l1_read(&l1, got, 8, 5000), ==, 8);
    g_assert_cmpmem(got, 8, second, 8);
    /* Nothing else is sent, and the word is not readable back. */
    g_assert_cmpuint(l1_read(&l1, got, 1, 100), ==, 0);
    g_assert_cmpuint(probe(l1.qts, false, LOCAL + L1_TX_DATA, 8, 0), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(l1.qts, true, LOCAL + L1_TX_DATA, 4, 1), ==,
                     TX_ERROR);
    l1_stop(&l1);
}

/* Reply bytes come out eight to a word, first byte in bits 7:0. */
static void test_l1_receive_words(void)
{
    uint8_t reply[16];
    L1 l1;

    for (unsigned i = 0; i < sizeof(reply); i++) {
        reply[i] = 0x10 + i;
    }
    l1_start(&l1);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    l1_send(&l1, reply, sizeof(reply));
    g_assert_true(l1_wait_word(l1.qts));
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_DATA), ==,
                    0x1716151413121110ULL);
    /* The word stays until it is released, in either window. */
    g_assert_cmphex(qtest_readq(l1.qts, GLOBAL + L1_RX_DATA), ==,
                    0x1716151413121110ULL);
    g_assert_cmphex(qtest_readq(l1.qts, GLOBAL + L1_RX_STATUS), ==, 1);
    qtest_writeq(l1.qts, LOCAL + L1_RX_STATUS, 0);
    /* The second word is next, and releasing it leaves none waiting. */
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 1);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_DATA), ==,
                    0x1f1e1d1c1b1a1918ULL);
    qtest_writeq(l1.qts, LOCAL + L1_RX_STATUS, 0);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    g_assert_cmpuint(probe(l1.qts, false, LOCAL + L1_RX_DATA, 8, 0), ==,
                     TX_ERROR);
    l1_stop(&l1);
}

#define EVENT_L1_TO_ASIC (1ULL << 32)
#define EVENT_ASIC_TO_L1 (1ULL << 31)
#define LOCAL_INT_CONFIG(n) (LOCAL + 0x10000480ULL + 0x100 * (n))
#define LOCAL_INT_ENABLE(n) (LOCAL + 0x10000500ULL + 0x100 * (n))

/*
 * A word from the L1 latches event bit 32 and interrupts through each local
 * interrupt whose enable has bit 17; a pending event does not interrupt again.
 */
static void test_l1_receive_interrupt(void)
{
    static const uint8_t reply[24] = { 1 };
    uint8_t one = 1;
    L1 l1;

    l1_start(&l1);
    /* Interrupt 3 is mapped to another event only, 4 and 9 to this one. */
    qtest_writeq(l1.qts, LOCAL_INT_CONFIG(3), 0x43ULL << 52);
    qtest_writeq(l1.qts, LOCAL_INT_ENABLE(3), 1 << 16);
    l1_send(&l1, &one, 1);
    l1_take(l1.qts);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 0);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + 0x10010000), ==,
                    EVENT_L1_TO_ASIC);
    qtest_writeq(l1.qts, LOCAL_INT_CONFIG(4), 0x44ULL << 52);
    qtest_writeq(l1.qts, LOCAL_INT_ENABLE(4), 1 << 17);
    /* The event is still pending, so the next word sends nothing. */
    l1_send(&l1, &one, 1);
    l1_take(l1.qts);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 0);
    qtest_writeq(l1.qts, LOCAL + 0x10010008, EVENT_L1_TO_ASIC);
    l1_send(&l1, &one, 1);
    l1_take(l1.qts);
    wait_vector(l1.qts, 0, 0x44);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 1ULL << 4);
    /* A word that waited behind another is an arrival when it is presented. */
    qtest_writeq(l1.qts, LOCAL_INT_CONFIG(9), 0x49ULL << 52);
    l1_send(&l1, reply, sizeof(reply));
    g_assert_true(l1_wait_word(l1.qts));
    qtest_writeq(l1.qts, LOCAL_INT_ENABLE(9), 1 << 17);
    qtest_writeq(l1.qts, LOCAL + 0x10010008, EVENT_L1_TO_ASIC);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 1ULL << 4);
    l1_take(l1.qts);
    wait_vector(l1.qts, 0, 0x49);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 1ULL << 4 | 1ULL << 9);
    l1_stop(&l1);
}

/*
 * A word sent latches event bit 31 and interrupts through each local
 * interrupt whose enable has bit 16, once per clear-to-set change.
 */
static void test_l1_transmit_interrupt(void)
{
    uint8_t got[8];
    L1 l1;

    l1_start(&l1);
    qtest_writeq(l1.qts, LOCAL_INT_CONFIG(5), 0x45ULL << 52);
    /* The enable is clear: the event sets and nothing is sent. */
    qtest_writeq(l1.qts, LOCAL + L1_TX_DATA, 1);
    g_assert_cmpuint(l1_read(&l1, got, 8, 5000), ==, 8);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + 0x10010000), ==,
                    EVENT_ASIC_TO_L1);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 0);
    /* The event is still set, so the next word sends nothing either. */
    qtest_writeq(l1.qts, LOCAL_INT_ENABLE(5), 1 << 16);
    qtest_writeq(l1.qts, LOCAL + L1_TX_DATA, 2);
    g_assert_cmpuint(l1_read(&l1, got, 8, 5000), ==, 8);
    g_assert_cmphex(irr_of(l1.qts, 0, 1), ==, 0);
    /* A 1 written to the alias clears the event; the next word is a change. */
    qtest_writeq(l1.qts, LOCAL + 0x10010008, EVENT_ASIC_TO_L1);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + 0x10010000), ==, 0);
    qtest_writeq(l1.qts, LOCAL + L1_TX_DATA, 3);
    g_assert_cmpuint(l1_read(&l1, got, 8, 5000), ==, 8);
    wait_vector(l1.qts, 0, 0x45);
    l1_stop(&l1);
}

/* A reply that stops short of a word is padded with the frame flag. */
static void test_l1_partial_word(void)
{
    static const uint8_t reply[] = { 1, 2, 3, 4, 5 };
    L1 l1;

    l1_start(&l1);
    l1_send(&l1, reply, sizeof(reply));
    g_assert_cmphex(l1_take(l1.qts), ==, 0x7e7e7e0504030201ULL);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    l1_stop(&l1);
}

/* A word is read only while one waits; writes to the status are the release. */
static void test_l1_status_rules(void)
{
    static const uint8_t reply[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    L1 l1;

    l1_start(&l1);
    /* Nothing waits: reading the word is refused, releasing is accepted. */
    g_assert_cmpuint(probe(l1.qts, false, LOCAL + L1_RX_DATA, 8, 0), ==,
                     TX_ERROR);
    g_assert_cmpuint(log_count("no L1 reply word is waiting"), ==, 1);
    g_assert_cmpuint(probe(l1.qts, true, LOCAL + L1_RX_STATUS, 8, 0), ==,
                     TX_OK);
    g_assert_cmpuint(log_count("unsupported"), ==, 1);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    /* Any other write is refused and does not release a waiting word. */
    l1_send(&l1, reply, sizeof(reply));
    g_assert_true(l1_wait_word(l1.qts));
    g_assert_cmpuint(probe(l1.qts, true, LOCAL + L1_RX_STATUS, 8, 1), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(l1.qts, true, GLOBAL + L1_RX_STATUS, 4, 0), ==,
                     TX_ERROR);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 1);
    g_assert_cmpuint(probe(l1.qts, true, LOCAL + L1_RX_DATA, 8, 1), ==,
                     TX_ERROR);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_DATA), ==,
                    0x0807060504030201ULL);
    l1_stop(&l1);
}

/* A word goes out at once, so the transmit status never reads busy. */
static void test_l1_transmit_status(void)
{
    L1 l1;

    l1_start(&l1);
    g_assert_cmpuint(probe(l1.qts, false, LOCAL + L1_TX_STATUS, 8, 0), ==,
                     TX_OK);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_TX_STATUS), ==, 0);
    qtest_writeq(l1.qts, LOCAL + L1_TX_DATA, 0x7e7e7e7e7e7e7e7eULL);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_TX_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(l1.qts, GLOBAL + L1_TX_STATUS), ==, 0);
    g_assert_cmpuint(probe(l1.qts, true, LOCAL + L1_TX_STATUS, 8, 0), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(l1.qts, true, GLOBAL + L1_TX_STATUS, 8, 1), ==,
                     TX_ERROR);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_TX_STATUS), ==, 0);
    l1_stop(&l1);
}

#define PTC(rid)    (LOCAL + 0x70000000ULL + ((uint64_t)(rid) << 4))
#define PTC_START   (1ULL << 63)

/*
 * A purge is one 8-byte store with START set, the region id in its address.
 * What it does to a processor's translations is the CPU hook's, tested on
 * SHub 1.
 */
static void test_purge_store(void)
{
    QTestState *qts = start("slice-cpus=0-");

    g_assert_cmpuint(probe(qts, true, PTC(0x18b), 8, PTC_START | 0x5000 |
                           14 << 2 | 1), ==, TX_OK);
    g_assert_cmpuint(probe(qts, true, PTC(0xffffff), 8, PTC_START | 14 << 2),
                     ==, TX_OK);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    g_assert_cmpuint(probe(qts, true, PTC(1), 8, 14 << 2), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, PTC(1), 4, 14 << 2), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, PTC(1) + 8, 8, PTC_START), ==, TX_ERROR);
    qtest_quit(qts);
    qts = start("slice-cpus=--");
    g_assert_cmpuint(probe(qts, true, PTC(1), 8, PTC_START | 14 << 2), ==,
                     TX_OK);
    g_assert_cmpuint(log_count("purge reaches no processor"), ==, 1);
    qtest_quit(qts);
}

/* Reading is accepted, bit 39 is clear and a write is refused. */
static void test_l1_rack_slot_word(void)
{
    QTestState *qts = start("");

    for (unsigned w = 0; w < 2; w++) {
        uint64_t base = w ? GLOBAL : LOCAL;

        g_assert_cmpuint(probe(qts, false, base + RACK_SLOT, 8, 0), ==, TX_OK);
        g_assert_cmphex(qtest_readq(qts, base + RACK_SLOT), ==, 0);
        g_assert_cmpuint(probe(qts, true, base + RACK_SLOT, 8, 1ULL << 39), ==,
                         TX_ERROR);
        g_assert_cmphex(qtest_readq(qts, base + RACK_SLOT) >> 39 & 1, ==, 0);
    }
    g_assert_cmpuint(log_count("register is read-only"), ==, 2);
    qtest_quit(qts);
}

/* Offsets beside the L1 rows are not registers. */
static void test_l1_neighbours_refused(void)
{
    static const uint64_t beside[] = {
        0x10037f80, 0x10038008, 0x10038088, 0x10038108, 0x10038188,
        0x10038208, 0x10038280,
    };
    QTestState *qts = start("");

    for (unsigned i = 0; i < ARRAY_SIZE(beside); i++) {
        g_assert_cmpuint(probe(qts, false, LOCAL + beside[i], 8, 0), ==,
                         TX_DECODE_ERROR);
        g_assert_cmpuint(probe(qts, true, GLOBAL + beside[i], 8, 0), ==,
                         TX_DECODE_ERROR);
    }
    qtest_quit(qts);
}

/* With no L1 a word is dropped, logged once, and no reply ever waits. */
static void test_l1_absent(void)
{
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + L1_TX_DATA, 0x0807060504030201ULL);
    qtest_writeq(qts, GLOBAL + L1_TX_DATA, 0x0807060504030201ULL);
    g_assert_cmpuint(log_count("L1 transmit word dropped"), ==, 1);
    g_assert_cmphex(qtest_readq(qts, LOCAL + L1_RX_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(qts, LOCAL + L1_TX_STATUS), ==, 0);
    g_assert_cmpuint(probe(qts, false, LOCAL + L1_RX_DATA, 8, 0), ==, TX_ERROR);
    g_assert_cmpuint(probe(qts, true, LOCAL + L1_RX_STATUS, 8, 0), ==, TX_OK);
    qtest_quit(qts);
}

/* Reset drops the word the firmware was looking at and the bytes behind it. */
static void test_l1_reset(void)
{
    uint8_t reply[20], fresh[8];
    L1 l1;

    for (unsigned i = 0; i < sizeof(reply); i++) {
        reply[i] = 0x30 + i;
    }
    for (unsigned i = 0; i < sizeof(fresh); i++) {
        fresh[i] = 0xa0 + i;
    }
    l1_start(&l1);
    l1_send(&l1, reply, sizeof(reply));
    g_assert_true(l1_wait_word(l1.qts));
    qtest_system_reset(l1.qts);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    g_assert_cmpuint(probe(l1.qts, false, LOCAL + L1_RX_DATA, 8, 0), ==,
                     TX_ERROR);
    /* The queued bytes went with it: the next word is the new reply. */
    l1_send(&l1, fresh, sizeof(fresh));
    g_assert_cmphex(l1_take(l1.qts), ==, 0xa7a6a5a4a3a2a1a0ULL);
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    l1_stop(&l1);
}

/* More reply than the queue holds waits in the link and arrives in order. */
static void test_l1_long_reply(void)
{
    uint8_t reply[1200];
    L1 l1;

    for (unsigned i = 0; i < sizeof(reply); i++) {
        reply[i] = i * 7 + i / 256;
    }
    l1_start(&l1);
    l1_send(&l1, reply, sizeof(reply));
    for (unsigned w = 0; w < sizeof(reply) / 8; w++) {
        g_assert_cmphex(l1_take(l1.qts), ==, ldq_le_p(reply + 8 * w));
    }
    g_assert_cmphex(qtest_readq(l1.qts, LOCAL + L1_RX_STATUS), ==, 0);
    l1_stop(&l1);
}

/*
 * A machine the device refuses to realize exits with its message. One that
 * starts never exits, so a missing refusal is killed and fails the check.
 */
static void check_start_fails(const char *args, const char *message)
{
    g_autofree char *machine = g_strdup_printf("x-shub2-test,%s", args);
    const char *argv[] = {
        qtest_qemu_binary(NULL), "-M", machine, "-display", "none", "-S",
        "-accel", "qtest", "-qtest", "null",
        "-run-with", "exit-with-parent=on", NULL
    };
    g_autofree char *error_output = NULL;
    GPid pid;
    int err_fd, status = 0;
    bool exited = false;
    GIOChannel *err;

    g_assert_true(g_spawn_async_with_pipes(NULL, (char **)argv, NULL,
                                           G_SPAWN_DO_NOT_REAP_CHILD, NULL,
                                           NULL, &pid, NULL, NULL, &err_fd,
                                           NULL));
    for (unsigned i = 0; i < 200 && !exited; i++) {
        exited = waitpid(pid, &status, WNOHANG) == pid;
        if (!exited) {
            g_usleep(100000);
        }
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    err = g_io_channel_unix_new(err_fd);
    g_io_channel_set_close_on_unref(err, true);
    g_io_channel_read_to_end(err, &error_output, NULL, NULL);
    g_io_channel_unref(err);
    g_assert_true(exited);
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output, message));
    g_spawn_close_pid(pid);
}

static void test_realize_refusals(void)
{
    check_start_fails("address-mode=5", "address-mode 5 is above 4");
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-shub2-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-shub2/address-mode", test_address_mode);
    qtest_add_func("/sgi-shub2/chip-word", test_chip_word);
    qtest_add_func("/sgi-shub2/processor-type", test_processor_type);
    qtest_add_func("/sgi-shub2/node-word/moves-the-global-window",
                   test_nasid_moves_the_global_window);
    qtest_add_func("/sgi-shub2/node-word/writable-bits",
                   test_node_word_writable_bits);
    qtest_add_func("/sgi-shub2/node-word/width-and-reset",
                   test_node_word_width_and_reset);
    qtest_add_func("/sgi-shub2/slice-presence", test_slice_presence);
    qtest_add_func("/sgi-shub2/refusals", test_refusals);
    qtest_add_func("/sgi-shub2/rows-in-both-windows",
                   test_rows_in_both_windows);
    qtest_add_func("/sgi-shub2/realize-refusals", test_realize_refusals);
    qtest_add_func("/sgi-shub2/local/storage-rows", test_storage_rows);
    qtest_add_func("/sgi-shub2/local/port-word-read-modify-write",
                   test_port_word_read_modify_write);
    qtest_add_func("/sgi-shub2/local/storage-width", test_storage_width);
    qtest_add_func("/sgi-shub2/local/named-words", test_named_words);
    qtest_add_func("/sgi-shub2/local/error-aliases", test_error_aliases);
    qtest_add_func("/sgi-shub2/local/mmrbist", test_mmrbist);
    qtest_add_func("/sgi-shub2/local/hard-reset", test_hard_reset);
    qtest_add_func("/sgi-shub2/local/flash", test_flash);
    qtest_add_func("/sgi-shub2/local/flash-drive", test_flash_drive);
    qtest_add_func("/sgi-shub2/local/flash-drive-migration",
                   test_flash_drive_migration);
    qtest_add_func("/sgi-shub2/local/routing-tables", test_routing_tables);
    qtest_add_func("/sgi-shub2/local/fsb-power-on-config",
                   test_fsb_power_on_config);
    qtest_add_func("/sgi-shub2/local/unlisted-offsets", test_unlisted_offsets);
    qtest_add_func("/sgi-shub2/local/election", test_election);
    qtest_add_func("/sgi-shub2/local/locks", test_locks);
    qtest_add_func("/sgi-shub2/local/rtc", test_rtc);
    qtest_add_func("/sgi-shub2/local/rtc-write-and-control",
                   test_rtc_write_and_control);
    qtest_add_func("/sgi-shub2/local/rtc-write-while-running",
                   test_rtc_write_while_running);
    qtest_add_func("/sgi-shub2/local/progress-ports", test_progress_ports);
    qtest_add_func("/sgi-shub2/local/progress-copy", test_progress_copy);
    qtest_add_func("/sgi-shub2/local/event-clear", test_event_clear);
    qtest_add_func("/sgi-shub2/local/unlinked-flow-words",
                   test_unlinked_flow_words);
    qtest_add_func("/sgi-shub2/local/purge-store", test_purge_store);
    qtest_add_func("/sgi-shub2/l1/transmit-word", test_l1_transmit_word);
    qtest_add_func("/sgi-shub2/l1/receive-words", test_l1_receive_words);
    qtest_add_func("/sgi-shub2/l1/transmit-interrupt",
                   test_l1_transmit_interrupt);
    qtest_add_func("/sgi-shub2/l1/receive-interrupt",
                   test_l1_receive_interrupt);
    qtest_add_func("/sgi-shub2/l1/partial-word", test_l1_partial_word);
    qtest_add_func("/sgi-shub2/l1/status-rules", test_l1_status_rules);
    qtest_add_func("/sgi-shub2/l1/transmit-status", test_l1_transmit_status);
    qtest_add_func("/sgi-shub2/l1/rack-slot-word", test_l1_rack_slot_word);
    qtest_add_func("/sgi-shub2/l1/neighbours", test_l1_neighbours_refused);
    qtest_add_func("/sgi-shub2/l1/absent", test_l1_absent);
    qtest_add_func("/sgi-shub2/l1/reset", test_l1_reset);
    qtest_add_func("/sgi-shub2/l1/long-reply", test_l1_long_reply);
    ret = g_test_run();
    for (unsigned i = 0; i < unimp_serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
