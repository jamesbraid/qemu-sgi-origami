/*
 * Register-contract tests for the Sonic Solutions USP audio board on a
 * Bridge test head.
 *
 * Expected values are restated from the manual page, sonic-usp.rst, not
 * shared with the device. The page rates most of them a software
 * expectation or an approximation; the tests keep the model and the page
 * in step and prove nothing about the board.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "libqos/libqos-malloc.h"
#include "libqos/pci.h"
#include "libqos/pci-sgi-bridge.h"
#include "libqtest.h"
#include "hw/pci/pci_regs.h"
#include "sgi-migrate.h"

#define SLOT            1

/* The 1 MiB window, in base address register 1. */
#define WINDOW_BAR      1
#define WINDOW_SIZE     (1 * MiB)

#define CSR             0x80000
#define CSR_FRAME0      (CSR + 0x00)
#define CSR_FRAME1      (CSR + 0x04)
#define CSR_INT_STATUS  (CSR + 0x08)
#define CSR_EEPROM      (CSR + 0x40)
#define CSR_CLOCK       (CSR + 0x48)
#define CSR_SCSI_GLUE   (CSR + 0x4c)
#define CSR_SCSI_STATUS (CSR + 0x50)
#define CSR_MISC        (CSR + 0x54)
#define CSR_RESET       (CSR + 0x7c)

#define DSP_PORT(n)     (0xa0000 + 0x20 * (n))
#define DSP_ICR         0x00
#define DSP_ISR         0x08
#define SCSI_REG(n)     (0xa0080 + 4 * (n))
#define EPROM(n)        (0xe0000 + 4 * (n))

typedef struct Board {
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev;
    QPCIBar bar;
    uint64_t barsize;
    char *log;
} Board;

static QGuestAllocator alloc;

static Board board_start(const char *extra, bool logging)
{
    Board b = { 0 };

    qpci_sgi_bridge_alloc_init(&alloc, 0);
    if (logging) {
        int fd = g_file_open_tmp("sgi-sonic-usp-XXXXXX.log", &b.log, NULL);

        g_assert_cmpint(fd, >=, 0);
        close(fd);
    }
    b.qts = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                        "-device sgi-sonic-usp,id=usp,bus=pci,addr=%d %s%s%s",
                        SLOT, logging ? "-d unimp,guest_errors -D " : "",
                        b.log ?: "", extra);
    b.bus = qpci_init_sgi_bridge(b.qts, &alloc);
    return b;
}

static void board_enable(Board *b)
{
    b->dev = qpci_device_find(b->bus, QPCI_DEVFN(SLOT, 0));
    g_assert_nonnull(b->dev);
    b->bar = qpci_iomap(b->dev, WINDOW_BAR, &b->barsize);
    qpci_device_enable(b->dev);
}

static void board_quit(Board *b)
{
    g_free(b->dev);
    qpci_free_sgi_bridge(b->bus);
    qtest_quit(b->qts);
    alloc_destroy(&alloc);
    if (b->log) {
        unlink(b->log);
        g_free(b->log);
    }
}

static uint32_t rd(Board *b, uint64_t off)
{
    return qpci_io_readl(b->dev, b->bar, off);
}

static void wr(Board *b, uint64_t off, uint32_t val)
{
    qpci_io_writel(b->dev, b->bar, off, val);
}

/* Whether the emulator's log has said @needle. */
static bool logged(Board *b, const char *needle)
{
    g_autofree char *text = NULL;

    g_assert_true(g_file_get_contents(b->log, &text, NULL, NULL));
    return strstr(text, needle) != NULL;
}

/*
 * Identity: the vendor and device the driver registers for. The class,
 * subsystem and revision are the model's choice (the page rates them
 * *approximation*), the interrupt pin follows interrupt line A.
 */
static void test_identity(void)
{
    Board b = board_start("", false);

    b.dev = qpci_device_find(b.bus, QPCI_DEVFN(SLOT, 0));
    g_assert_nonnull(b.dev);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_VENDOR_ID), ==, 0x1263);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_DEVICE_ID), ==, 0x00c9);
    g_assert_cmphex(qpci_config_readl(b.dev, PCI_CLASS_REVISION), ==,
                    0x04800000);
    g_assert_cmphex(qpci_config_readb(b.dev, PCI_HEADER_TYPE), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_VENDOR_ID), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_ID), ==, 0);
    g_assert_cmphex(qpci_config_readb(b.dev, PCI_INTERRUPT_PIN), ==, 1);
    /* Only function 0 answers. */
    g_assert_null(qpci_device_find(b.bus, QPCI_DEVFN(SLOT, 1)));
    board_quit(&b);
}

/*
 * Base address registers: space 9, the driver's window, is BAR1 and 1 MiB.
 * BAR0 is the model's choice: not implemented, so it sizes to zero.
 */
static void test_bars(void)
{
    Board b = board_start("", false);
    uint32_t value;

    b.dev = qpci_device_find(b.bus, QPCI_DEVFN(SLOT, 0));
    qpci_config_writel(b.dev, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(b.dev, PCI_BASE_ADDRESS_0), ==, 0);
    qpci_config_writel(b.dev, PCI_BASE_ADDRESS_1, 0xffffffff);
    value = qpci_config_readl(b.dev, PCI_BASE_ADDRESS_1);
    /* 32-bit memory, not prefetchable, 1 MiB. */
    g_assert_cmphex(value & 0xf, ==, 0);
    g_assert_cmphex(value & ~0xfu, ==, (uint32_t)-WINDOW_SIZE);
    for (unsigned int i = 2; i < 6; i++) {
        qpci_config_writel(b.dev, PCI_BASE_ADDRESS_0 + 4 * i, 0xffffffff);
        g_assert_cmphex(qpci_config_readl(b.dev, PCI_BASE_ADDRESS_0 + 4 * i),
                        ==, 0);
    }
    board_quit(&b);
}

/*
 * Each control block register holds one byte in bits 31:24 and the bytes do
 * not alias. Bits 23:0 read zero, and a write to them is dropped.
 */
static void test_control_block(void)
{
    static const uint32_t regs[] = {
        CSR_FRAME0, CSR_FRAME1, CSR_CLOCK, CSR_SCSI_GLUE, CSR_MISC,
        CSR_RESET,
    };
    Board b = board_start("", true);

    board_enable(&b);
    g_assert_cmpuint(b.barsize, ==, WINDOW_SIZE);
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        g_assert_cmphex(rd(&b, regs[i]), ==, 0);
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        wr(&b, regs[i], (uint32_t)(0x10 + 0x11 * i) << 24);
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        g_assert_cmphex(rd(&b, regs[i]), ==, (uint32_t)(0x10 + 0x11 * i) << 24);
    }
    /* The driver's interrupt handler stores 32 bits of zero. */
    wr(&b, CSR_MISC, 0);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0);
    g_assert_cmphex(rd(&b, CSR_CLOCK), ==, 0x32000000);
    /* A low-order bit in a write is dropped. */
    wr(&b, CSR_MISC, 0x01ffffff);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0x01000000);
    g_assert_true(logged(&b, "bits 23:0 of a control block register"));
    board_quit(&b);
}

/*
 * Interrupt status reads zero, since no source exists to set the SCSI bit,
 * and is read only. The EEPROM word, the SCSI status and the offsets
 * between registers are not modelled: they read zero, keep nothing and
 * leave a log line.
 */
static void test_control_block_unmodelled(void)
{
    static const uint32_t regs[] = {
        CSR_INT_STATUS, CSR_EEPROM, CSR_SCSI_STATUS, CSR + 0x0c, CSR + 0x44,
        CSR + 0x78,
    };
    Board b = board_start("", true);

    board_enable(&b);
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        wr(&b, regs[i], 0xff000000);
        g_assert_cmphex(rd(&b, regs[i]), ==, 0);
    }
    g_assert_true(logged(&b, "write to the read-only interrupt status"));
    g_assert_true(logged(&b, "read of unmodelled interrupt status"));
    g_assert_true(logged(&b, "write of unmodelled control block register, "
                         "window offset 0x80040"));
    g_assert_true(logged(&b, "read of unmodelled control block register, "
                         "window offset 0x80050"));
    board_quit(&b);
}

/* A reset write that would reach the DSPs or the SCSI controller says so. */
static void test_reset_control(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    wr(&b, CSR_RESET, 0x02000000);
    g_assert_false(logged(&b, "DSP or SCSI controller reset"));
    wr(&b, CSR_RESET, 0x07000000);
    g_assert_true(logged(&b, "DSP or SCSI controller reset"));
    g_assert_cmphex(rd(&b, CSR_RESET), ==, 0x07000000);
    board_quit(&b);
}

/*
 * The DSP host ports, the SCSI controller, the EPROM window and the
 * regions the page leaves unknown are not modelled. A read returns zero,
 * which fails the library's check that a DSP is ready (ISR must read 0x06);
 * a write keeps nothing.
 */
static void test_unmodelled_window(void)
{
    static const uint32_t unknown[] = {
        0x00000, 0x20000, 0x40000, 0x60000, 0xc0000, 0x80080, 0xa00c0,
        0xffffc,
    };
    Board b = board_start("", true);

    board_enable(&b);
    for (unsigned int n = 0; n < 4; n++) {
        wr(&b, DSP_PORT(n) + DSP_ICR, 0x10000000);
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_ICR), ==, 0);
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_ISR), ==, 0);
    }
    for (unsigned int n = 0; n < 15; n++) {
        wr(&b, SCSI_REG(n), 0x55000000);
        g_assert_cmphex(rd(&b, SCSI_REG(n)), ==, 0);
    }
    wr(&b, EPROM(0), 0xaa000000);
    g_assert_cmphex(rd(&b, EPROM(0)), ==, 0);
    g_assert_cmphex(rd(&b, EPROM(0x1000)), ==, 0);
    for (unsigned int i = 0; i < G_N_ELEMENTS(unknown); i++) {
        wr(&b, unknown[i], 0x77000000);
        g_assert_cmphex(rd(&b, unknown[i]), ==, 0);
    }
    g_assert_true(logged(&b, "read of unmodelled DSP host port, window "
                         "offset 0xa0028"));
    g_assert_true(logged(&b, "write of unmodelled SCSI controller register, "
                         "window offset 0xa0080"));
    g_assert_true(logged(&b, "read of unmodelled EPROM window, window "
                         "offset 0xe0000"));
    g_assert_true(logged(&b, "read of unmodelled window region, window "
                         "offset 0x20000"));
    board_quit(&b);
}

/*
 * The window answers 32-bit accesses only; a narrower one is refused and
 * logged, and leaves the register alone.
 */
static void test_narrow_access(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    wr(&b, CSR_MISC, 0x01000000);
    qpci_io_writeb(b.dev, b.bar, CSR_MISC + 3, 0);
    qpci_io_writew(b.dev, b.bar, CSR_MISC + 2, 0);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0x01000000);
    /* The Bridge reports the refused cycle; the register never saw it. */
    g_assert_true(logged(&b, "in a base address register of sgi-sonic-usp, "
                         "whose model decodes nothing there"));
    board_quit(&b);
}

/* A system reset clears the control block. */
static void test_reset(void)
{
    Board b = board_start("", false);
    uint32_t base;

    board_enable(&b);
    wr(&b, CSR_MISC, 0x01000000);
    wr(&b, CSR_CLOCK, 0x42000000);
    base = qpci_config_readl(b.dev, PCI_BASE_ADDRESS_1);
    qtest_system_reset(b.qts);
    /* Reset also clears the decode: put the window back before reading. */
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_COMMAND), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_VENDOR_ID), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_ID), ==, 0);
    qpci_config_writel(b.dev, PCI_BASE_ADDRESS_1, base);
    qpci_device_enable(b.dev);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0);
    g_assert_cmphex(rd(&b, CSR_CLOCK), ==, 0);
    board_quit(&b);
}

/* The control block crosses a migration. */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sonic-usp-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Board from = board_start("", false), to = { 0 };
    g_autofree char *incoming = g_strdup_printf("-incoming %s", uri);

    board_enable(&from);
    wr(&from, CSR_MISC, 0x01000000);
    wr(&from, CSR_FRAME1, 0x5a000000);

    to.qts = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-sonic-usp,id=usp,bus=pci,addr=%d %s",
                         SLOT, incoming);
    qtest_qmp_assert_success(from.qts, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    sgi_migrate_resume(to.qts);
    to.dev = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 0));
    g_assert_nonnull(to.dev);
    to.bar = from.bar;                  /* the config space says where */

    g_assert_cmphex(qpci_config_readw(to.dev, PCI_DEVICE_ID), ==, 0x00c9);
    g_assert_cmphex(rd(&to, CSR_MISC), ==, 0x01000000);
    g_assert_cmphex(rd(&to, CSR_FRAME1), ==, 0x5a000000);
    g_assert_cmphex(rd(&to, CSR_FRAME0), ==, 0);

    g_free(from.dev);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.dev);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/sgi-sonic-usp/identity", test_identity);
    qtest_add_func("/sgi-sonic-usp/bars", test_bars);
    qtest_add_func("/sgi-sonic-usp/control-block", test_control_block);
    qtest_add_func("/sgi-sonic-usp/control-block-unmodelled",
                   test_control_block_unmodelled);
    qtest_add_func("/sgi-sonic-usp/reset-control", test_reset_control);
    qtest_add_func("/sgi-sonic-usp/unmodelled-window", test_unmodelled_window);
    qtest_add_func("/sgi-sonic-usp/narrow-access", test_narrow_access);
    qtest_add_func("/sgi-sonic-usp/reset", test_reset);
    qtest_add_func("/sgi-sonic-usp/migration", test_migration);
    return g_test_run();
}
