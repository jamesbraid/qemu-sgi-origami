/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The sgi-dm8 ac97 variant behind a ti-pci2050 on a PIC head, driven through
 * short window 0 with the PIC's byte rule; sgi-dm8-test has the registers.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"
#include "sgi-migrate.h"
#include "hw/pci/pci_regs.h"

#define BASE            0x100000000000ULL
#define TARGET          0x20000000ULL
#define BRIDGE_CFG      (BASE + 0x20000 + 2 * 0x1000)
#define TYPE1_SELECT    (BASE + 0xc8)
#define TYPE1_CFG       (BASE + 0x28000)
#define DEVICE_REG(n)   (BASE + 0x200 + (n) * 8)
#define SWAP_BIT        (1U << 19)
/* The processor's view of the head, where the byte rule applies. */
#define CPU_BASE        (BASE + 0x100000000ULL)
#define WINDOW0         (CPU_BASE + 0x200000)
#define PIC_CHILD       "/machine/peripheral/fabric/pic"

#define SEC_BUS         2
#define CCS_BAR         0x1000
#define MT_BAR          0x1080
#define MT              0x80

#define DMA_ADDR        0x80001000U
#define RAM_BUFFER      0x1000
#define PATH            "/machine/peripheral/dm8"

static QTestState *start_at(unsigned secondary_device, const char *extra)
{
    return qtest_initf("-M none -cpu R10000 -S -d unimp,guest_errors %s "
        "-device sgi-xio-test-target,id=fabric,size=65536,pic-peer=on,"
        "pic-runtime-profile=on,pic-linked=off,pic-bedrock-interrupts=off "
        "-device ti-pci2050,id=br,bus=pic-head-0.0,addr=2 "
        "-audiodev none,id=a "
        "-device sgi-dm8,id=dm8,bus=br,addr=%u,audiodev=a,variant=ac97",
        extra, secondary_device);
}

static QTestState *start_device(unsigned secondary_device, const char *extra)
{
    QTestState *qts = start_at(secondary_device, extra);

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 1, BASE);
    qtest_sysbus_mmio_map(qts, PIC_CHILD, 0, CPU_BASE);
    return qts;
}

static QTestState *start(const char *extra)
{
    return start_device(2, extra);
}

/* ---- accessors ---------------------------------------------------------- */

static uint32_t cfg_l(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, TYPE1_CFG + off);
}

static void cfg_wl(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, TYPE1_CFG + off, v);
}

static uint8_t rb(QTestState *qts, unsigned off)
{
    return qtest_readb(qts, WINDOW0 + CCS_BAR + (off ^ 3));
}

static uint16_t rw(QTestState *qts, unsigned off)
{
    return qtest_readw(qts, WINDOW0 + CCS_BAR + (off ^ 2));
}

static uint32_t rl(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, WINDOW0 + CCS_BAR + off);
}

static void wb(QTestState *qts, unsigned off, uint8_t v)
{
    qtest_writeb(qts, WINDOW0 + CCS_BAR + (off ^ 3), v);
}

static void ww(QTestState *qts, unsigned off, uint16_t v)
{
    qtest_writew(qts, WINDOW0 + CCS_BAR + (off ^ 2), v);
}

static void wl(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, WINDOW0 + CCS_BAR + off, v);
}

static uint64_t prop(QTestState *qts, const char *name)
{
    QDict *r = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                         "{'path':%s,'property':%s}}", PATH, name);
    QNum *n;
    uint64_t v;

    g_assert_false(qdict_haskey(r, "error"));
    n = qobject_to(QNum, qdict_get(r, "return"));
    g_assert_true(qnum_get_try_uint(n, &v));
    qobject_unref(r);
    return v;
}

/* What a driver does: number the buses, open the bridge, map the card. */
static void map_card(QTestState *qts, unsigned secondary_device)
{
    qtest_writel(qts, BRIDGE_CFG + PCI_PRIMARY_BUS,
                 SEC_BUS << 8 | SEC_BUS << 16);
    qtest_writel(qts, BRIDGE_CFG + PCI_IO_BASE, 0x00001111);
    qtest_writel(qts, BRIDGE_CFG + PCI_COMMAND,
                 PCI_COMMAND_IO | PCI_COMMAND_MASTER);
    qtest_writeq(qts, TYPE1_SELECT, (uint64_t)SEC_BUS << 16 |
                 secondary_device << 11);
    cfg_wl(qts, PCI_BASE_ADDRESS_0, CCS_BAR | 1);
    cfg_wl(qts, PCI_BASE_ADDRESS_1, MT_BAR | 1);
    cfg_wl(qts, PCI_COMMAND, PCI_COMMAND_IO | PCI_COMMAND_MASTER);
    qtest_writeq(qts, DEVICE_REG(0), 0);
}

static bool inta(QTestState *qts)
{
    return cfg_l(qts, PCI_COMMAND) >> 16 & PCI_STATUS_INTERRUPT;
}

static void fill_playback_buffer(QTestState *qts)
{
    uint8_t buf[4096];

    /* Memory order; the head's word placement gives the card a LE dword. */
    for (unsigned i = 0; i < sizeof(buf) / 4; i++) {
        stl_be_p(buf + i * 4, 0x01000000 + i);
    }
    qtest_memwrite(qts, TARGET + RAM_BUFFER, buf, sizeof(buf));
}

/* A stereo stream of 960 dwords with an interrupt every 480. */
static void program_playback(QTestState *qts)
{
    wb(qts, MT + 0x19, 3);
    wl(qts, MT + 0x10, DMA_ADDR);
    ww(qts, MT + 0x14, 959);
    ww(qts, MT + 0x1c, 479);
}

/* ---- configuration ------------------------------------------------------ */

static void test_config_through_bridge(void)
{
    QTestState *qts = start("");

    /* Nothing answers behind the bridge until its bus is numbered. */
    qtest_writeq(qts, TYPE1_SELECT, (uint64_t)SEC_BUS << 16 | 2 << 11);
    g_assert_cmphex(cfg_l(qts, PCI_VENDOR_ID), ==, 0xffffffff);
    map_card(qts, 2);

    g_assert_cmphex(cfg_l(qts, PCI_VENDOR_ID), ==, 0x17241412);
    /* Revision 1, class 0401. */
    g_assert_cmphex(cfg_l(qts, PCI_CLASS_REVISION), ==, 0x04010001);
    /* The ac97 variant's default subsystem pair. */
    g_assert_cmphex(cfg_l(qts, PCI_SUBSYSTEM_VENDOR_ID), ==, 0x17241412);

    /* BAR sizes: 32 and 128 bytes of I/O space. */
    cfg_wl(qts, PCI_BASE_ADDRESS_0, 0xffffffff);
    cfg_wl(qts, PCI_BASE_ADDRESS_1, 0xffffffff);
    g_assert_cmphex(cfg_l(qts, PCI_BASE_ADDRESS_0), ==, 0xffffffe1);
    g_assert_cmphex(cfg_l(qts, PCI_BASE_ADDRESS_1), ==, 0xffffff81);
    cfg_wl(qts, PCI_BASE_ADDRESS_0, CCS_BAR | 1);
    cfg_wl(qts, PCI_BASE_ADDRESS_1, MT_BAR | 1);

    /* Only the card's own device number answers. */
    qtest_writeq(qts, TYPE1_SELECT, (uint64_t)SEC_BUS << 16 | 4 << 11);
    g_assert_cmphex(cfg_l(qts, PCI_VENDOR_ID), ==, 0xffffffff);
    qtest_quit(qts);
}

/* ---- programmed I/O ----------------------------------------------------- */

static void test_pio_lanes(void)
{
    QTestState *qts = start("");

    map_card(qts, 2);
    /* A byte at XOR 3, a halfword at XOR 2, a dword whole. */
    g_assert_cmphex(rl(qts, 0x00), ==, 0x0000fe00);
    wb(qts, 0x01, 0xef);
    g_assert_cmphex(rl(qts, 0x00), ==, 0x0000ef00);
    g_assert_cmphex(rw(qts, 0x00), ==, 0xef00);
    g_assert_cmphex(rw(qts, 0x02), ==, 0);
    g_assert_cmphex(rb(qts, 0x01), ==, 0xef);
    ww(qts, 0x16, 0x1234);
    g_assert_cmphex(rw(qts, 0x16), ==, 0x1234);
    g_assert_cmphex(rb(qts, 0x16), ==, 0x34);
    g_assert_cmphex(rb(qts, 0x17), ==, 0x12);
    qtest_quit(qts);
}

static void test_reset_values(void)
{
    QTestState *qts = start("");

    map_card(qts, 2);
    /* No EEPROM strap, AC-link mode, codec ready once PRST# is released. */
    g_assert_cmphex(rb(qts, 0x13) & 0x80, ==, 0);
    g_assert_cmphex(rb(qts, 0x05) & 0x80, ==, 0);
    g_assert_cmphex(rb(qts, MT + 0x05) & 0x08, ==, 0x08);
    /* Reset masks every source. */
    g_assert_cmphex(rb(qts, MT + 0x00), ==, 0);
    g_assert_cmphex(rb(qts, MT + 0x03), ==, 0xff);
    qtest_quit(qts);
}

/* The four writes and two reads the IRIX audio driver makes, with its polls. */
static void test_ac97_cycles(void)
{
    static const unsigned writes[] = { 0x18, 0x1a, 0x0e, 0x1c };
    QTestState *qts = start("");

    map_card(qts, 2);
    for (unsigned i = 0; i < ARRAY_SIZE(writes); i++) {
        wb(qts, MT + 0x04, writes[i]);
        ww(qts, MT + 0x06, 0x1100 + i);
        wb(qts, MT + 0x05, 0x20);
        g_assert_cmphex(rb(qts, MT + 0x05) & 0x30, ==, 0);
        g_assert_cmphex(rb(qts, MT + 0x05) & 0x08, ==, 0x08);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(writes); i++) {
        ww(qts, MT + 0x06, 0);
        wb(qts, MT + 0x04, writes[i]);
        wb(qts, MT + 0x05, 0x10);
        g_assert_cmphex(rb(qts, MT + 0x05) & 0x30, ==, 0);
        g_assert_cmphex(rw(qts, MT + 0x06), ==, 0x1100 + i);
    }
    /* Registers 2 and 4, the only ones read at attach, are zero. */
    for (unsigned reg = 2; reg <= 4; reg += 2) {
        wb(qts, MT + 0x04, reg);
        wb(qts, MT + 0x05, 0x10);
        g_assert_cmphex(rw(qts, MT + 0x06), ==, 0);
    }
    qtest_quit(qts);
}

/* ---- DMA and interrupts ------------------------------------------------- */

static void play_and_last_sample(unsigned secondary_device, uint32_t device1,
                                 uint32_t device2, bool bridge_master,
                                 uint32_t *last, bool *aborted)
{
    QTestState *qts = start_device(secondary_device, "");

    map_card(qts, secondary_device);
    if (!bridge_master) {
        qtest_writel(qts, BRIDGE_CFG + PCI_COMMAND, PCI_COMMAND_IO);
    }
    qtest_writeq(qts, BASE + 0x80, 0);
    qtest_writeq(qts, DEVICE_REG(1), device1);
    qtest_writeq(qts, DEVICE_REG(2), device2);
    qtest_writeq(qts, DEVICE_REG(0), 0);
    fill_playback_buffer(qts);
    program_playback(qts);
    wb(qts, MT + 0x18, 0x01);
    qtest_clock_step(qts, 5000000);
    g_assert_cmpuint(prop(qts, "dropped-frames"), ==, 0);
    *last = prop(qts, "analog-last-sample");
    *aborted = cfg_l(qts, PCI_COMMAND) >> 16 & PCI_STATUS_REC_MASTER_ABORT;
    qtest_quit(qts);
}

/* Behind a bridge the card takes head device 2's swap, not device 3's. */
static void test_dma_takes_the_bridge_slot(void)
{
    uint32_t word = 0x01000000 + 479;
    uint32_t last;
    bool aborted;

    play_and_last_sample(3, 0, SWAP_BIT, true, &last, &aborted);
    g_assert_cmphex(last, ==, word);
    g_assert_false(aborted);
    play_and_last_sample(3, SWAP_BIT, 0, true, &last, &aborted);
    g_assert_cmphex(last, ==, bswap32(word));
}

/* The bridge's bus master bit clear fails the card's DMA (SCPS053B p. 4-3). */
static void test_dma_needs_the_bridge_master_bit(void)
{
    uint32_t last;
    bool aborted;

    play_and_last_sample(2, 0, 0, false, &last, &aborted);
    g_assert_cmphex(last, ==, 0);
    g_assert_true(aborted);
}

static void test_playback_interrupt(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sgi-dm8-pic-XXXXXX", &error);
    g_autofree char *log_path = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;

    g_assert_no_error(error);
    log_path = g_build_filename(dir, "qemu.log", NULL);
    extra = g_strdup_printf("-D %s", log_path);
    qts = start(extra);
    map_card(qts, 2);
    qtest_writeq(qts, BASE + 0x80, 0);
    qtest_writeq(qts, DEVICE_REG(1), 0);
    fill_playback_buffer(qts);
    program_playback(qts);
    wb(qts, MT + 0x03, 0xfe);
    wb(qts, 0x01, 0xef);
    wb(qts, MT + 0x18, 0x01);

    qtest_clock_step(qts, 4900000);
    g_assert_false(inta(qts));
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(rb(qts, MT + 0x00), ==, 0x01);
    g_assert_true(inta(qts));
    wb(qts, MT + 0x00, 0x01);
    g_assert_false(inta(qts));
    qtest_quit(qts);

    /* INTA of secondary device 2 is INTC of head device 2: line 2 * 4 + 2. */
    g_assert_true(g_file_get_contents(log_path, &log, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(log, "head 0 PCI interrupt source 10 has no "
                                 "board wiring"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A closed bridge hides the card's registers from the processor. */
static void test_bridge_command_gates_pio(void)
{
    QTestState *qts = start("");

    map_card(qts, 2);
    g_assert_cmphex(rl(qts, 0x00), ==, 0x0000fe00);
    qtest_writel(qts, BRIDGE_CFG + PCI_COMMAND, 0);
    g_assert_cmphex(rl(qts, 0x00), ==, 0);
    qtest_writel(qts, BRIDGE_CFG + PCI_COMMAND, PCI_COMMAND_IO);
    g_assert_cmphex(rl(qts, 0x00), ==, 0x0000fe00);
    qtest_quit(qts);
}

/* ---- migration ---------------------------------------------------------- */

static void test_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sgi-dm8-pic-mig-XXXXXX", &error);
    g_autofree char *sock = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    sock = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", sock);
    from = start("");
    to = start_at(2, "-incoming defer");

    map_card(from, 2);
    qtest_writeq(from, BASE + 0x80, 0);
    qtest_writeq(from, DEVICE_REG(1), 0);
    fill_playback_buffer(from);
    program_playback(from);
    wb(from, MT + 0x03, 0xfe);
    wb(from, 0x01, 0xef);
    wb(from, MT + 0x18, 0x01);
    qtest_clock_step(from, 2000000);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    qtest_sysbus_mmio_map(to, "/machine/peripheral/fabric", 0, TARGET);
    qtest_sysbus_mmio_map(to, "/machine/peripheral/fabric", 1, BASE);
    qtest_sysbus_mmio_map(to, PIC_CHILD, 0, CPU_BASE);
    g_assert_cmpuint(rw(to, MT + 0x14), ==, rw(from, MT + 0x14));
    g_assert_cmphex(rl(to, MT + 0x10), ==, rl(from, MT + 0x10));
    g_assert_cmpuint(prop(to, "analog-frames"), ==,
                     prop(from, "analog-frames"));

    qtest_clock_step(from, 3000000);
    qtest_clock_step(to, 3000000);
    g_assert_cmphex(rb(to, MT + 0x00), ==, rb(from, MT + 0x00));
    g_assert_cmphex(rb(to, MT + 0x00), ==, 0x01);
    g_assert_true(inta(to));
    qtest_quit(from);
    qtest_quit(to);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("dm8-pic/config-through-bridge",
                   test_config_through_bridge);
    qtest_add_func("dm8-pic/pio-lanes", test_pio_lanes);
    qtest_add_func("dm8-pic/reset-values", test_reset_values);
    qtest_add_func("dm8-pic/ac97-cycles", test_ac97_cycles);
    qtest_add_func("dm8-pic/dma-takes-the-bridge-slot",
                   test_dma_takes_the_bridge_slot);
    qtest_add_func("dm8-pic/dma-needs-the-bridge-master-bit",
                   test_dma_needs_the_bridge_master_bit);
    qtest_add_func("dm8-pic/playback-interrupt", test_playback_interrupt);
    qtest_add_func("dm8-pic/bridge-command-gates-pio",
                   test_bridge_command_gates_pio);
    qtest_add_func("dm8-pic/migration", test_migration);
    return g_test_run();
}
