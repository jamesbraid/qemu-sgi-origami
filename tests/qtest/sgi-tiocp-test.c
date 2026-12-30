/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The TIOCP on a fixture with RAM as dma-memory and a PCI test card: registers,
 * internal RAMs, configuration cycles, windows, DMA forms and interrupts.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"

#define BASE            0x100000000ULL
#define CP_ID           0x000
#define CP_CONTROL      0x020
#define CP_DIR_MAP      0x080
#define CP_PCI_CFG      0x0c8
#define CP_INT_STATUS   0x100
#define CP_INT_ENABLE   0x108
#define CP_INT_ADDR(n)  (0x130 + (n) * 8)
#define CP_FORCE_ALWAYS(n) (0x180 + (n) * 8)
#define CP_FORCE_PIN(n) (0x1c0 + (n) * 8)
#define CP_DEVICE(n)    (0x200 + (n) * 8)
#define CP_WRITE_FLUSH  0x240
#define REG_BLOCK       0xc00
#define ATE(n)          (0x10000 + (n) * 8)
#define ATE_MP(n)       (0x14000 + (n) * 8)
#define TYPE0(n)        (BASE + 0x20000 + 0x1000 * (n))
#define TYPE1           (BASE + 0x28000)
#define MEM_WINDOW      (BASE + 0x40000000)
#define PAGE_16K        (1ULL << 21)
#define ID_VALUE        0x0e000049ULL

#define MEMTX_OK            0
#define MEMTX_ERROR         1
#define MEMTX_DECODE_ERROR  2

#define DMA_CARD        "/machine/peripheral/card"
#define CARD            "-device sgi-bridge-dma-test,id=card,addr="
#define CARD_BAR0       0x200000
#define REG_SEED        0x08
#define REG_INTERRUPT   0x10

static char *tmp_dir;
static char *log_path;
static unsigned log_serial;

static QTestState *start(const char *devices, const char *extra)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u.txt", tmp_dir, log_serial++);
    return qtest_initf("-machine x-tiocp-test %s %s -d unimp,guest_errors "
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

/* Place the card's first BAR in device @n's configuration space. */
static void place_card(QTestState *qts, unsigned n)
{
    qtest_writel(qts, TYPE0(n) + 0x10, CARD_BAR0);
    qtest_writew(qts, TYPE0(n) + 0x04, 7);
}

static unsigned card_dma(QTestState *qts, uint64_t addr, unsigned seed)
{
    qom_set(qts, DMA_CARD, "test-address", addr);
    qom_set(qts, DMA_CARD, "test-length", 8);
    qom_set(qts, DMA_CARD, "test-seed", seed);
    qom_set(qts, DMA_CARD, "test-command", 1);
    return qom_get_u64(qts, DMA_CARD, "test-result");
}

static void card_pin(QTestState *qts, bool level)
{
    qtest_writel(qts, MEM_WINDOW + CARD_BAR0 + REG_INTERRUPT, level);
}

static void test_registers(void)
{
    QTestState *qts = start(NULL, NULL);
    uint64_t data;

    g_assert_cmphex(rd(qts, CP_ID), ==, ID_VALUE);
    g_assert_cmpuint(probe_read(qts, BASE + CP_ID, 4, &data), ==, MEMTX_OK);
    g_assert_cmphex(data, ==, ID_VALUE);
    wr(qts, CP_ID, 0);
    g_assert_cmphex(rd(qts, CP_ID), ==, ID_VALUE);
    /* The speed and corelet fields of the control register are read-only. */
    wr(qts, CP_CONTROL, ~0ULL);
    g_assert_cmphex(rd(qts, CP_CONTROL), ==, ~0x33ULL);
    wr(qts, CP_DEVICE(2), 0x1005);
    g_assert_cmphex(rd(qts, CP_DEVICE(2)), ==, 0x1005);
    wr(qts, CP_WRITE_FLUSH, 1);
    g_assert_cmphex(rd(qts, CP_WRITE_FLUSH), ==, 0);
    g_assert_cmpuint(probe_write(qts, BASE + CP_DEVICE(2), 4, 0), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(probe_read(qts, BASE + REG_BLOCK, 8, NULL), ==,
                     MEMTX_DECODE_ERROR);
    qtest_system_reset(qts);
    g_assert_cmphex(rd(qts, CP_CONTROL), ==, 0);
    g_assert_cmphex(rd(qts, CP_DEVICE(2)), ==, 0);
    qtest_quit(qts);
}

/* Both views of the map RAM are one RAM, apart from the buffers above it. */
static void test_internal_rams(void)
{
    QTestState *qts = start(NULL, NULL);

    wr(qts, ATE(3), 0x1234001);
    g_assert_cmphex(rd(qts, ATE_MP(3)), ==, 0x1234001);
    wr(qts, ATE_MP(1023), 0x55);
    g_assert_cmphex(rd(qts, ATE(1023)), ==, 0x55);
    wr(qts, 0x18000, 0xaa);
    wr(qts, 0x1eff8, 0xbb);
    g_assert_cmphex(rd(qts, 0x18000), ==, 0xaa);
    g_assert_cmphex(rd(qts, 0x1eff8), ==, 0xbb);
    g_assert_cmphex(rd(qts, ATE(3)), ==, 0x1234001);
    g_assert_cmpuint(probe_write(qts, BASE + ATE(0), 4, 0), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_write(qts, BASE + 0x1f000, 8, 0), ==,
                     MEMTX_DECODE_ERROR);
    qtest_quit(qts);
}

/* The revision property fills bits 31:28 of the ID register. */
static void test_revision(void)
{
    QTestState *qts = start(NULL, "-global sgi-tiocp.revision=2");

    g_assert_cmphex(rd(qts, CP_ID), ==, ID_VALUE | 2U << 28);
    qtest_quit(qts);
}

static void test_config_cycles(void)
{
    QTestState *qts = start(CARD "3", NULL);
    uint32_t id = qtest_readl(qts, TYPE0(3));

    g_assert_cmphex(id, !=, ~0U);
    /* Byte lanes are little-endian: each byte is at its own address. */
    g_assert_cmphex(qtest_readb(qts, TYPE0(3) + 1), ==, id >> 8 & 0xff);
    g_assert_cmphex(qtest_readw(qts, TYPE0(3) + 2), ==, id >> 16);
    g_assert_cmphex(qtest_readl(qts, TYPE0(1)), ==, ~0U);
    /* The type 1 window takes its bus and device from cp_pci_cfg. */
    g_assert_cmphex(qtest_readl(qts, TYPE1), ==, ~0U);
    wr(qts, CP_PCI_CFG, 3 << 11);
    g_assert_cmphex(qtest_readl(qts, TYPE1), ==, id);
    g_assert_cmpuint(probe_read(qts, TYPE0(3), 8, NULL), ==, MEMTX_ERROR);
    g_assert_cmpuint(probe_read(qts, TYPE0(3) + 2, 4, NULL), ==, MEMTX_ERROR);
    qtest_quit(qts);
}

/* The big memory window, and window 0 through its Device(x) register. */
static void test_pio_windows(void)
{
    QTestState *qts = start(CARD "1", NULL);

    place_card(qts, 1);
    qtest_writel(qts, MEM_WINDOW + CARD_BAR0 + REG_SEED, 0xcafe1234);
    /* Device 0's window is 2 MiB, so bit 0 of its offset is dropped. */
    wr(qts, CP_DEVICE(0), 0x1003);
    g_assert_cmphex(qtest_readl(qts, BASE + 0x200000 + REG_SEED), ==,
                    0xcafe1234);
    g_assert_cmphex(qtest_readl(qts, BASE + 0xa00000 + REG_SEED), ==,
                    0xcafe1234);
    /* Device 2's is 1 MiB. */
    wr(qts, CP_DEVICE(2), 0x1002);
    g_assert_cmphex(qtest_readl(qts, BASE + 0x600000 + REG_SEED), ==,
                    0xcafe1234);
    qtest_quit(qts);
}

static void test_dma_forms(void)
{
    QTestState *qts = start(CARD "1", NULL);
    uint64_t v;

    place_card(qts, 1);
    /* 64-bit direct: a memory cycle in 63:60; the attributes are ignored. */
    g_assert_cmpuint(card_dma(qts, 0x1100000000300000ULL, 7), ==, MEMTX_OK);
    v = ram_q(qts, 0x300000);
    g_assert_cmphex(v, !=, 0);
    /* 32-bit direct, through the direct map register at zero. */
    g_assert_cmpuint(card_dma(qts, 0x80301000, 7), ==, MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x301000), ==, v);
    /* Mapped, at both page sizes; an entry without its valid bit refuses. */
    wr(qts, ATE(5), 0x302000 | 1);
    g_assert_cmpuint(card_dma(qts, 0x40005010, 7), ==, MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x302010), ==, v);
    wr(qts, CP_CONTROL, PAGE_16K);
    wr(qts, ATE(5), 0x304000 | 1);
    g_assert_cmpuint(card_dma(qts, 0x40000000 + 5 * 0x4000 + 0x3010, 7), ==,
                     MEMTX_OK);
    g_assert_cmphex(ram_q(qts, 0x307010), ==, v);
    g_assert_cmpuint(card_dma(qts, 0x40000000 + 6 * 0x4000, 7), !=, MEMTX_OK);
    g_assert_cmpuint(log_count("no valid map entry"), >, 0);
    /* No form: too low, and a 64-bit command type nothing names. */
    g_assert_cmpuint(card_dma(qts, 0x300000, 7), !=, MEMTX_OK);
    g_assert_cmpuint(card_dma(qts, 0x2000000000300000ULL, 7), !=, MEMTX_OK);
    qtest_quit(qts);
}

/* Device 2's INTA is pin 1 and its INTB pin 5: @spec picks, @pin results. */
static void check_pin(const char *spec, unsigned pin)
{
    QTestState *qts = start(spec, NULL);
    const uint64_t vector = 0x41ULL << 56;
    /* The word stored is the vector alone, in bits 7:0. */
    const uint64_t sent = 0x41;

    place_card(qts, 2);
    for (unsigned n = 0; n < 8; n++) {
        wr(qts, CP_INT_ADDR(n), vector | (0x300000 + n * 0x100));
    }
    /* Masked, a pin only shows in the status; enabling it then interrupts. */
    card_pin(qts, true);
    g_assert_cmphex(rd(qts, CP_INT_STATUS), ==, 1 << pin);
    g_assert_cmphex(ram_q(qts, 0x300000 + pin * 0x100), ==, 0);
    wr(qts, CP_INT_ENABLE, 0xff);
    for (unsigned n = 0; n < 8; n++) {
        g_assert_cmphex(ram_q(qts, 0x300000 + n * 0x100), ==,
                        n == pin ? sent : 0);
    }
    /* Forced: with the pin only while it is high, always whatever it is. */
    ram_wq(qts, 0x300000 + pin * 0x100, 0);
    wr(qts, CP_FORCE_PIN(pin), 1);
    g_assert_cmphex(ram_q(qts, 0x300000 + pin * 0x100), ==, sent);
    card_pin(qts, false);
    g_assert_cmphex(rd(qts, CP_INT_STATUS), ==, 0);
    ram_wq(qts, 0x300000 + pin * 0x100, 0);
    wr(qts, CP_FORCE_PIN(pin), 1);
    g_assert_cmphex(ram_q(qts, 0x300000 + pin * 0x100), ==, 0);
    wr(qts, CP_FORCE_ALWAYS(pin), 1);
    g_assert_cmphex(ram_q(qts, 0x300000 + pin * 0x100), ==, sent);
    /* A new assertion stores again. */
    ram_wq(qts, 0x300000 + pin * 0x100, 0);
    card_pin(qts, true);
    g_assert_cmphex(ram_q(qts, 0x300000 + pin * 0x100), ==, sent);
    qtest_quit(qts);
}

/* A pin with no destination in cp_int_addr stores nothing and is logged. */
static void test_interrupt_needs_a_destination(void)
{
    QTestState *qts = start(CARD "2", NULL);

    place_card(qts, 2);
    /* Device 2's INTA is pin 1: a vector, but no address to store it at. */
    wr(qts, CP_INT_ADDR(1), 0x41ULL << 56);
    wr(qts, CP_INT_ENABLE, 0xff);
    card_pin(qts, true);
    g_assert_cmpuint(log_count("has no destination"), ==, 1);
    g_assert_cmphex(ram_q(qts, 0), ==, 0);
    qtest_quit(qts);
}

static void test_interrupts(void)
{
    check_pin(CARD "2", 1);
    check_pin(CARD "2,interrupt-pin=2", 5);
}

int main(int argc, char **argv)
{
    GError *err = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    if (!qtest_has_machine("x-tiocp-test")) {
        g_test_message("x-tiocp-test is not built in");
        return 0;
    }
    tmp_dir = g_dir_make_tmp("sgi-tiocp-test-XXXXXX", &err);
    g_assert_no_error(err);
    qtest_add_func("/sgi-tiocp/registers", test_registers);
    qtest_add_func("/sgi-tiocp/internal-rams", test_internal_rams);
    qtest_add_func("/sgi-tiocp/revision", test_revision);
    qtest_add_func("/sgi-tiocp/pci/config-cycles", test_config_cycles);
    qtest_add_func("/sgi-tiocp/pci/pio-windows", test_pio_windows);
    qtest_add_func("/sgi-tiocp/dma/forms", test_dma_forms);
    qtest_add_func("/sgi-tiocp/interrupts", test_interrupts);
    qtest_add_func("/sgi-tiocp/interrupts/needs-a-destination",
                   test_interrupt_needs_a_destination);
    ret = g_test_run();
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
    return ret;
}
