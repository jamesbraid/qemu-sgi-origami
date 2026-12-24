/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The TIOCA on a fixture with RAM as dma-memory and PCI test cards: registers,
 * windows, configuration cycles, the GART, interrupt stores and migration.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"

#define BASE            0x100000000ULL
#define CA_ID           0x000
#define CA_CONTROL1     0x008
#define CA_CONTROL2     0x010
#define CA_STATUS1      0x018
#define CA_STATUS2      0x020
#define CA_GART_APERATURE 0x028
#define CA_INTA_DEST    0x038
#define CA_INTB_DEST    0x040
#define CA_ERR_INT_DEST 0x048
#define CA_INT_STATUS   0x050
#define CA_INT_STATUS_ALIAS 0x058
#define CA_MULT_ERROR   0x060
#define CA_MULT_ERROR_ALIAS 0x068
#define CA_FIRST_ERROR  0x070
#define CA_INT_MASK     0x078
#define CA_CRM_PKTERR_TYPE_ALIAS 0x088
#define CA_CRM_CT_ERROR_DETAIL_1 0x090
#define CA_CRM_CT_ERROR_DETAIL_2 0x098
#define CA_PCIERR_TYPE  0x0b0
#define CA_PCIERR_ADDR  0x0b8
#define CA_CRM_TNUMTO   0x0a0
#define CA_GART_ERR     0x0a8
#define CA_AGP_DMA_ADDR_EXTN 0x0e8
#define CA_FORCE_INTA   0x0f0
#define CA_FORCE_INTB   0x0f8
#define REG_BLOCK       0x248
#define CA_GART_PTR_TABLE 0x200
#define CA_GART_TLB_ADDR 0x208
#define ARRAYS          0x20000
#define ARRAYS1         0x30000
#define CONFIG          (BASE + 0x1010000)
#define IO_WINDOW       (BASE + 0x3000000)
#define LEGACY_WINDOW   (BASE + 0x8000000)
#define MEM_WINDOW      (BASE + 0x40000000)

#define MEMTX_OK            0
#define MEMTX_ERROR         1
#define MEMTX_DECODE_ERROR  2

#define GART_VALID      (1ULL << 63)
#define FETCH_ERR       (1ULL << 4)
#define INT_BITS        0x3edff1ULL     /* the interrupt bits there are */
#define INTA            (1ULL << 17)
#define INTB            (1ULL << 18)
/* What a real Prism's TIOCA reads after a reset. */
#define CONTROL1_RESET  0x000005f000000a7fULL
#define CONTROL2_RESET  0x611fff0c00000000ULL
#define STATUS1_IDLE    0x406eULL       /* on corelet 2, both pins idle */
#define STATUS1_TLB     0xff0000ULL
#define STATUS2_IDLE    0x0388c08080808000ULL
#define TABLE           0x400000ULL     /* GART table, in RAM */
#define PAGES           0x600000ULL     /* pages entries point at */
/* The aperture words Linux writes for a 2 GiB aperture at 0x80000000. */
#define AP_16K          0x80200007ULL
#define AP_4K           0x80200005ULL
#define AP_1G_16K       0x80300007ULL
#define AP_BASE         0x80000000ULL
#define PCI_BAR0        0x100000
#define PCI_BAR1        0x200000
#define PCI_BAR2        0x1000
#define DMA_CARD        "/machine/peripheral/card"
#define REG_SEED        0x08
#define REG_INTERRUPT   0x10

static char *tmp_dir;
static char *log_path;
static unsigned log_serial;

static QTestState *start(const char *devices, const char *extra)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u.txt", tmp_dir, log_serial++);
    return qtest_initf("-machine x-tioca-test %s %s -d unimp,guest_errors "
                       "-D %s", devices ? devices : "", extra ? extra : "",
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

static uint64_t rd(QTestState *qts, uint64_t off)
{
    return qtest_readq(qts, BASE + off);
}

static void wr(QTestState *qts, uint64_t off, uint64_t value)
{
    qtest_writeq(qts, BASE + off, value);
}

static uint64_t ram_q(QTestState *qts, uint64_t addr)
{
    return qtest_readq(qts, addr);
}

static void ram_wq(QTestState *qts, uint64_t addr, uint64_t value)
{
    qtest_writeq(qts, addr, value);
}

static uint64_t qom_get_u64(QTestState *qts, const char *path,
                            const char *prop)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': %s}}", path, prop);
    uint64_t v;

    g_assert(qdict_haskey(reply, "return"));
    g_assert_true(qnum_get_try_uint(
        qobject_to(QNum, qdict_get(reply, "return")), &v));
    qobject_unref(reply);
    return v;
}

static void qom_set(QTestState *qts, const char *path, const char *prop,
                    uint64_t value)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': %s, 'property': %s, 'value': %" PRIu64
                             "}}", path, prop, value);
}

/* An access in the system address space: the transaction result. */
static unsigned probe_str(QTestState *qts, const char *spec)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine', 'property': 'probe', "
                             "'value': %s}}", spec);
    return qom_get_u64(qts, "/machine", "probe-result");
}

static unsigned probe_read(QTestState *qts, uint64_t addr, unsigned size,
                           uint64_t *data)
{
    g_autofree char *spec = g_strdup_printf("r,0x%" PRIx64 ",%u", addr, size);
    unsigned result = probe_str(qts, spec);

    if (data) {
        *data = qom_get_u64(qts, "/machine", "probe-data");
    }
    return result;
}

static unsigned probe_write(QTestState *qts, uint64_t addr, unsigned size,
                            uint64_t value)
{
    g_autofree char *spec = g_strdup_printf("w,0x%" PRIx64 ",%u,0x%" PRIx64,
                                            addr, size, value);

    return probe_str(qts, spec);
}

/* Card n is device n: its select bit is 16 + n, its BARs are n pages on. */
#define CARD_CONFIG(n)  (BASE + 0x1000000 + (0x10000ULL << (n)))

/* What a PROM does to the card: size and place its BARs, then enable it. */
static void place_card_n(QTestState *qts, unsigned n)
{
    uint64_t cfg = CARD_CONFIG(n);

    qtest_writel(qts, cfg + 0x10, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, cfg + 0x10), ==, 0xffffffc0);
    qtest_writel(qts, cfg + 0x10, PCI_BAR0 + n * 0x1000);
    qtest_writel(qts, cfg + 0x14, PCI_BAR1 + n * 0x1000);
    qtest_writel(qts, cfg + 0x18, PCI_BAR2 + n * 0x1000);
    qtest_writew(qts, cfg + 0x04, 7);
}

static void place_card(QTestState *qts)
{
    place_card_n(qts, 0);
}

#define CARD "-device sgi-bridge-dma-test,id=card,addr=0"

/* Read-modify-write, as the provider's setq and clrq helpers do. */
static uint64_t rmw(QTestState *qts, uint64_t off, uint64_t clear, uint64_t set)
{
    uint64_t v = (rd(qts, off) & ~clear) | set;

    wr(qts, off, v);
    return v;
}

static void test_id_word(void)
{
    QTestState *qts = start(NULL, NULL);
    uint64_t data = 1;

    g_assert_cmphex(rd(qts, CA_ID), ==, 0x0e020049);
    /* The PROM loads the word at 4 bytes: the same low half. */
    g_assert_cmpuint(probe_read(qts, BASE + CA_ID, 4, &data), ==, MEMTX_OK);
    g_assert_cmphex(data, ==, 0x0e020049);
    g_assert_cmphex((rd(qts, CA_ID) >> 12) & 0xffff, ==, 0xe020);
    g_assert_cmphex((rd(qts, CA_ID) >> 1) & 0x7ff, ==, 0x24);
    /* A store is dropped, not faulted: every offset in the block takes one. */
    g_assert_cmpuint(probe_write(qts, BASE + CA_ID, 8, 0), ==, MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_ID), ==, 0x0e020049);
    g_assert_cmpuint(log_count("read-only register 0x0 ignored"), ==, 1);
    qtest_quit(qts);
}

static uint64_t reset_value(uint64_t off)
{
    switch (off) {
    case CA_CONTROL1:
        return CONTROL1_RESET;
    case CA_CONTROL2:
        return CONTROL2_RESET;
    case CA_STATUS1:
        return STATUS1_IDLE;
    case CA_STATUS2:
        return STATUS2_IDLE;
    case CA_INT_MASK:
        return INT_BITS;
    default:
        return 0;
    }
}

/*
 * Every word of the 0x248-byte block, named or not, is storage but the ID, the
 * two status words, the two force words and the bits the mask lacks.
 */
static void test_register_storage_and_reset(void)
{
    QTestState *qts = start(NULL, NULL);

    for (uint64_t off = 8; off < REG_BLOCK; off += 8) {
        uint64_t pattern = 0x0123456789abcdefULL + off;

        /* The aliases read the register they clear. */
        if (off == CA_INT_STATUS_ALIAS || off == CA_MULT_ERROR_ALIAS) {
            continue;
        }
        g_assert_cmphex(rd(qts, off), ==, reset_value(off));
        wr(qts, off, pattern);
        if (off == CA_STATUS1 || off == CA_STATUS2 || off == CA_FORCE_INTA ||
            off == CA_FORCE_INTB) {
            pattern = reset_value(off);
        } else if (off == CA_INT_MASK) {
            pattern &= INT_BITS;
        }
        g_assert_cmphex(rd(qts, off), ==, pattern);
    }
    g_assert_cmpuint(log_count("read-only register"), ==, 2);
    qtest_system_reset(qts);
    for (uint64_t off = 8; off < REG_BLOCK; off += 8) {
        g_assert_cmphex(rd(qts, off), ==, reset_value(off));
    }
    g_assert_cmphex(rd(qts, CA_ID), ==, 0x0e020049);
    qtest_quit(qts);
}

/* The PROM's and Linux's changes end at the words a running Prism reads. */
static void test_a_running_prism_values(void)
{
    QTestState *qts = start(NULL, NULL);

    rmw(qts, CA_CONTROL1, 0x27f, 0);
    rmw(qts, CA_CONTROL2, 0x1fffULL << 40, 0x1ffULL << 40);
    wr(qts, CA_INT_MASK, 0xffffffffffdfc01eULL);
    rmw(qts, CA_CONTROL1, 0, 1ULL << 42);
    rmw(qts, CA_CONTROL2, 3ULL << 32, 2ULL << 32);
    rmw(qts, CA_CONTROL2, 3ULL << 34, 0);
    rmw(qts, CA_INT_MASK, FETCH_ERR, 0);
    /* Linux's interrupt set-up unmasks INTA and its second assertion. */
    rmw(qts, CA_INT_MASK, INTA | 1ULL << 19, 0);
    g_assert_cmphex(rd(qts, CA_CONTROL1), ==, 0x5f000000800ULL);
    g_assert_cmphex(rd(qts, CA_CONTROL2), ==, 0x6101ff0200000000ULL);
    g_assert_cmphex(rd(qts, CA_INT_MASK), ==, 0x14c000);
    qtest_quit(qts);
}

/* Unnamed and unlisted words in the block take a store and read it back. */
static void test_unlisted_offsets_are_accepted(void)
{
    static const unsigned offs[] = {
        0x88, 0xa0, 0xa8, 0xb0, 0xb8, 0xc0, 0xc8, 0xd0, 0x120, 0x1f8,
        0x210, 0x240,
    };
    QTestState *qts = start(NULL, NULL);

    for (unsigned i = 0; i < G_N_ELEMENTS(offs); i++) {
        g_assert_cmpuint(probe_write(qts, BASE + offs[i], 8, 0x55aa00 + i),
                         ==, MEMTX_OK);
        g_assert_cmphex(rd(qts, offs[i]), ==, 0x55aa00 + i);
    }
    /* 0xe8 has no known writer: plain storage. */
    wr(qts, CA_AGP_DMA_ADDR_EXTN, 0x123456789abcdefULL);
    g_assert_cmphex(rd(qts, CA_AGP_DMA_ADDR_EXTN), ==, 0x123456789abcdefULL);
    /* The attach stores of all ones to the alias-named word read back. */
    wr(qts, CA_CRM_PKTERR_TYPE_ALIAS, ~0ULL);
    g_assert_cmphex(rd(qts, CA_CRM_PKTERR_TYPE_ALIAS), ==, ~0ULL);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    qtest_quit(qts);
}

static void test_refusals_and_widths(void)
{
    QTestState *qts = start(NULL, NULL);
    uint64_t data;

    wr(qts, CA_INT_MASK, 0x1122334455667788ULL);
    /* The block ends at 0x248: the next word is not a register. */
    g_assert_cmpuint(probe_read(qts, BASE + REG_BLOCK, 8, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + REG_BLOCK, 8, 1), ==,
                     MEMTX_DECODE_ERROR);
    /* The graphics write buffer, the type 1 window and the rest. */
    g_assert_cmpuint(probe_read(qts, BASE + 0x10000, 8, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(probe_read(qts, BASE + 0x200000, 8, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(log_count("no register or window"), ==, 4);
    /* A register at the wrong width or alignment is refused, not read. */
    for (unsigned size = 1; size <= 4; size *= 2) {
        g_assert_cmpuint(probe_read(qts, BASE + CA_INT_MASK, size, &data), ==,
                         MEMTX_ERROR);
        g_assert_cmphex(data, ==, 0);
        g_assert_cmpuint(probe_write(qts, BASE + CA_INT_MASK, size, 0), ==,
                         MEMTX_ERROR);
    }
    g_assert_cmpuint(probe_read(qts, BASE + CA_INT_MASK + 4, 4, NULL), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(probe_read(qts, BASE + CA_INT_MASK + 4, 8, NULL), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + CA_INT_MASK + 4, 8, 0), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(log_count("registers take 8-byte accesses"), ==, 9);
    /* None of the refused stores changed it. */
    g_assert_cmphex(rd(qts, CA_INT_MASK), ==,
                    0x1122334455667788ULL & INT_BITS);
    qtest_quit(qts);
}

static void test_aliases_clear_their_register(void)
{
    QTestState *qts = start(NULL, NULL);

    wr(qts, CA_INT_STATUS, 0x3003f);
    wr(qts, CA_MULT_ERROR, 0x300ff);
    g_assert_cmphex(rd(qts, CA_INT_STATUS_ALIAS), ==, 0x3003f);
    wr(qts, CA_INT_STATUS_ALIAS, FETCH_ERR);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, 0x3002f);
    g_assert_cmphex(rd(qts, CA_MULT_ERROR), ==, 0x300ff);
    wr(qts, CA_MULT_ERROR_ALIAS, 0x300f0);
    g_assert_cmphex(rd(qts, CA_MULT_ERROR), ==, 0x0000f);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, 0x3002f);
    /* A write that clears nothing leaves it alone. */
    wr(qts, CA_INT_STATUS_ALIAS, 0);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, 0x3002f);
    /* The other alias-named word is plain storage. */
    wr(qts, CA_CRM_PKTERR_TYPE_ALIAS, 0xff);
    g_assert_cmphex(rd(qts, CA_CRM_PKTERR_TYPE_ALIAS), ==, 0xff);
    qtest_quit(qts);
}

struct store {
    uint64_t off;
    uint64_t value;
};

static void parse_trace(const char *path, struct store *out, unsigned max,
                        unsigned *count)
{
    g_autofree char *contents = NULL;
    g_auto(GStrv) lines = NULL;

    *count = 0;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    lines = g_strsplit(contents, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        const char *at = strstr(lines[i], "sgi_tioca_reg_write ");
        struct store st;

        if (at && sscanf(at, "sgi_tioca_reg_write offset 0x%" SCNx64
                         " value 0x%" SCNx64, &st.off, &st.value) == 2) {
            g_assert_cmpuint(*count, <, max);
            out[(*count)++] = st;
        }
    }
}

/* Linux's nine stores for a 2 GiB aperture, after the attach stores. */
static const struct store nine_stores[] = {
    { CA_CONTROL1, 0x40000000300ULL },
    { CA_CONTROL2, 0x0001ff0c00000000ULL },
    { CA_CONTROL2, 0x0001ff0e00000000ULL },
    { CA_CONTROL2, 0x0001ff0200000000ULL },
    { CA_INT_STATUS_ALIAS, FETCH_ERR },
    { CA_MULT_ERROR_ALIAS, FETCH_ERR },
    { CA_INT_MASK, 0x1ec000ULL },
    { CA_GART_APERATURE, AP_16K },
    { CA_GART_PTR_TABLE, TABLE | 1 },
};

/* The attach stores, then Linux's nine, traced in order. */
static void test_prom_then_linux_nine_stores(void)
{
    g_autofree char *trace = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    struct store seen[64], want[64];
    unsigned count, n = 0, nine;
    uint64_t v;

#define STORE(off, value) \
    do { \
        uint64_t val_ = (value); \
        wr(qts, off, val_); \
        want[n++] = (struct store){ off, val_ }; \
    } while (0)
    trace = g_strdup_printf("%s/trace-%u.txt", tmp_dir, log_serial);
    extra = g_strdup_printf("-trace enable=sgi_tioca_reg_write,file=%s",
                            trace);
    qts = start(NULL, extra);

    wr(qts, CA_ID, 0);          /* dropped, so not in the trace */
    /* State the firmware finds: fast write on, GART bits 35:32 all set. */
    STORE(CA_CONTROL1, 0x340);
    STORE(CA_CONTROL2, 0x1fffULL << 40 | 0xfULL << 32 | 0x3ffULL << 16);
    /* The attach stores: all ones, then zeros, 0x90 and 0x98 twice. */
    STORE(CA_INT_STATUS_ALIAS, ~0ULL);
    STORE(CA_MULT_ERROR_ALIAS, ~0ULL);
    STORE(CA_CRM_PKTERR_TYPE_ALIAS, ~0ULL);
    STORE(CA_FIRST_ERROR, 0);
    STORE(CA_CRM_CT_ERROR_DETAIL_1, 0);
    STORE(CA_CRM_CT_ERROR_DETAIL_2, 0);
    STORE(CA_CRM_CT_ERROR_DETAIL_1, 0);
    STORE(CA_CRM_CT_ERROR_DETAIL_2, 0);
    STORE(CA_CRM_TNUMTO, 0);
    STORE(CA_GART_ERR, 0);
    STORE(CA_PCIERR_TYPE, 0);
    STORE(CA_PCIERR_ADDR, 0);
    STORE(CA_CONTROL1, rd(qts, CA_CONTROL1) & ~0x7fULL);
    v = (rd(qts, CA_CONTROL2) & 0xffe000fffc00ffffULL) | (0x1ffULL << 40);
    STORE(CA_CONTROL2, v);
    STORE(CA_ERR_INT_DEST, 0x35ULL << 56 | 0x300000);
    STORE(CA_INT_MASK, 0xffffffffffdfc01eULL);
    nine = n;
    g_assert_cmphex(rd(qts, CA_CONTROL1), ==, 0x300);
    g_assert_cmphex(rd(qts, CA_CONTROL2), ==, 0x0001ff0f00000000ULL);

    /* The nine stores of tioca_gart_init. */
    STORE(CA_CONTROL1, rd(qts, CA_CONTROL1) | 1ULL << 42);
    STORE(CA_CONTROL2, rd(qts, CA_CONTROL2) & ~(3ULL << 32));
    STORE(CA_CONTROL2, rd(qts, CA_CONTROL2) | 2ULL << 32);
    STORE(CA_CONTROL2, rd(qts, CA_CONTROL2) & ~(3ULL << 34));
    STORE(CA_INT_STATUS_ALIAS, FETCH_ERR);
    STORE(CA_MULT_ERROR_ALIAS, FETCH_ERR);
    STORE(CA_INT_MASK, rd(qts, CA_INT_MASK) & ~FETCH_ERR);
    STORE(CA_GART_APERATURE, AP_16K);
    STORE(CA_GART_PTR_TABLE, TABLE | 1);
#undef STORE
    g_assert_cmpuint(n, ==, nine + 9);

    g_assert_cmphex(rd(qts, CA_CONTROL1), ==, 0x40000000300ULL);
    g_assert_cmphex(rd(qts, CA_CONTROL2), ==, 0x0001ff0200000000ULL);
    g_assert_cmphex(rd(qts, CA_INT_MASK), ==, 0x1ec000ULL);
    g_assert_cmphex(rd(qts, CA_ERR_INT_DEST), ==, 0x3500000000300000ULL);
    g_assert_cmphex(rd(qts, CA_GART_APERATURE), ==, AP_16K);
    g_assert_cmphex(rd(qts, CA_GART_PTR_TABLE), ==, TABLE | 1);
    qtest_quit(qts);

    parse_trace(trace, seen, G_N_ELEMENTS(seen), &count);
    g_assert_cmpuint(count, ==, n);
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(seen[i].off, ==, want[i].off);
        g_assert_cmphex(seen[i].value, ==, want[i].value);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(nine_stores); i++) {
        g_assert_cmphex(seen[nine + i].off, ==, nine_stores[i].off);
        g_assert_cmphex(seen[nine + i].value, ==, nine_stores[i].value);
    }
    unlink(trace);
}

/* The nine stores, from an unprogrammed bridge, for the DMA tests. */
static void gart_setup(QTestState *qts, uint64_t aperture)
{
    rmw(qts, CA_CONTROL1, 0, 1ULL << 42);
    rmw(qts, CA_CONTROL2, 3ULL << 32, 0);
    rmw(qts, CA_CONTROL2, 0, 2ULL << 32);
    rmw(qts, CA_CONTROL2, 3ULL << 34, 0);
    wr(qts, CA_INT_STATUS_ALIAS, FETCH_ERR);
    wr(qts, CA_MULT_ERROR_ALIAS, FETCH_ERR);
    rmw(qts, CA_INT_MASK, FETCH_ERR, 0);
    wr(qts, CA_GART_APERATURE, aperture);
    wr(qts, CA_GART_PTR_TABLE, TABLE | 1);
}

static unsigned dma_fill(QTestState *qts, uint64_t addr, unsigned len,
                         unsigned seed)
{
    qom_set(qts, DMA_CARD, "test-address", addr);
    qom_set(qts, DMA_CARD, "test-length", len);
    qom_set(qts, DMA_CARD, "test-seed", seed);
    qom_set(qts, DMA_CARD, "test-command", 1);
    return qom_get_u64(qts, DMA_CARD, "test-result");
}

static void expect_pattern(QTestState *qts, uint64_t ram, unsigned len,
                           unsigned seed)
{
    g_autofree uint8_t *buf = g_malloc(len);

    qtest_memread(qts, ram, buf, len);
    for (unsigned i = 0; i < len; i++) {
        g_assert_cmphex(buf[i], ==, (uint8_t)(seed + i));
    }
}

static void expect_zero(QTestState *qts, uint64_t ram, unsigned len)
{
    g_autofree uint8_t *buf = g_malloc(len);

    qtest_memread(qts, ram, buf, len);
    for (unsigned i = 0; i < len; i++) {
        g_assert_cmphex(buf[i], ==, 0);
    }
}

static void gart_entry(QTestState *qts, unsigned index, uint64_t page)
{
    ram_wq(qts, TABLE + 8ULL * index, GART_VALID | page >> 12);
}

/*
 * What sgi-agp reads back: its read-modify-writes keep what the PROM left and
 * the status words it never reads stay readable.
 */
static void test_linux_agp_register_reads(void)
{
    static const uint64_t never_read[] = {
        CA_STATUS1, CA_STATUS2, CA_INT_STATUS, CA_FIRST_ERROR, CA_GART_ERR,
    };
    QTestState *qts = start(NULL, NULL);
    uint64_t v;

    wr(qts, CA_CONTROL1, 0x180);            /* the PROM's calibration field */
    wr(qts, CA_CONTROL2, 0x1ffULL << 40 | 3ULL << 32 | 3ULL << 34);
    wr(qts, CA_INT_MASK, 0xffffffffffdfc01eULL);
    g_assert_cmphex(rmw(qts, CA_CONTROL1, 0, 1ULL << 42), ==,
                    rd(qts, CA_CONTROL1));
    g_assert_cmphex(rd(qts, CA_CONTROL1), ==, 1ULL << 42 | 0x180);
    g_assert_cmphex(rmw(qts, CA_INT_MASK, FETCH_ERR, 0), ==,
                    0x1ec000ULL);
    g_assert_cmphex(rd(qts, CA_INT_MASK), ==, 0x1ec000ULL);
    /* control2: fields 33:32 and 35:34 hold what each step wrote. */
    rmw(qts, CA_CONTROL2, 3ULL << 32, 0);
    v = rmw(qts, CA_CONTROL2, 0, 2ULL << 32);
    rmw(qts, CA_CONTROL2, 3ULL << 34, 0);
    g_assert_cmphex(rd(qts, CA_CONTROL2) >> 32 & 0xf, ==, 2);
    g_assert_cmphex(v >> 40, ==, 0x1ff);
    /* The revision A flush: clear, set bit 36, set again, read back once. */
    rmw(qts, CA_CONTROL2, 3ULL << 32, 0);
    rmw(qts, CA_CONTROL2, 0, 1ULL << 36);
    rmw(qts, CA_CONTROL2, 0, 2ULL << 32);
    g_assert_cmphex(rd(qts, CA_CONTROL2) >> 32 & 0xf, ==, 2);
    wr(qts, CA_AGP_DMA_ADDR_EXTN, 0x2ULL << 20);
    g_assert_cmphex(rd(qts, CA_AGP_DMA_ADDR_EXTN), ==, 0x2ULL << 20);
    for (unsigned i = 0; i < G_N_ELEMENTS(never_read); i++) {
        g_assert_cmpuint(probe_read(qts, BASE + never_read[i], 8, NULL), ==,
                         MEMTX_OK);
    }
    qtest_quit(qts);
}

static void test_gart_16k_pages(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    gart_setup(qts, AP_16K);
    gart_entry(qts, 0, PAGES);
    gart_entry(qts, 5, PAGES + 0x20000);
    gart_entry(qts, 6, PAGES + 0x50000);
    /* The 3 GiB end of the aperture is the table's second half. */
    gart_entry(qts, 65536, PAGES + 0x80000);
    gart_entry(qts, 65537, PAGES + 0x90000);

    /* A 4 KiB decode would read entry 20 for this, which is invalid. */
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 5 * 0x4000 + 0x100, 0x40, 0x11),
                     ==, MEMTX_OK);
    expect_pattern(qts, PAGES + 0x20000 + 0x100, 0x40, 0x11);
    expect_zero(qts, PAGES, 0x400);
    expect_zero(qts, PAGES + 0x50000, 0x400);
    /* A translation leaves entries in the bridge's buffer until a flush. */
    g_assert_cmphex(rd(qts, CA_STATUS1), ==, STATUS1_IDLE | STATUS1_TLB);
    rmw(qts, CA_CONTROL2, 0, 1ULL << 36);
    g_assert_cmphex(rd(qts, CA_STATUS1), ==, STATUS1_IDLE);
    rmw(qts, CA_CONTROL2, 1ULL << 36, 0);
    g_assert_cmpuint(dma_fill(qts, AP_BASE, 0x20, 0x22), ==, MEMTX_OK);
    expect_pattern(qts, PAGES, 0x20, 0x22);
    /* Across the end of page 5 into page 6: two translations. */
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 6 * 0x4000 - 0x20, 0x40, 0x33),
                     ==, MEMTX_OK);
    expect_pattern(qts, PAGES + 0x20000 + 0x4000 - 0x20, 0x20, 0x33);
    expect_pattern(qts, PAGES + 0x50000, 0x20, 0x33 + 0x20);
    /* PCI 32 window: the second half of the table. */
    g_assert_cmpuint(dma_fill(qts, 0xc0000000ULL, 0x30, 0x44), ==, MEMTX_OK);
    expect_pattern(qts, PAGES + 0x80000, 0x30, 0x44);
    g_assert_cmpuint(dma_fill(qts, 0xc0000000ULL + 0x4000 + 8, 0x10, 0x55),
                     ==, MEMTX_OK);
    expect_pattern(qts, PAGES + 0x90000 + 8, 0x10, 0x55);
    /* Reading through the table works as well as writing through it. */
    qtest_memwrite(qts, PAGES + 0x20000 + 0x200, "0123456789abcdef", 16);
    qom_set(qts, DMA_CARD, "test-source", AP_BASE + 5 * 0x4000 + 0x200);
    qom_set(qts, DMA_CARD, "test-address", 0x1000000000800000ULL);
    qom_set(qts, DMA_CARD, "test-length", 8);
    qom_set(qts, DMA_CARD, "test-command", 2);
    g_assert_cmpuint(qom_get_u64(qts, DMA_CARD, "test-result"), ==, MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x800000), ==, 0x3736353433323130ULL);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, 0);
    qtest_quit(qts);
}

static void test_gart_4k_pages(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    gart_setup(qts, AP_4K);
    gart_entry(qts, 5, PAGES + 0x1000);
    gart_entry(qts, 20, PAGES + 0x3000);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 5 * 0x1000 + 4, 0x20, 0x66),
                     ==, MEMTX_OK);
    expect_pattern(qts, PAGES + 0x1000 + 4, 0x20, 0x66);
    /* With 16 KiB pages 5 * 16 KiB would be entry 5, with 4 KiB it is 20. */
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 5 * 0x4000, 0x20, 0x77), ==,
                     MEMTX_OK);
    expect_pattern(qts, PAGES + 0x3000, 0x20, 0x77);
    qtest_quit(qts);
}

static void test_gart_size_field(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    /* The size field 0x300 is a 1 GiB aperture: 0xc0000000 is outside it. */
    gart_setup(qts, AP_1G_16K);
    gart_entry(qts, 65536, PAGES + 0x80000);
    g_assert_cmpuint(dma_fill(qts, 0xc0000000ULL, 4, 0x88), !=, MEMTX_OK);
    expect_zero(qts, PAGES + 0x80000, 0x10);
    g_assert_cmpuint(log_count("PCI 32-bit direct DMA"), ==, 1);
    gart_entry(qts, 100, PAGES);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 100 * 0x4000, 0x10, 0x99), ==,
                     MEMTX_OK);
    expect_pattern(qts, PAGES, 0x10, 0x99);
    qtest_quit(qts);
}

static void test_gart_invalid_entry_latches(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    gart_setup(qts, AP_16K);
    wr(qts, CA_ERR_INT_DEST, 0x35ULL << 56 | 0x300000);
    /* A different vector in the others, so only the error one can match. */
    wr(qts, CA_INTA_DEST, 0x41ULL << 56 | 0x300008);
    ram_wq(qts, TABLE + 8 * 7, PAGES >> 12);     /* valid bit clear */
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 0x12), !=,
                     MEMTX_OK);
    expect_zero(qts, PAGES, 0x10);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, FETCH_ERR);
    g_assert_cmpuint(log_count("GART fetch error"), ==, 1);
    /* The GART error is unmasked: vector 0x35 goes to its destination. */
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0x35ULL << 56);
    g_assert_cmphex(ram_q(qts, 0x300008), ==, 0);
    g_assert_cmphex(rd(qts, CA_FIRST_ERROR), ==, FETCH_ERR);
    g_assert_cmphex(rd(qts, CA_MULT_ERROR), ==, 0);
    /* A failure while latched is a multiple error, and not logged again. */
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 0x12), !=,
                     MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_MULT_ERROR), ==, FETCH_ERR);
    g_assert_cmpuint(log_count("GART fetch error"), ==, 1);
    /* An alias write clears the latch; the next failure latches again. */
    ram_wq(qts, 0x300000, 0);
    wr(qts, CA_INT_STATUS_ALIAS, FETCH_ERR);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, 0);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 0x12), !=,
                     MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, FETCH_ERR);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0x35ULL << 56);
    /* Masked, it latches and stores nothing. */
    ram_wq(qts, 0x300000, 0);
    wr(qts, CA_INT_STATUS_ALIAS, FETCH_ERR);
    rmw(qts, CA_INT_MASK, 0, FETCH_ERR);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 0x12), !=,
                     MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, FETCH_ERR);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    qtest_quit(qts);
}

/*
 * The line is level: a held error stores once, unmasking a latched error
 * raises it, and clearing the status drops it.
 */
static void test_error_interrupt_is_a_level(void)
{
    const uint64_t vector = 0x35ULL << 56;
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    gart_setup(qts, AP_16K);
    wr(qts, CA_ERR_INT_DEST, vector | 0x300000);
    ram_wq(qts, TABLE + 8 * 7, 0);
    rmw(qts, CA_INT_MASK, 0, FETCH_ERR);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    /* Unmasking a latched error is a rising edge. */
    rmw(qts, CA_INT_MASK, FETCH_ERR, 0);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, vector);
    /* A second failure with the line still high stores nothing. */
    ram_wq(qts, 0x300000, 0);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    /* Clearing the status drops the line; a masked-then-clear is no edge. */
    wr(qts, CA_INT_STATUS_ALIAS, FETCH_ERR);
    rmw(qts, CA_INT_MASK, 0, FETCH_ERR);
    rmw(qts, CA_INT_MASK, FETCH_ERR, 0);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, vector);
    qtest_quit(qts);
}

/* No destination programmed yet: the error latches, nothing is stored. */
static void test_error_interrupt_needs_a_destination(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    gart_setup(qts, AP_16K);
    ram_wq(qts, TABLE + 8 * 7, 0);
    g_assert_cmpuint(dma_fill(qts, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, FETCH_ERR);
    g_assert_cmpuint(log_count("no destination"), ==, 1);
    g_assert_cmphex(ram_q(qts, 0), ==, 0);
    qtest_quit(qts);
}

static void test_direct_forms(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    /* 64-bit direct: type 1 in 63:60, the coretalk address in 53:0. */
    g_assert_cmpuint(dma_fill(qts, 0x1000000000200000ULL, 0x20, 0xa0), ==,
                     MEMTX_OK);
    expect_pattern(qts, 0x200000, 0x20, 0xa0);
    g_assert_cmpuint(dma_fill(qts, 0x1000000000200000ULL + 0x1ffc, 0x10,
                              0xb0), ==, MEMTX_OK);
    expect_pattern(qts, 0x200000 + 0x1ffc, 0x10, 0xb0);
    g_assert_cmpuint(dma_fill(qts, 0x2000000000200000ULL, 4, 0xc0), !=,
                     MEMTX_OK);
    g_assert_cmpuint(log_count("packet type other than coherent"), ==, 1);
    /* 48-bit AGP direct and 32-bit PCI direct are refused. */
    g_assert_cmpuint(dma_fill(qts, 0x40000000ULL, 4, 0xd0), !=, MEMTX_OK);
    g_assert_cmpuint(dma_fill(qts, 0x1234567000ULL, 4, 0xd0), !=,
                     MEMTX_OK);
    g_assert_cmpuint(log_count("AGP 48-bit direct DMA"), ==, 2);
    g_assert_cmpuint(dma_fill(qts, 0xc0000000ULL, 4, 0xd0), !=, MEMTX_OK);
    g_assert_cmpuint(log_count("PCI 32-bit direct DMA"), ==, 1);
    g_assert_cmpuint(dma_fill(qts, 0x1000, 4, 0xd0), !=, MEMTX_OK);
    g_assert_cmpuint(log_count("outside every DMA window"), ==, 1);
    /* The aperture does not translate until the table pointer's bit 0. */
    wr(qts, CA_GART_APERATURE, AP_16K);
    wr(qts, CA_GART_PTR_TABLE, TABLE);
    gart_entry(qts, 0, PAGES);
    g_assert_cmpuint(dma_fill(qts, AP_BASE, 0x10, 0xe0), !=, MEMTX_OK);
    expect_zero(qts, PAGES, 0x10);
    wr(qts, CA_GART_PTR_TABLE, TABLE | 1);
    g_assert_cmpuint(dma_fill(qts, AP_BASE, 0x10, 0xe0), ==, MEMTX_OK);
    expect_pattern(qts, PAGES, 0x10, 0xe0);
    qtest_quit(qts);
}

static void test_config_cycles(void)
{
    QTestState *qts = start(CARD, NULL);
    uint64_t data;

    /* Function 0 is the card: 2 and 4 byte reads of its identity. */
    g_assert_cmphex(qtest_readw(qts, CONFIG + 0), ==, 0x1b36);
    g_assert_cmphex(qtest_readw(qts, CONFIG + 2), ==, 0x0005);
    g_assert_cmphex(qtest_readl(qts, CONFIG + 0), ==, 0x00051b36);
    /* Its interrupt pin, as the PROM reads it to route the line. */
    g_assert_cmphex(qtest_readw(qts, CONFIG + 0x3c) >> 8, ==, 1);
    /* An absent function reads all ones, and latches no error. */
    g_assert_cmphex(qtest_readw(qts, CONFIG + 0x100), ==, 0xffff);
    g_assert_cmphex(qtest_readl(qts, CONFIG + 0x100), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(qts, CONFIG + 0x700 + 2), ==, 0xffff);
    /* So does a device number no card answers. */
    g_assert_cmphex(qtest_readw(qts, BASE + 0x1020000), ==, 0xffff);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, 0);
    g_assert_cmphex(rd(qts, CA_PCIERR_TYPE), ==, 0);
    /* Writes reach the card; those to an absent function are dropped. */
    qtest_writew(qts, CONFIG + 0x04, 7);
    g_assert_cmphex(qtest_readw(qts, CONFIG + 0x04) & 7, ==, 7);
    qtest_writew(qts, CONFIG + 0x104, 7);
    g_assert_cmphex(qtest_readw(qts, CONFIG + 0x104), ==, 0xffff);
    /* A byte read and write work, as of the header type and interrupt line. */
    g_assert_cmphex(qtest_readb(qts, CONFIG + 0x0e), ==, 0);
    qtest_writeb(qts, CONFIG + 0x3c, 0x3e);
    g_assert_cmphex(qtest_readb(qts, CONFIG + 0x3c), ==, 0x3e);
    /* 8 bytes, misalignment and bad selects fail. */
    g_assert_cmpuint(probe_read(qts, CONFIG, 8, NULL), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, CONFIG + 0x04, 8, 7), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_read(qts, CONFIG + 2, 4, NULL), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_read(qts, CONFIG + 0x800, 2, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(probe_read(qts, BASE + 0x1000000, 2, NULL), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(probe_read(qts, BASE + 0x1030000, 2, NULL), ==,
                     MEMTX_DECODE_ERROR);
    /* Type 1 cycles are not modelled. */
    g_assert_cmpuint(probe_read(qts, BASE + 0x2010000, 2, &data), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(log_count("accesses are 1, 2 or 4 bytes"), ==, 2);
    qtest_quit(qts);
}

static void test_pio_windows(void)
{
    QTestState *qts = start(CARD, NULL);
    uint64_t data;

    place_card(qts);
    /* BAR 0 at 1 MiB is in the memory window and the legacy one. */
    qtest_writel(qts, MEM_WINDOW + PCI_BAR0 + REG_SEED, 0xcafe1234);
    g_assert_cmphex(qtest_readl(qts, MEM_WINDOW + PCI_BAR0 + REG_SEED), ==,
                    0xcafe1234);
    g_assert_cmphex(qtest_readl(qts, LEGACY_WINDOW + PCI_BAR0 + REG_SEED), ==,
                    0xcafe1234);
    qtest_writel(qts, LEGACY_WINDOW + PCI_BAR0 + REG_SEED, 0xbeef5678);
    g_assert_cmphex(qtest_readl(qts, MEM_WINDOW + PCI_BAR0 + REG_SEED), ==,
                    0xbeef5678);
    /* BAR 1: a constant whose eight bytes differ, so a byte lane shows. */
    g_assert_cmphex(qtest_readq(qts, MEM_WINDOW + PCI_BAR1), ==,
                    0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readb(qts, LEGACY_WINDOW + PCI_BAR1 + 1), ==, 0xcd);
    /* BAR 2 is in I/O space, 0x3000000 into the window. */
    qtest_writel(qts, IO_WINDOW + PCI_BAR2, 0x55aa33cc);
    g_assert_cmphex(qtest_readl(qts, IO_WINDOW + PCI_BAR2), ==, 0x55aa33cc);
    g_assert_cmphex(qtest_readb(qts, IO_WINDOW + PCI_BAR2 + 3), ==, 0x55);
    /* A port no card claims: ones, no bus error and no latch. */
    g_assert_cmpuint(probe_read(qts, IO_WINDOW + 0x14, 4, &data), ==,
                     MEMTX_OK);
    g_assert_cmphex(data & UINT32_MAX, ==, UINT32_MAX);
    g_assert_cmpuint(probe_write(qts, IO_WINDOW + 0x14, 4, 1), ==, MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_INT_STATUS) & 1, ==, 0);
    /* A nonzero PIO address offset moves the legacy window: refused. */
    wr(qts, CA_CONTROL1, 1ULL << 24);
    g_assert_cmpuint(probe_read(qts, LEGACY_WINDOW + PCI_BAR0, 4, &data), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(log_count("PIO address offset is not zero"), ==, 1);
    g_assert_cmphex(qtest_readl(qts, MEM_WINDOW + PCI_BAR0 + REG_SEED), ==,
                    0xbeef5678);
    qtest_quit(qts);
}

static void test_internal_arrays(void)
{
    QTestState *qts = start(NULL, NULL);

    /* The PROM's pattern stores: both arrays, first and last words. */
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS, 8, 0x5555), ==,
                     MEMTX_OK);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS + 0x3ff8, 8, 0xaaaa), ==,
                     MEMTX_OK);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS + 0x1230, 8, 0), ==,
                     MEMTX_OK);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS1, 8, 0x5555), ==,
                     MEMTX_OK);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS1 + 0x1ff8, 8, 0xaaaa), ==,
                     MEMTX_OK);
    g_assert_cmpuint(log_count("accepted and discarded"), ==, 1);
    /* Nothing reads them back, and no other width is taken. */
    g_assert_cmpuint(probe_read(qts, BASE + ARRAYS, 8, NULL), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS, 4, 0), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS + 4, 8, 0), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS1 + 4, 8, 0), ==,
                     MEMTX_ERROR);
    /* Past the end of each array is not decoded. */
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS + 0x4000, 8, 0), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + ARRAYS1 + 0x2000, 8, 0), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + 0x40000, 8, 0), ==,
                     MEMTX_DECODE_ERROR);
    qtest_quit(qts);
}

static void test_byte_swap_bit_is_logged(void)
{
    QTestState *qts = start(NULL, NULL);

    wr(qts, CA_CONTROL1, 0x340);
    g_assert_cmpuint(log_count("byte-swap bits"), ==, 0);
    wr(qts, CA_CONTROL1, 0x341);
    g_assert_cmpuint(log_count("byte-swap bits 0x1 set: no effect"), ==, 1);
    g_assert_cmphex(rd(qts, CA_CONTROL1), ==, 0x341);
    qtest_quit(qts);
}

/* Raise the card's pin, as its register does, and drop it again. */
static void card_pin_n(QTestState *qts, unsigned n, bool level)
{
    qtest_writel(qts, MEM_WINDOW + PCI_BAR0 + n * 0x1000 + REG_INTERRUPT,
                 level);
}

static void card_pin(QTestState *qts, bool level)
{
    card_pin_n(qts, 0, level);
}

/* The mask is all ones after a reset: let the pins' interrupts out. */
static void unmask_pins(QTestState *qts)
{
    rmw(qts, CA_INT_MASK, INTA | INTB, 0);
}

static void test_inta_stores_its_vector(void)
{
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    unmask_pins(qts);
    wr(qts, CA_INTA_DEST, 0x41ULL << 56 | 0x300000 | 7);
    wr(qts, CA_INTB_DEST, 0x42ULL << 56 | 0x301000);
    wr(qts, CA_ERR_INT_DEST, 0x35ULL << 56 | 0x302000);
    card_pin(qts, true);
    /* Vector in 63:56, at the address in 53:3: the low bits are not address. */
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0x41ULL << 56);
    g_assert_cmphex(ram_q(qts, 0x301000), ==, 0);
    g_assert_cmphex(ram_q(qts, 0x302000), ==, 0);
    /* The pin latches its status bit, and status word 1 reads it inverted. */
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, INTA);
    g_assert_cmphex(rd(qts, CA_STATUS1), ==, STATUS1_IDLE & ~4ULL);
    /* Holding the pin high stores once; a new assertion stores again. */
    ram_wq(qts, 0x300000, 0);
    card_pin(qts, true);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    card_pin(qts, false);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    /* The latch outlives the pin and stops no later interrupt. */
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, INTA);
    g_assert_cmphex(rd(qts, CA_STATUS1), ==, STATUS1_IDLE);
    card_pin(qts, true);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0x41ULL << 56);
    qtest_quit(qts);
}

static void test_intb_stores_its_vector(void)
{
    QTestState *qts = start(CARD ",interrupt-pin=2", NULL);

    place_card(qts);
    unmask_pins(qts);
    wr(qts, CA_INTA_DEST, 0x41ULL << 56 | 0x300000);
    wr(qts, CA_INTB_DEST, 0x42ULL << 56 | 0x301000);
    wr(qts, CA_ERR_INT_DEST, 0x35ULL << 56 | 0x302000);
    card_pin(qts, true);
    g_assert_cmphex(ram_q(qts, 0x301000), ==, 0x42ULL << 56);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    g_assert_cmphex(ram_q(qts, 0x302000), ==, 0);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, INTB);
    g_assert_cmphex(rd(qts, CA_STATUS1), ==, STATUS1_IDLE & ~8ULL);
    qtest_quit(qts);
}

/* A masked pin latches and stores nothing until its mask bit goes. */
static void test_masked_pin_waits(void)
{
    const uint64_t vector = 0x41ULL << 56;
    QTestState *qts = start(CARD, NULL);

    place_card(qts);
    wr(qts, CA_INTA_DEST, vector | 0x300000);
    wr(qts, CA_ERR_INT_DEST, 0x35ULL << 56 | 0x302000);
    card_pin(qts, true);
    g_assert_cmphex(rd(qts, CA_INT_STATUS), ==, INTA);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    /* Another bit's unmasking does not send it, and it is no error. */
    rmw(qts, CA_INT_MASK, INTB, 0);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    rmw(qts, CA_INT_MASK, INTA, 0);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, vector);
    g_assert_cmphex(ram_q(qts, 0x302000), ==, 0);
    /* Clearing an unmasked bit again is no change; nor with the pin down. */
    ram_wq(qts, 0x300000, 0);
    rmw(qts, CA_INT_MASK, INTA, 0);
    card_pin(qts, false);
    rmw(qts, CA_INT_MASK, 0, INTA);
    rmw(qts, CA_INT_MASK, INTA, 0);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    qtest_quit(qts);
}

/* A store to a force word sends that pin's vector, if it is unmasked. */
static void test_forced_interrupts(void)
{
    QTestState *qts = start(NULL, NULL);

    wr(qts, CA_INTA_DEST, 0x41ULL << 56 | 0x300000);
    wr(qts, CA_INTB_DEST, 0x42ULL << 56 | 0x301000);
    wr(qts, CA_FORCE_INTA, 1);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    rmw(qts, CA_INT_MASK, INTA, 0);
    wr(qts, CA_FORCE_INTA, 1);
    wr(qts, CA_FORCE_INTB, 1);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0x41ULL << 56);
    g_assert_cmphex(ram_q(qts, 0x301000), ==, 0);
    rmw(qts, CA_INT_MASK, INTB, 0);
    wr(qts, CA_FORCE_INTB, 1);
    g_assert_cmphex(ram_q(qts, 0x301000), ==, 0x42ULL << 56);
    qtest_quit(qts);
}

#define TWO_CARDS CARD " -device sgi-bridge-dma-test,id=card2,addr=1"

/*
 * Two cards on INTA: the bus calls the bridge again while the pin is high,
 * and a store happens only on the rising edge.
 */
static void test_held_pin_stores_once(void)
{
    QTestState *qts = start(TWO_CARDS, NULL);
    const uint64_t vector = 0x41ULL << 56;

    place_card_n(qts, 0);
    place_card_n(qts, 1);
    unmask_pins(qts);
    wr(qts, CA_INTA_DEST, vector | 0x300000);
    card_pin_n(qts, 0, true);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, vector);
    ram_wq(qts, 0x300000, 0);
    card_pin_n(qts, 1, true);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    card_pin_n(qts, 0, false);
    card_pin_n(qts, 0, true);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, 0);
    card_pin_n(qts, 0, false);
    card_pin_n(qts, 1, false);
    card_pin_n(qts, 1, true);
    g_assert_cmphex(ram_q(qts, 0x300000), ==, vector);
    qtest_quit(qts);
}

/* Registers, a held pin and the log-once flag cross a save and a load. */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-tioca-migration-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    const uint64_t vector = 0x41ULL << 56;
    QTestState *from = start(TWO_CARDS, "-S");
    QTestState *to;

    place_card_n(from, 0);
    place_card_n(from, 1);
    wr(from, CA_GART_APERATURE, AP_16K);
    wr(from, CA_GART_PTR_TABLE, TABLE | 1);
    wr(from, CA_INT_MASK, 0x18c010);
    wr(from, CA_INTA_DEST, vector | 0x300000);
    g_assert_cmpuint(probe_write(from, BASE + ARRAYS, 8, 1), ==, MEMTX_OK);
    card_pin_n(from, 0, true);
    g_assert_cmphex(ram_q(from, 0x300000), ==, vector);
    ram_wq(from, 0x300000, 0);

    to = start(TWO_CARDS, "-S -incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration_status(to, "completed", 30);

    g_assert_cmphex(rd(to, CA_GART_APERATURE), ==, AP_16K);
    g_assert_cmphex(rd(to, CA_GART_PTR_TABLE), ==, TABLE | 1);
    g_assert_cmphex(rd(to, CA_INT_MASK), ==, 0x18c010);
    g_assert_cmphex(rd(to, CA_INTA_DEST), ==, vector | 0x300000);
    /* The log-once flag came with it: no second line on the target. */
    g_assert_cmpuint(probe_write(to, BASE + ARRAYS, 8, 1), ==, MEMTX_OK);
    g_assert_cmpuint(log_count("accepted and discarded"), ==, 0);
    /* The pin was held: the second card raising it again stores nothing. */
    card_pin_n(to, 1, true);
    g_assert_cmphex(ram_q(to, 0x300000), ==, 0);
    card_pin_n(to, 0, false);
    card_pin_n(to, 1, false);
    card_pin_n(to, 0, true);
    g_assert_cmphex(ram_q(to, 0x300000), ==, vector);

    qtest_quit(to);
    qtest_quit(from);
    /* Incoming migration cleanup may already have removed its listener. */
    if (unlink(socket) < 0) {
        g_assert_cmpint(errno, ==, ENOENT);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A held error line crosses a save and a load: the target stays quiet. */
static void test_migration_keeps_the_error_line(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-tioca-migration-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    const uint64_t vector = 0x35ULL << 56;
    QTestState *from = start(CARD, "-S");
    QTestState *to;

    place_card(from);
    gart_setup(from, AP_16K);
    wr(from, CA_ERR_INT_DEST, vector | 0x300000);
    ram_wq(from, TABLE + 8 * 7, 0);
    g_assert_cmpuint(dma_fill(from, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(ram_q(from, 0x300000), ==, vector);
    ram_wq(from, 0x300000, 0);

    to = start(CARD, "-S -incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration_status(to, "completed", 30);

    g_assert_cmphex(rd(to, CA_INT_STATUS), ==, FETCH_ERR);
    /* The line was high: a mask store and another failure stay quiet. */
    rmw(to, CA_INT_MASK, 0, 1ULL << 5);
    g_assert_cmpuint(dma_fill(to, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(ram_q(to, 0x300000), ==, 0);
    /* Clearing the status drops it, so the next failure is a new edge. */
    wr(to, CA_INT_STATUS_ALIAS, FETCH_ERR);
    g_assert_cmpuint(dma_fill(to, AP_BASE + 7 * 0x4000, 4, 1), !=, MEMTX_OK);
    g_assert_cmphex(ram_q(to, 0x300000), ==, vector);

    qtest_quit(to);
    qtest_quit(from);
    if (unlink(socket) < 0) {
        g_assert_cmpint(errno, ==, ENOENT);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    int ret;
    GError *err = NULL;

    g_test_init(&argc, &argv, NULL);
    if (!qtest_has_machine("x-tioca-test")) {
        g_test_message("x-tioca-test is not built in");
        return 0;
    }
    tmp_dir = g_dir_make_tmp("sgi-tioca-test-XXXXXX", &err);
    g_assert_no_error(err);

    qtest_add_func("/sgi-tioca/id-word", test_id_word);
    qtest_add_func("/sgi-tioca/registers/storage-and-reset",
                   test_register_storage_and_reset);
    qtest_add_func("/sgi-tioca/registers/running-prism-values",
                   test_a_running_prism_values);
    qtest_add_func("/sgi-tioca/registers/unlisted-offsets",
                   test_unlisted_offsets_are_accepted);
    qtest_add_func("/sgi-tioca/registers/refusals-and-widths",
                   test_refusals_and_widths);
    qtest_add_func("/sgi-tioca/registers/aliases-clear",
                   test_aliases_clear_their_register);
    qtest_add_func("/sgi-tioca/registers/byte-swap-bit-logged",
                   test_byte_swap_bit_is_logged);
    qtest_add_func("/sgi-tioca/registers/internal-arrays",
                   test_internal_arrays);
    qtest_add_func("/sgi-tioca/gart/prom-then-linux-nine-stores",
                   test_prom_then_linux_nine_stores);
    qtest_add_func("/sgi-tioca/gart/linux-agp-register-reads",
                   test_linux_agp_register_reads);
    qtest_add_func("/sgi-tioca/gart/16k-pages", test_gart_16k_pages);
    qtest_add_func("/sgi-tioca/gart/4k-pages", test_gart_4k_pages);
    qtest_add_func("/sgi-tioca/gart/size-field", test_gart_size_field);
    qtest_add_func("/sgi-tioca/gart/invalid-entry-latches",
                   test_gart_invalid_entry_latches);
    qtest_add_func("/sgi-tioca/interrupts/error-is-a-level",
                   test_error_interrupt_is_a_level);
    qtest_add_func("/sgi-tioca/interrupts/error-needs-a-destination",
                   test_error_interrupt_needs_a_destination);
    qtest_add_func("/sgi-tioca/dma/direct-forms", test_direct_forms);
    qtest_add_func("/sgi-tioca/pci/config-cycles", test_config_cycles);
    qtest_add_func("/sgi-tioca/pci/pio-windows", test_pio_windows);
    qtest_add_func("/sgi-tioca/interrupts/inta", test_inta_stores_its_vector);
    qtest_add_func("/sgi-tioca/interrupts/intb", test_intb_stores_its_vector);
    qtest_add_func("/sgi-tioca/interrupts/masked-pin-waits",
                   test_masked_pin_waits);
    qtest_add_func("/sgi-tioca/interrupts/forced", test_forced_interrupts);
    qtest_add_func("/sgi-tioca/interrupts/held-pin-stores-once",
                   test_held_pin_stores_once);
    qtest_add_func("/sgi-tioca/migration", test_migration);
    qtest_add_func("/sgi-tioca/migration/error-line",
                   test_migration_keeps_the_error_line);

    ret = g_test_run();
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
    return ret;
}
