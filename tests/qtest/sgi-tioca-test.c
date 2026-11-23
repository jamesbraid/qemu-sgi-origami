/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The TIOCA on a fixture machine with a PCI test card on its bus: registers,
 * windows and configuration cycles.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"

#define BASE            0x100000000ULL
#define CA_ID           0x000
#define CA_CONTROL1     0x008
#define CA_INT_STATUS   0x050
#define CA_INT_STATUS_ALIAS 0x058
#define CA_MULT_ERROR   0x060
#define CA_MULT_ERROR_ALIAS 0x068
#define CA_INT_MASK     0x078
#define CA_CRM_PKTERR_TYPE_ALIAS 0x088
#define CA_PCIERR_TYPE  0x0b0
#define CA_AGP_DMA_ADDR_EXTN 0x0e8
#define REG_BLOCK       0x248
#define ARRAYS          0x20000
#define ARRAYS1         0x30000
#define CONFIG          (BASE + 0x1010000)
#define IO_WINDOW       (BASE + 0x3000000)
#define LEGACY_WINDOW   (BASE + 0x8000000)
#define MEM_WINDOW      (BASE + 0x40000000)

#define MEMTX_OK            0
#define MEMTX_ERROR         1
#define MEMTX_DECODE_ERROR  2

#define FETCH_ERR       (1ULL << 4)
#define PCI_BAR0        0x100000
#define PCI_BAR1        0x200000
#define PCI_BAR2        0x1000
#define REG_SEED        0x08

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

static void test_id_word(void)
{
    QTestState *qts = start(NULL, NULL);

    g_assert_cmphex(rd(qts, CA_ID), ==, 0x0e020048);
    g_assert_cmphex((rd(qts, CA_ID) >> 12) & 0xffff, ==, 0xe020);
    g_assert_cmphex((rd(qts, CA_ID) >> 1) & 0x7ff, ==, 0x24);
    /* A store is dropped, not faulted: every offset in the block takes one. */
    g_assert_cmpuint(probe_write(qts, BASE + CA_ID, 8, 0), ==, MEMTX_OK);
    g_assert_cmphex(rd(qts, CA_ID), ==, 0x0e020048);
    g_assert_cmpuint(log_count("store to ca_id ignored"), ==, 1);
    qtest_quit(qts);
}

/* Every word of the 0x248-byte block, named or not, is storage but the ID. */
static void test_register_storage_and_reset(void)
{
    QTestState *qts = start(NULL, NULL);

    for (uint64_t off = 8; off < REG_BLOCK; off += 8) {
        uint64_t pattern = 0x0123456789abcdefULL + off;

        /* The aliases read the register they clear. */
        if (off == CA_INT_STATUS_ALIAS || off == CA_MULT_ERROR_ALIAS) {
            continue;
        }
        g_assert_cmphex(rd(qts, off), ==, 0);
        wr(qts, off, pattern);
        g_assert_cmphex(rd(qts, off), ==, pattern);
    }
    qtest_system_reset(qts);
    for (uint64_t off = 8; off < REG_BLOCK; off += 8) {
        g_assert_cmphex(rd(qts, off), ==, 0);
    }
    g_assert_cmphex(rd(qts, CA_ID), ==, 0x0e020048);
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
    g_assert_cmphex(rd(qts, CA_INT_MASK), ==, 0x1122334455667788ULL);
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
    /* Byte and doubleword accesses, misalignment and bad selects fail. */
    g_assert_cmpuint(probe_read(qts, CONFIG, 1, NULL), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_read(qts, CONFIG, 8, NULL), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, CONFIG + 0x04, 1, 7), ==, MEMTX_ERROR);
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
    g_assert_cmpuint(log_count("configuration accesses are 2 or 4 bytes"), ==,
                     3);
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
    qtest_add_func("/sgi-tioca/pci/config-cycles", test_config_cycles);
    qtest_add_func("/sgi-tioca/pci/pio-windows", test_pio_windows);

    ret = g_test_run();
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
    return ret;
}
