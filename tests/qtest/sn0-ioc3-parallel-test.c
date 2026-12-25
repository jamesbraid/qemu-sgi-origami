/*
 * IOC3 parallel-port tests: four DMA bytes at main-block 0x80 and the
 * byte-wide IEEE-1284/ECP file at SuperIO 0x20150. Both must be mapped for
 * an attached driver to transfer data. IRIX probes the extended-control
 * reset value; it must report transmit FIFO empty and not full or the driver
 * never attaches. Console boot does not exercise the port.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-test.h"
#include "qobject/qdict.h"

/* I/O space, and the chip's window inside the console widget. */
#define CONSOLE_WIDGET  8
#define BRIDGE_DEVICE2  0x600000
#define BRIDGE_DEVICE3  0x700000
#define IOC3_BASE       (SPACE_IO + ((uint64_t)CONSOLE_WIDGET << 24) + \
                         BRIDGE_DEVICE2)
#define FUEL_WIDGET     15
#define FUEL_IOC3_BASE  (SPACE_IO + ((uint64_t)FUEL_WIDGET << 24) + \
                         0x800000)
#define FUEL_PCI_CFG    (SPACE_IO + ((uint64_t)FUEL_WIDGET << 24) + \
                         0x020000 + 4 * 0x1000)
#define FUEL_BRIDGE_DEVICE4 (SPACE_IO + ((uint64_t)FUEL_WIDGET << 24) + \
                             0x200 + 4 * 8 + 4)
#define TEST_IOC3_BASE  (SPACE_IO + ((uint64_t)CONSOLE_WIDGET << 24) + \
                         BRIDGE_DEVICE3)

/*
 * A guest's bus scan: assign the controller a PCI address, let it master
 * the bus so its DMA engines can reach memory, and aim the bridge's device
 * window at it. The XIO-side offset stays fixed.
 */
#define BRIDGE_BASE     (SPACE_IO + ((uint64_t)CONSOLE_WIDGET << 24))
#define REG_DATA        4         /* registers sit at a slot's upper half */
#define BRIDGE_CFG0     0x020000
#define CFG0_DEVICE_STRIDE 0x1000
#define CFG0(device)    (BRIDGE_BASE + BRIDGE_CFG0 + \
                         (device) * CFG0_DEVICE_STRIDE)
#define BRIDGE_DEVICE(n) (BRIDGE_BASE + 0x200 + 8 * (n) + REG_DATA)

#define PCI_IOC3_DEVICE  2
#define TEST_IOC3_DEVICE 3
#define IOC3_PCI_MMIO    0x10000000u
#define TEST_IOC3_PCI_MMIO 0x18000000u

#define PCI_SUBSYSTEM    0x2c

static void sn0_ioc3_attach(QTestState *qts)
{
    qtest_writel(qts, CFG0(PCI_IOC3_DEVICE) + PCI_BAR0, IOC3_PCI_MMIO);
    qtest_writel(qts, CFG0(PCI_IOC3_DEVICE) + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, BRIDGE_DEVICE(PCI_IOC3_DEVICE),
                 DEV_MEMORY_SPACE | (IOC3_PCI_MMIO >> 20));
    /* Direct PCI DMA targets RAM without the reset 512 MB step. */
    qtest_writel(qts, BRIDGE_BASE + 0x80 + REG_DATA, 0);
}

static void test_ioc3_attach(QTestState *qts)
{
    qtest_writel(qts, CFG0(TEST_IOC3_DEVICE) + PCI_BAR0,
                 TEST_IOC3_PCI_MMIO);
    qtest_writel(qts, CFG0(TEST_IOC3_DEVICE) + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, BRIDGE_DEVICE(TEST_IOC3_DEVICE),
                 DEV_MEMORY_SPACE | (TEST_IOC3_PCI_MMIO >> 20));
}

/*
 * The chip's interrupt block, where the port's four sources live: its
 * service interrupt at bit 18, one per DMA context above that, then the
 * DMA fault.
 */
#define INT_STATUS       (IOC3_BASE + 0x01c)
#define INT_PAR_SERVICE  (1u << 18)
#define INT_PAR_CONTEXT_A (1u << 19)
#define INT_PAR_CONTEXT_B (1u << 20)
#define INT_PAR_ERROR    (1u << 21)
#define INT_PARALLEL     (INT_PAR_SERVICE | INT_PAR_CONTEXT_A | \
                          INT_PAR_CONTEXT_B | INT_PAR_ERROR)

/* The DMA register block, four bytes to a register, in the main block. */
#define PAR_DMA          (IOC3_BASE + 0x080)
#define DMA_A_ADDR_HI    (PAR_DMA + 0x00)
#define DMA_A_ADDR_LO    (PAR_DMA + 0x04)
#define DMA_A_COUNT      (PAR_DMA + 0x08)
#define DMA_CONTROL      (PAR_DMA + 0x0c)
#define DMA_B_ADDR_HI    (PAR_DMA + 0x10)
#define DMA_B_ADDR_LO    (PAR_DMA + 0x14)
#define DMA_B_COUNT      (PAR_DMA + 0x18)

/* A context's count and control: 17 count bits, then arm and last. */
#define COUNT_MASK       0x0001ffffu
#define COUNT_ARM        (1u << 30)
#define COUNT_LAST       (1u << 31)

/* The shared control register: six status bits, then the engine's own. */
#define DMA_A_ARMED      (1u << 0)
#define DMA_A_LAST       (1u << 1)
#define DMA_A_BUSY       (1u << 2)
#define DMA_B_ARMED      (1u << 3)
#define DMA_B_LAST       (1u << 4)
#define DMA_B_BUSY       (1u << 5)
#define DMA_FROM_PERIPHERAL (1u << 29)
#define DMA_RESET        (1u << 30)
#define DMA_ENABLE       (1u << 31)

/* The byte-wide ECP register file, inside the SuperIO window. */
#define PAR_ECP          (IOC3_BASE + 0x20150)
#define ECP_DATA         (PAR_ECP + 0x00)
#define ECP_STATUS       (PAR_ECP + 0x01)
#define ECP_CONTROL      (PAR_ECP + 0x02)
#define ECP_FIFO         (PAR_ECP + 0x08)
#define ECP_CONFIG_B     (PAR_ECP + 0x09)
#define ECP_EXTENDED     (PAR_ECP + 0x0a)
#define FUEL_ECP_STATUS (FUEL_IOC3_BASE + 0x20151)
#define FUEL_ECP_FIFO   (FUEL_IOC3_BASE + 0x20158)
#define FUEL_ECP_CONFIG_B (FUEL_IOC3_BASE + 0x20159)
#define FUEL_ECP_EXTENDED (FUEL_IOC3_BASE + 0x2015a)

/* Extended control: two status bits, three control bits, then the mode. */
#define ECR_FIFO_EMPTY   (1u << 0)
#define ECR_FIFO_FULL    (1u << 1)
#define ECR_SERVICE_INT  (1u << 2)
#define ECR_DMA_ENABLE   (1u << 3)
#define ECR_NFAULT_INT   (1u << 4)
#define ECR_MODE_SHIFT   5
#define ECR_MODE(m)      ((uint8_t)((m) << ECR_MODE_SHIFT))

#define MODE_COMPAT       0    /* compatibility, no FIFO (reset mode) */
#define MODE_BYTE         1
#define MODE_COMPAT_FIFO  2    /* what the driver selects for itself */
#define MODE_ECP          3
#define MODE_TEST         6
#define MODE_CONFIG       7

#define TL16_ECP_CONTROL  (TEST_IOC3_BASE + 0x20152)
#define TL16_ECP_FIFO     (TEST_IOC3_BASE + 0x20158)
#define TL16_ECP_CONFIG_B (TEST_IOC3_BASE + 0x20159)
#define TL16_ECP_EXTENDED (TEST_IOC3_BASE + 0x2015a)

static QTestState *tl16_parallel_start(const char *extra)
{
    QTestState *qts = qtest_initf("-M origin200 "
                                 "-device sgi-ioc3,addr=3,subsystem-id=0xc303 "
                                 "-global sgi-ioc3-parallel.parallel-part=1 "
                                 "-global sgi-ioc3-parallel.fifo-depth=16 %s",
                                 extra);

    test_ioc3_attach(qts);
    return qts;
}

static void test_tl16_fifo_wraps_and_overruns(const void *data)
{
    QTestState *qts = tl16_parallel_start("");
    unsigned int i;

    qtest_writeb(qts, TL16_ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_readb(qts, TL16_ECP_FIFO);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    for (i = 0; i < 15; i++) {
        qtest_writeb(qts, TL16_ECP_FIFO, 0x40 + i);
        g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                        ECR_MODE(MODE_TEST));
    }
    qtest_writeb(qts, TL16_ECP_FIFO, 0x4f);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);
    for (i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(qts, TL16_ECP_FIFO), ==, 0x40 + i);
    }
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);

    for (i = 0; i < 16; i++) {
        qtest_writeb(qts, TL16_ECP_FIFO, 0x40 + i);
    }
    for (i = 0; i < 16; i++) {
        qtest_writeb(qts, TL16_ECP_FIFO, 0x50 + i);
        g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                        ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);
    }
    for (i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(qts, TL16_ECP_FIFO), ==, 0x50 + i);
    }
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_writeb(qts, TL16_ECP_FIFO, 0x99);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST));
    qtest_system_reset(qts);
    test_ioc3_attach(qts);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==, ECR_FIFO_EMPTY);
    qtest_writeb(qts, TL16_ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_readb(qts, TL16_ECP_FIFO);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_quit(qts);
}

static void test_tl16_configuration_is_read_only(const void *data)
{
    QTestState *qts = tl16_parallel_start("");

    qtest_writeb(qts, TL16_ECP_EXTENDED, ECR_MODE(MODE_CONFIG));
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_CONFIG_B) & 0xbf, ==, 0x0b);
    qtest_writeb(qts, TL16_ECP_FIFO, 0xa5);
    qtest_writeb(qts, TL16_ECP_CONFIG_B, 0x55);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_CONFIG_B) & 0xbf, ==, 0x0b);
    qtest_quit(qts);
}

/* The TL16PIR552 resets its control register to 0xc0; a generic port to 0. */
static void test_tl16_control_resets_to_0xc0(const void *data)
{
    QTestState *qts = tl16_parallel_start("");

    g_assert_cmphex(qtest_readb(qts, TL16_ECP_CONTROL), ==, 0xc0);
    qtest_writeb(qts, TL16_ECP_CONTROL, 0x0b);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_CONTROL), ==, 0x0b);
    qtest_system_reset(qts);
    test_ioc3_attach(qts);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_CONTROL), ==, 0xc0);
    qtest_quit(qts);

    qts = qtest_init("-M origin200");
    sn0_ioc3_attach(qts);
    g_assert_cmphex(qtest_readb(qts, ECP_CONTROL), ==, 0);
    qtest_quit(qts);
}

static void test_tl16_fifo_survives_savevm_loadvm(const void *data)
{
    g_autofree char *tmpdir = NULL;
    g_autofree char *image = NULL;
    g_autofree char *drive = NULL;
    g_autofree char *args = NULL;
    GError *err = NULL;
    QTestState *qts;
    char *hmp_ret;

    if (!have_qemu_img()) {
        g_test_skip("QTEST_QEMU_IMG not set; cannot create snapshot storage");
        return;
    }

    tmpdir = g_dir_make_tmp("tl16-parallel-fifo-XXXXXX", &err);
    g_assert_no_error(err);
    image = g_build_filename(tmpdir, "state.qcow2", NULL);
    g_assert(mkimg(image, "qcow2", 128));
    drive = g_strdup_printf("-drive file=%s,format=qcow2,if=none", image);
    qts = tl16_parallel_start(drive);
    qtest_writeb(qts, TL16_ECP_EXTENDED, ECR_MODE(MODE_TEST));
    qtest_writeb(qts, TL16_ECP_FIFO, 0xa5);
    qtest_writeb(qts, TL16_ECP_FIFO, 0x5a);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_FIFO), ==, 0xa5);
    hmp_ret = qtest_hmp(qts, "savevm tl16-fifo");
    g_assert_nonnull(hmp_ret);
    g_assert_null(strstr(hmp_ret, "Error:"));
    g_free(hmp_ret);
    qtest_quit(qts);

    args = g_strdup_printf("%s -loadvm tl16-fifo", drive);
    qts = tl16_parallel_start(args);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_FIFO), ==, 0x5a);
    g_assert_cmphex(qtest_readb(qts, TL16_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(image), ==, 0);
    g_assert_cmpint(g_rmdir(tmpdir), ==, 0);
}

static void test_parallel_part_must_match_when_loading(const void *data)
{
    g_autofree char *tmpdir = NULL;
    g_autofree char *image = NULL;
    g_autofree char *drive = NULL;
    g_autofree char *args = NULL;
    GError *err = NULL;
    QTestState *qts;
    char *hmp_ret;

    if (!have_qemu_img()) {
        g_test_skip("QTEST_QEMU_IMG not set; cannot create snapshot storage");
        return;
    }

    tmpdir = g_dir_make_tmp("parallel-part-XXXXXX", &err);
    g_assert_no_error(err);
    image = g_build_filename(tmpdir, "state.qcow2", NULL);
    g_assert(mkimg(image, "qcow2", 128));
    drive = g_strdup_printf("-drive file=%s,format=qcow2,if=none", image);
    args = g_strdup_printf("-M origin200 "
                           "-device sgi-ioc3,addr=3,subsystem-id=0xc303 "
                           "-global "
                           "sgi-ioc3-parallel.fifo-depth=16 %s", drive);
    qts = qtest_init(args);
    test_ioc3_attach(qts);
    hmp_ret = qtest_hmp(qts, "savevm parallel-part");
    g_assert_nonnull(hmp_ret);
    g_assert_null(strstr(hmp_ret, "Error:"));
    g_free(hmp_ret);
    qtest_quit(qts);

    g_free(args);
    args = g_strdup_printf("-M origin200 "
                           "-device sgi-ioc3,addr=3,subsystem-id=0xc303 "
                           "-global "
                           "sgi-ioc3-parallel.fifo-depth=16 -global "
                           "sgi-ioc3-parallel.parallel-part=1 %s", drive);
    qts = qtest_init(args);
    hmp_ret = qtest_hmp(qts, "loadvm parallel-part");
    g_assert_nonnull(hmp_ret);
    g_assert_nonnull(strstr(hmp_ret, "Error:"));
    g_free(hmp_ret);
    qtest_quit(qts);

    g_assert_cmpint(g_unlink(image), ==, 0);
    g_assert_cmpint(g_rmdir(tmpdir), ==, 0);
}

static void fuel_parallel_map(QTestState *qts)
{
    qtest_writel(qts, FUEL_PCI_CFG + PCI_BAR0, IOC3_PCI_MMIO);
    qtest_writel(qts, FUEL_PCI_CFG + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, FUEL_BRIDGE_DEVICE4,
                 DEV_MEMORY_SPACE | (IOC3_PCI_MMIO >> 20));
}

static QTestState *fuel_parallel_start(char **prom_path, const char *extra)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *quoted = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("fuel-parallel-prom-XXXXXX.bin", prom_path,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    quoted = g_shell_quote(*prom_path);
    qts = qtest_initf("-M fuel,board-id-word=0x4abc,"
                      "ioc3-subsystem-id=0xc30a,"
                      "l1-type-code=0x41,"
                      "bedrock-revision=0x2 "
                      "-cpu R14000 -smp 1 -m 512M -bios %s -S %s",
                      quoted, extra);

    fuel_parallel_map(qts);
    return qts;
}

static void test_fuel_ti_fifo_wraps_and_overruns(const void *data)
{
    g_autofree char *prom_path = NULL;
    QTestState *qts = fuel_parallel_start(&prom_path, "");
    unsigned int i;

    qtest_writeb(qts, FUEL_ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_readb(qts, FUEL_ECP_FIFO);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    for (i = 0; i < 15; i++) {
        qtest_writeb(qts, FUEL_ECP_FIFO, 0x40 + i);
        g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                        ECR_MODE(MODE_TEST));
    }
    qtest_writeb(qts, FUEL_ECP_FIFO, 0x4f);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);
    for (i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(qts, FUEL_ECP_FIFO), ==, 0x40 + i);
    }
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);

    for (i = 0; i < 16; i++) {
        qtest_writeb(qts, FUEL_ECP_FIFO, 0x40 + i);
    }
    for (i = 0; i < 16; i++) {
        qtest_writeb(qts, FUEL_ECP_FIFO, 0x50 + i);
        g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                        ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);
    }
    for (i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(qts, FUEL_ECP_FIFO), ==, 0x50 + i);
    }
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_writeb(qts, FUEL_ECP_FIFO, 0x99);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST));
    qtest_system_reset(qts);
    fuel_parallel_map(qts);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==, ECR_FIFO_EMPTY);
    qtest_writeb(qts, FUEL_ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_readb(qts, FUEL_ECP_FIFO);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
}

static void test_fuel_ti_configuration_is_read_only(const void *data)
{
    g_autofree char *prom_path = NULL;
    QTestState *qts = fuel_parallel_start(&prom_path, "");

    qtest_writeb(qts, FUEL_ECP_EXTENDED, ECR_MODE(MODE_CONFIG));
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_CONFIG_B) & 0xbf, ==, 0x0b);
    qtest_writeb(qts, FUEL_ECP_FIFO, 0xa5);
    qtest_writeb(qts, FUEL_ECP_CONFIG_B, 0x55);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_CONFIG_B) & 0xbf, ==, 0x0b);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
}

static void test_ti_part_selects_fifo_capacity(const void *data)
{
    QTestState *qts = qtest_init("-M origin200 "
                                 "-global sgi-ioc3-parallel.parallel-part=1");
    unsigned int i;

    sn0_ioc3_attach(qts);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    for (i = 0; i < 16; i++) {
        qtest_writeb(qts, ECP_FIFO, i);
        g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                        ECR_MODE(MODE_TEST) |
                        (i == 15 ? ECR_FIFO_FULL : 0));
    }
    for (i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, i);
    }
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_CONFIG));
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(qts, ECP_CONFIG_B) & 0xbf, ==, 0x0b);

    qtest_quit(qts);
}

static void test_fuel_ti_fifo_survives_savevm_loadvm(const void *data)
{
    g_autofree char *tmpdir = NULL;
    g_autofree char *image = NULL;
    g_autofree char *drive = NULL;
    g_autofree char *args = NULL;
    g_autofree char *prom_path = NULL;
    GError *err = NULL;
    QTestState *qts;
    char *hmp_ret;

    if (!have_qemu_img()) {
        g_test_skip("QTEST_QEMU_IMG not set; cannot create snapshot storage");
        return;
    }

    tmpdir = g_dir_make_tmp("fuel-parallel-fifo-XXXXXX", &err);
    g_assert_no_error(err);
    image = g_build_filename(tmpdir, "state.qcow2", NULL);
    g_assert(mkimg(image, "qcow2", 128));
    drive = g_strdup_printf("-drive file=%s,format=qcow2,if=none", image);
    qts = fuel_parallel_start(&prom_path, drive);
    qtest_writeb(qts, FUEL_ECP_EXTENDED, ECR_MODE(MODE_TEST));
    qtest_writeb(qts, FUEL_ECP_FIFO, 0xa5);
    qtest_writeb(qts, FUEL_ECP_FIFO, 0x5a);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_FIFO), ==, 0xa5);
    hmp_ret = qtest_hmp(qts, "savevm fuel-fifo");
    g_assert_nonnull(hmp_ret);
    g_assert_null(strstr(hmp_ret, "Error:"));
    g_free(hmp_ret);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
    g_clear_pointer(&prom_path, g_free);

    args = g_strdup_printf("%s -loadvm fuel-fifo", drive);
    qts = fuel_parallel_start(&prom_path, args);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_FIFO), ==, 0x5a);
    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
    g_assert_cmpint(g_unlink(image), ==, 0);
    g_assert_cmpint(g_rmdir(tmpdir), ==, 0);
}

/*
 * The status register's peripheral lines. Bit 7 is the inverse of the Busy
 * pin; bits 6 to 3 are nAck, PError, Select and nFault as the pins stand.
 * A host backend reads as a ready printer: Busy low, nAck, Select and
 * nFault high, no paper error, 0xd8. A port with nothing on its connector
 * reads all five inputs high, as pull-ups would leave them, so only the
 * inverted Busy bit reads clear: 0x78.
 */
#define STATUS_NFAULT    (1u << 3)
#define STATUS_SELECT    (1u << 4)
#define STATUS_PAPER     (1u << 5)
#define STATUS_NACK      (1u << 6)
#define STATUS_BUSY      (1u << 7)
#define STATUS_READY     (STATUS_BUSY | STATUS_NACK | STATUS_SELECT | \
                          STATUS_NFAULT)
#define STATUS_EMPTY     (STATUS_NFAULT | STATUS_SELECT | STATUS_PAPER | \
                          STATUS_NACK)

/*
 * The probe IRIX's parallel driver makes: the extended control register out
 * of reset. Its transmit FIFO reads empty and not full, the three interrupt
 * and DMA control bits read clear, and the mode field reads compatibility.
 * The driver takes this whole byte as the port answering at all, so it is
 * asserted whole rather than bit by bit.
 */
static void test_the_presence_check_reads_out_of_reset(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==, ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

/*
 * The two FIFO flags are hardware status sharing a byte with software's
 * control bits, so a write of the whole byte must not be able to say the
 * FIFO is full. A model storing all eight bits passes every other
 * assertion here and fails this one.
 */
static void test_the_fifo_flags_are_not_writable(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, ECP_EXTENDED, ECR_FIFO_FULL);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED) & ECR_FIFO_FULL, ==, 0);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED) & ECR_FIFO_EMPTY, ==,
                    ECR_FIFO_EMPTY);

    /* Nor can a zero write clear the empty flag. */
    qtest_writeb(qts, ECP_EXTENDED, 0);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==, ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

/*
 * The service-interrupt, DMA-path and nFault-interrupt controls. Their
 * active sense is not settled by any source, so nothing here asserts what
 * they arm; what a driver needs is that setting one is visible to the next
 * read and that setting one does not disturb the others.
 */
static void test_the_extended_control_holds_its_control_bits(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, ECP_EXTENDED, ECR_DMA_ENABLE);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_DMA_ENABLE | ECR_FIFO_EMPTY);

    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_SERVICE_INT | ECR_DMA_ENABLE | ECR_NFAULT_INT);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_SERVICE_INT | ECR_DMA_ENABLE | ECR_NFAULT_INT |
                    ECR_FIFO_EMPTY);

    qtest_writeb(qts, ECP_EXTENDED, ECR_SERVICE_INT);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_SERVICE_INT | ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

/*
 * The mode field is the register's top three bits. The driver drives the
 * port through three of these encodings and negotiates its way into a
 * fourth, so each one has to survive being written and read back beside
 * the control bits it shares the byte with.
 */
static void test_the_mode_field_holds_each_encoding(const void *data)
{
    static const uint8_t modes[] = {
        MODE_COMPAT, MODE_BYTE, MODE_COMPAT_FIFO, MODE_ECP, MODE_TEST,
        MODE_CONFIG,
    };
    QTestState *qts = qtest_init("-M origin200");
    unsigned int i;

    sn0_ioc3_attach(qts);

    for (i = 0; i < ARRAY_SIZE(modes); i++) {
        qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(modes[i]) | ECR_DMA_ENABLE);
        g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                        ECR_MODE(modes[i]) | ECR_DMA_ENABLE | ECR_FIFO_EMPTY);
    }

    qtest_quit(qts);
}

/*
 * Bytes handed to the transmit FIFO leave it: there is no peripheral on
 * the cable to hold them up, so the FIFO never fills and a driver polling
 * for room before each byte never waits. The count is well past any
 * plausible FIFO depth, so a model with a real queue behind these writes
 * reports itself full here.
 */
static void test_the_transmit_fifo_never_fills(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");
    unsigned int i;

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_COMPAT_FIFO));

    for (i = 0; i < 256; i++) {
        qtest_writeb(qts, ECP_FIFO, i & 0xff);
    }

    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_COMPAT_FIFO) | ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

static void test_the_test_mode_fifo_reports_occupancy(const void *data)
{
    QTestState *qts = qtest_init("-M origin200 "
                                 "-global sgi-ioc3-parallel.fifo-depth=4");
    unsigned int i;

    sn0_ioc3_attach(qts);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);

    for (i = 0; i < 4; i++) {
        qtest_writeb(qts, ECP_FIFO, 0x10 + i);
        g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                        ECR_MODE(MODE_TEST) |
                        (i == 3 ? ECR_FIFO_FULL : 0));
    }

    qtest_writeb(qts, ECP_FIFO, 0xff);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x10);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST));
    qtest_writeb(qts, ECP_FIFO, 0x44);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);
    for (i = 0; i < 3; i++) {
        g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x11 + i);
    }
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x44);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);

    for (i = 0; i < 4; i++) {
        qtest_writeb(qts, ECP_FIFO, i);
    }
    qtest_writeb(qts, ECP_FIFO, 0xff);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_FULL);

    /* Linux uses SPP and PS/2 mode writes to reset the FIFO. */
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_COMPAT));
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==, ECR_FIFO_EMPTY);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_writeb(qts, ECP_FIFO, 0x55);
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x55);

    for (i = 0; i < 4; i++) {
        qtest_writeb(qts, ECP_FIFO, i);
    }
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_BYTE));
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_BYTE) | ECR_FIFO_EMPTY);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);
    qtest_writeb(qts, ECP_FIFO, 0x66);
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x66);

    qtest_system_reset(qts);
    sn0_ioc3_attach(qts);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==, ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

static void test_unconfigured_test_fifo_stays_empty(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");
    unsigned int i;

    sn0_ioc3_attach(qts);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    for (i = 0; i < 4; i++) {
        qtest_writeb(qts, ECP_FIFO, i);
    }
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

static void test_test_fifo_occupancy_survives_savevm_loadvm(const void *data)
{
    g_autofree gchar *tmpdir = NULL;
    g_autofree gchar *image = NULL;
    g_autofree gchar *drive = NULL;
    g_autofree gchar *args = NULL;
    GError *err = NULL;
    QTestState *qts;
    char *hmp_ret;

    if (!have_qemu_img()) {
        g_test_skip("QTEST_QEMU_IMG not set; cannot create snapshot storage");
        return;
    }

    tmpdir = g_dir_make_tmp("sn0-parallel-fifo-XXXXXX", &err);
    g_assert_no_error(err);
    image = g_build_filename(tmpdir, "state.qcow2", NULL);
    g_assert(mkimg(image, "qcow2", 128));
    drive = g_strdup_printf(" -drive file=%s,format=qcow2,if=none", image);
    args = g_strdup_printf("-M origin200 -global "
                           "sgi-ioc3-parallel.fifo-depth=4%s", drive);
    qts = qtest_init(args);
    sn0_ioc3_attach(qts);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    qtest_writeb(qts, ECP_FIFO, 0xa5);
    qtest_writeb(qts, ECP_FIFO, 0x5a);
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0xa5);
    hmp_ret = qtest_hmp(qts, "savevm fifo-occupancy");
    g_assert_nonnull(hmp_ret);
    g_assert_null(strstr(hmp_ret, "Error:"));
    g_free(hmp_ret);
    qtest_quit(qts);

    g_free(args);
    args = g_strdup_printf("-M origin200 -global "
                           "sgi-ioc3-parallel.fifo-depth=4%s "
                           "-loadvm fifo-occupancy", drive);
    qts = qtest_init(args);
    sn0_ioc3_attach(qts);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST));
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x5a);
    g_assert_cmphex(qtest_readb(qts, ECP_EXTENDED), ==,
                    ECR_MODE(MODE_TEST) | ECR_FIFO_EMPTY);

    qtest_quit(qts);

    g_free(args);
    args = g_strdup_printf("-M origin200 -global "
                           "sgi-ioc3-parallel.fifo-depth=3%s", drive);
    qts = qtest_init(args);
    hmp_ret = qtest_hmp(qts, "loadvm fifo-occupancy");
    g_assert_nonnull(hmp_ret);
    g_assert_nonnull(strstr(hmp_ret, "Error:"));
    g_free(hmp_ret);
    qtest_quit(qts);

    g_assert_cmpint(g_unlink(image), ==, 0);
    g_assert_cmpint(g_rmdir(tmpdir), ==, 0);
}

static bool migrated_state_holds(QTestState *qts, const char *path,
                                 const char *bytes, size_t len)
{
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *stream = NULL;
    GError *err = NULL;
    gsize size;
    bool done = false;

    qtest_qmp_assert_success(qts, "{'execute':'migrate',"
                             "'arguments':{'uri':%s}}", uri);
    while (!done) {
        QDict *info = qtest_qmp_assert_success_ref(qts,
                                        "{'execute':'query-migrate'}");
        const char *status = qdict_get_str(info, "status");

        g_assert_cmpstr(status, !=, "failed");
        done = g_str_equal(status, "completed");
        qobject_unref(info);
        g_usleep(1000);
    }
    g_file_get_contents(path, &stream, &size, &err);
    g_assert_no_error(err);
    return memmem(stream, size, bytes, len);
}

static void test_reset_clears_the_test_fifo_storage(const void *data)
{
    static const char marker[16] = "stale FIFO bytes";
    g_autofree char *path = NULL;
    GError *err = NULL;
    QTestState *qts = qtest_init("-M origin200 "
                                 "-global sgi-ioc3-parallel.fifo-depth=16");
    unsigned int i;
    int fd = g_file_open_tmp("sn0-parallel-state-XXXXXX", &path, &err);

    g_assert_no_error(err);
    close(fd);
    sn0_ioc3_attach(qts);
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_TEST));
    for (i = 0; i < sizeof(marker); i++) {
        qtest_writeb(qts, ECP_FIFO, marker[i]);
    }
    g_assert_true(migrated_state_holds(qts, path, marker, sizeof(marker)));

    qtest_system_reset(qts);
    g_assert_false(migrated_state_holds(qts, path, marker, sizeof(marker)));

    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* The eight data lines, which software also drives during negotiation. */
static void test_the_data_register_holds_a_byte(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    g_assert_cmphex(qtest_readb(qts, ECP_DATA), ==, 0);

    qtest_writeb(qts, ECP_DATA, 0x5a);
    g_assert_cmphex(qtest_readb(qts, ECP_DATA), ==, 0x5a);

    qtest_quit(qts);
}

/*
 * The status register reflects the cable rather than storing a value. With no
 * -parallel the machine gives the port a null backend, and an explicit null
 * backend or -parallel none is the same bare connector: every input reads at
 * its pulled-up level. Only nFault's level is specified by a source; the rest
 * is the pull-up inference documented in ioc3.rst.
 */
static void test_the_status_register_reports_an_empty_cable(const void *data)
{
    static const char *const machines[] = {
        "-M origin200",
        "-M origin200 -parallel null",
        "-M origin200 -parallel none",
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(machines); i++) {
        QTestState *qts = qtest_init(machines[i]);

        sn0_ioc3_attach(qts);

        g_assert_cmphex(qtest_readb(qts, ECP_STATUS), ==, STATUS_EMPTY);

        /* Read-only: a write reaches no line and changes nothing. */
        qtest_writeb(qts, ECP_STATUS, 0xff);
        g_assert_cmphex(qtest_readb(qts, ECP_STATUS), ==, STATUS_EMPTY);

        qtest_quit(qts);
    }
}

/*
 * A real backend stands in for a printer that accepts what it is sent and
 * is never busy, so the lines read ready.
 */
static void test_the_status_register_reports_a_peripheral(const void *data)
{
    g_autofree char *path = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("qtest-sn0-plp-status-XXXXXX", &path, NULL);
    g_autofree char *args = NULL;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    args = g_strdup_printf("-M origin200 -chardev file,id=plp0,path=%s "
                           "-parallel chardev:plp0", path);
    qts = qtest_init(args);
    sn0_ioc3_attach(qts);

    g_assert_cmphex(qtest_readb(qts, ECP_STATUS), ==, STATUS_READY);

    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* The Fuel's port, with no -parallel, has the bare connector too. */
static void test_fuel_status_reports_an_empty_cable(const void *data)
{
    g_autofree char *prom_path = NULL;
    QTestState *qts = fuel_parallel_start(&prom_path, "");

    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_STATUS), ==, STATUS_EMPTY);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
}

/* The Fuel's port with a host backend reads a ready printer. */
static void test_fuel_status_reports_a_peripheral(const void *data)
{
    g_autofree char *prom_path = NULL;
    QTestState *qts = fuel_parallel_start(&prom_path,
        "-chardev file,id=plp0,path=/dev/null -parallel chardev:plp0");

    g_assert_cmphex(qtest_readb(qts, FUEL_ECP_STATUS), ==, STATUS_READY);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
}

/*
 * The output control lines. The driver drives the IEEE-1284 negotiation
 * handshake by hand on nAutoFeed, nSelectIn and nStrobe, so each has to
 * hold the level it was given between one step of the handshake and the
 * next, and the direction bit alongside them.
 */
static void test_the_control_register_holds_its_lines(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    /* nStrobe, nAutoFeed and nSelectIn together, nInit left clear. */
    qtest_writeb(qts, ECP_CONTROL, 0x0b);
    g_assert_cmphex(qtest_readb(qts, ECP_CONTROL), ==, 0x0b);

    /* Reading from the peripheral, with the handshake lines released. */
    qtest_writeb(qts, ECP_CONTROL, 0x20);
    g_assert_cmphex(qtest_readb(qts, ECP_CONTROL), ==, 0x20);

    qtest_quit(qts);
}

/* The configuration-B register, with no specified mode. */
static void test_the_configuration_b_register_holds_a_byte(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, ECP_CONFIG_B, 0xa5);
    g_assert_cmphex(qtest_readb(qts, ECP_CONFIG_B), ==, 0xa5);

    qtest_quit(qts);
}

/*
 * One address, two registers: 0x158 is the configuration-A register in
 * configuration mode and the data FIFO in every other mode. A model with
 * one storage word behind the address fails on the second half of this:
 * the FIFO write would be readable back as configuration.
 */
static void test_configuration_a_needs_its_own_mode(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_CONFIG));
    qtest_writeb(qts, ECP_FIFO, 0x3c);
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x3c);

    /* In a FIFO mode the same address is the data path, not the store. */
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_COMPAT_FIFO));
    qtest_writeb(qts, ECP_FIFO, 0xc3);

    /* And the byte written to the FIFO did not land in configuration A. */
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_CONFIG));
    g_assert_cmphex(qtest_readb(qts, ECP_FIFO), ==, 0x3c);

    qtest_quit(qts);
}

/*
 * The file is byte-wide and its registers are one byte apart. Distinct
 * values at three of its offsets are what a model with a wider stride, or
 * with one storage word behind the whole file, cannot produce.
 */
static void test_the_ecp_registers_are_a_byte_apart(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, ECP_DATA, 0x11);
    qtest_writeb(qts, ECP_CONTROL, 0x22);
    qtest_writeb(qts, ECP_CONFIG_B, 0x33);

    g_assert_cmphex(qtest_readb(qts, ECP_DATA), ==, 0x11);
    g_assert_cmphex(qtest_readb(qts, ECP_CONTROL), ==, 0x22);
    g_assert_cmphex(qtest_readb(qts, ECP_CONFIG_B), ==, 0x33);

    qtest_quit(qts);
}

/*
 * The file is byte-wide, and a four-byte access to it is four registers
 * rather than one. Nothing rejects the wide access. The address space
 * splits it into byte reads on the way in, because the region says a byte
 * is the widest it takes. Thus what this asserts is that every lane comes
 * from its own register. A model declaring a four-byte implementation
 * width answers the whole access out of the first register instead, which
 * on the write side would run the FIFO's side effect once for four bytes.
 */
static void test_the_ecp_file_answers_a_byte_at_a_time(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");
    uint8_t lane[4];
    uint32_t wide;
    unsigned int i;

    sn0_ioc3_attach(qts);

    /*
     * Two of the four lanes carry values of their own, so that a whole
     * access answered from one register cannot match by accident.
     */
    qtest_writeb(qts, ECP_DATA, 0x5a);
    qtest_writeb(qts, ECP_CONTROL, 0x11);

    for (i = 0; i < ARRAY_SIZE(lane); i++) {
        lane[i] = qtest_readb(qts, PAR_ECP + i);
    }
    g_assert_cmphex(lane[0], ==, 0x5a);
    g_assert_cmphex(lane[2], ==, 0x11);

    wide = qtest_readl(qts, ECP_DATA);
    g_assert_cmphex(wide, ==, lane[0] | (lane[1] << 8) | (lane[2] << 16) |
                              ((uint32_t)lane[3] << 24));

    qtest_quit(qts);
}

/*
 * The two contexts are two register sets, not one aliased twice. Software
 * loads one while the other drains, so a model that aliased them would
 * lose every second descriptor of a chain.
 */
static void test_the_two_dma_contexts_are_distinct(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writel(qts, DMA_A_ADDR_HI, 0x0000dead);
    qtest_writel(qts, DMA_A_ADDR_LO, 0x11112000);
    qtest_writel(qts, DMA_B_ADDR_HI, 0x0000beef);
    qtest_writel(qts, DMA_B_ADDR_LO, 0x22223000);

    g_assert_cmphex(qtest_readl(qts, DMA_A_ADDR_HI), ==, 0x0000dead);
    g_assert_cmphex(qtest_readl(qts, DMA_A_ADDR_LO), ==, 0x11112000);
    g_assert_cmphex(qtest_readl(qts, DMA_B_ADDR_HI), ==, 0x0000beef);
    g_assert_cmphex(qtest_readl(qts, DMA_B_ADDR_LO), ==, 0x22223000);

    qtest_quit(qts);
}

/*
 * A context's count and control register: seventeen count bits, so one
 * context carries up to 131071 bytes, and the arm and last flags in the
 * top two. The largest count is asserted because a model with a sixteen-
 * bit field truncates it and reports a short transfer as a complete one.
 */
static void test_a_context_holds_its_count_arm_and_last(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | COUNT_LAST | COUNT_MASK);
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT), ==,
                    COUNT_ARM | COUNT_LAST | COUNT_MASK);

    /* An armed context that is not the last of its chain. */
    qtest_writel(qts, DMA_B_COUNT, COUNT_ARM | 0x40);
    g_assert_cmphex(qtest_readl(qts, DMA_B_COUNT), ==, COUNT_ARM | 0x40);

    qtest_quit(qts);
}

/*
 * The shared control register's low six bits are the two contexts' armed,
 * last and busy flags read back through a second address. They are the
 * engine's view of the context registers rather than storage of their
 * own: a model storing them takes whatever a guest writes there and
 * reports a context armed that never was.
 */
static void test_the_shared_control_reports_the_context_flags(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & 0x3f, ==, 0);

    /* Context A armed and last; context B untouched. */
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | COUNT_LAST | 0x100);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & 0x3f, ==,
                    DMA_A_ARMED | DMA_A_LAST);

    /* Context B armed, not last: a second descriptor mid-chain. */
    qtest_writel(qts, DMA_B_COUNT, COUNT_ARM | 0x100);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & 0x3f, ==,
                    DMA_A_ARMED | DMA_A_LAST | DMA_B_ARMED);

    /* Disarming context A is visible here too, and only in its own bits. */
    qtest_writel(qts, DMA_A_COUNT, 0x100);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & 0x3f, ==, DMA_B_ARMED);

    /* A guest cannot assert them from this side. */
    qtest_writel(qts, DMA_CONTROL, 0x3f);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & 0x3f, ==, DMA_B_ARMED);

    qtest_quit(qts);
}

/*
 * Direction, the state-machine reset the driver pulses high then low, and
 * the engine enable. The reset level remains held,
 * so it reads back while it is held rather than clearing itself.
 */
static void test_the_shared_control_holds_its_own_bits(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & ~0x3fu, ==, DMA_ENABLE);

    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE | DMA_FROM_PERIPHERAL);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & ~0x3fu, ==,
                    DMA_ENABLE | DMA_FROM_PERIPHERAL);

    /* The pulse the driver makes at the end of a transfer, both edges. */
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE | DMA_RESET);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & ~0x3fu, ==,
                    DMA_ENABLE | DMA_RESET);
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & ~0x3fu, ==, DMA_ENABLE);

    qtest_quit(qts);
}

/*
 * The engine takes a context only when both enables are set, and the
 * shared control register's own enable is one of two: the other is the DMA
 * path bit in the extended control register, which is untouched here. So
 * the contexts stay armed and the busy flags stay clear.
 *
 * A driver reads the busy flags to find which context was active when a
 * transfer failed, and a model reporting one busy forever would send it to
 * recover a transfer that never started.
 */
static void test_the_engine_never_reports_a_busy_context(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writel(qts, DMA_A_ADDR_LO, 0x00100000);
    qtest_writel(qts, DMA_B_ADDR_LO, 0x00200000);
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | 0x40);
    qtest_writel(qts, DMA_B_COUNT, COUNT_ARM | COUNT_LAST | 0x40);
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);

    /* Armed and enabled, which an unmapped hole cannot report either. */
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL), ==,
                    DMA_ENABLE | DMA_A_ARMED | DMA_B_ARMED | DMA_B_LAST);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & (DMA_A_BUSY | DMA_B_BUSY),
                    ==, 0);

    qtest_quit(qts);
}

/*
 * A buffer in low memory, at the address the serial DMA tests use for their
 * rings, and the nine bytes IRIX writes when a shell redirects an echo to
 * the port.
 */
#define PLP_BUFFER       0x00100000u
#define PLP_PAYLOAD      "PLPHELLO\n"
#define PLP_PAYLOAD_LEN  (sizeof(PLP_PAYLOAD) - 1)

/*
 * The port with a file behind it, so a test can read what was printed. The
 * caller owns the returned path and unlinks it.
 */
static QTestState *plp_start_with_a_file(char **path)
{
    g_autofree char *args = NULL;
    int fd = g_file_open_tmp("qtest-sn0-plp-XXXXXX", path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);

    args = g_strdup_printf("-M origin200 "
                           "-chardev file,id=plp0,path=%s "
                           "-parallel chardev:plp0", *path);
    return qtest_init(args);
}

static void plp_assert_the_file_holds(const char *path, const char *expected)
{
    g_autofree char *printed = NULL;
    gsize len = 0;

    g_assert_true(g_file_get_contents(path, &printed, &len, NULL));
    g_assert_cmpint(len, ==, strlen(expected));
    g_assert_cmpint(memcmp(printed, expected, len), ==, 0);
}

/*
 * The transfer IRIX programs for a nine-byte write, register for register
 * and in its order: the buffer address, a count armed and marked last,
 * compatibility-FIFO mode with the DMA path and the fault interrupt
 * enabled, and the engine enabled. The driver then waits. So the engine has
 * to retire the context by itself, and what it must leave behind is the
 * count consumed, the context disarmed, the bytes out of the port, and the
 * service interrupt raised.
 *
 * A model that stores these registers and moves nothing is the machine on
 * which that write never returns; a model that moves the bytes and raises
 * nothing prints them and never returns either, which is measured rather
 * than argued: IRIX stayed blocked with this buffer already on the host.
 */
static void test_the_engine_retires_an_armed_transfer(const void *data)
{
    g_autofree char *path = NULL;
    QTestState *qts = plp_start_with_a_file(&path);

    sn0_ioc3_attach(qts);

    qtest_memwrite(qts, PLP_BUFFER, PLP_PAYLOAD, PLP_PAYLOAD_LEN);

    qtest_writel(qts, DMA_A_ADDR_HI, 0);
    qtest_writel(qts, DMA_A_ADDR_LO, 0x80000000u | PLP_BUFFER);
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | COUNT_LAST | PLP_PAYLOAD_LEN);
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_MODE(MODE_COMPAT_FIFO) | ECR_DMA_ENABLE | ECR_NFAULT_INT);

    /* Nothing outstanding: the count field reads back what is left. */
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT) & COUNT_MASK, ==, 0);

    /* Disarmed, from both addresses that report it. */
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT) & COUNT_ARM, ==, 0);
    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & (DMA_A_ARMED | DMA_A_BUSY),
                    ==, 0);

    /* The bytes are on the far side of the port, in order. */
    plp_assert_the_file_holds(path, PLP_PAYLOAD);

    /* The chain ended here, so both its own source and the service one. */
    g_assert_cmphex(qtest_readl(qts, INT_STATUS) & INT_PARALLEL, ==,
                    INT_PAR_SERVICE | INT_PAR_CONTEXT_A);

    /*
     * The driver's acknowledgement, in its order. The context's source
     * latches and a write to the status register clears it; the service
     * source is a level and a write there cannot, which is why the driver
     * quiets the port's own register first.
     */
    qtest_writel(qts, INT_STATUS, INT_PAR_CONTEXT_A | INT_PAR_SERVICE);
    g_assert_cmphex(qtest_readl(qts, INT_STATUS) & INT_PARALLEL, ==,
                    INT_PAR_SERVICE);

    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_COMPAT_FIFO));
    g_assert_cmphex(qtest_readl(qts, INT_STATUS) & INT_PARALLEL, ==, 0);

    qtest_quit(qts);
    unlink(path);
}

/*
 * The service interrupt reports the end of a chain, not the end of any one
 * context: a descriptor that is not marked last retires and raises its own
 * source alone. A model raising the service interrupt per descriptor would
 * wake the driver while its transfer still had buffers to go.
 */
static void test_only_the_last_context_completes_the_chain(const void *data)
{
    g_autofree char *path = NULL;
    QTestState *qts = plp_start_with_a_file(&path);

    sn0_ioc3_attach(qts);

    qtest_memwrite(qts, PLP_BUFFER, PLP_PAYLOAD, PLP_PAYLOAD_LEN);

    qtest_writel(qts, DMA_A_ADDR_LO, 0x80000000u | PLP_BUFFER);
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | PLP_PAYLOAD_LEN);
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_MODE(MODE_COMPAT_FIFO) | ECR_DMA_ENABLE);

    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT) & COUNT_ARM, ==, 0);
    plp_assert_the_file_holds(path, PLP_PAYLOAD);
    g_assert_cmphex(qtest_readl(qts, INT_STATUS) & INT_PARALLEL, ==,
                    INT_PAR_CONTEXT_A);

    qtest_quit(qts);
    unlink(path);
}

/*
 * Both enables, separately. The engine sits still with either one missing,
 * so a model that ran on the shared control register alone would start a
 * transfer the driver has not finished setting up.
 */
static void test_the_engine_needs_both_enables(const void *data)
{
    g_autofree char *path = NULL;
    QTestState *qts = plp_start_with_a_file(&path);

    sn0_ioc3_attach(qts);

    qtest_memwrite(qts, PLP_BUFFER, PLP_PAYLOAD, PLP_PAYLOAD_LEN);

    /* The DMA path enabled in the register file, the engine not enabled. */
    qtest_writel(qts, DMA_A_ADDR_LO, 0x80000000u | PLP_BUFFER);
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | COUNT_LAST | PLP_PAYLOAD_LEN);
    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_MODE(MODE_COMPAT_FIFO) | ECR_DMA_ENABLE);
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT), ==,
                    COUNT_ARM | COUNT_LAST | PLP_PAYLOAD_LEN);

    /* The engine enabled, the DMA path taken back out of the register file. */
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_COMPAT_FIFO));
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT), ==,
                    COUNT_ARM | COUNT_LAST | PLP_PAYLOAD_LEN);

    /* Nothing left the port while either enable was missing. */
    plp_assert_the_file_holds(path, "");

    /* ECR bit 2 (service interrupt) set holds the DMA off. */
    qtest_writeb(qts, ECP_EXTENDED, ECR_MODE(MODE_COMPAT_FIFO) |
                 ECR_DMA_ENABLE | ECR_SERVICE_INT);
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT) & COUNT_ARM, ==, COUNT_ARM);
    plp_assert_the_file_holds(path, "");

    /* Both, and it goes. */
    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_MODE(MODE_COMPAT_FIFO) | ECR_DMA_ENABLE);
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT) & COUNT_ARM, ==, 0);
    plp_assert_the_file_holds(path, PLP_PAYLOAD);

    qtest_quit(qts);
    unlink(path);
}

/*
 * A chain across both contexts, which is how the driver moves anything
 * longer than one descriptor: it loads one context while the other drains
 * and marks only the end of the chain last. The engine has to take them in
 * the order they were loaded, or a printed buffer comes out scrambled.
 */
static void test_the_engine_takes_a_chain_in_order(const void *data)
{
    g_autofree char *path = NULL;
    QTestState *qts = plp_start_with_a_file(&path);

    sn0_ioc3_attach(qts);

    qtest_memwrite(qts, PLP_BUFFER, "FIRST", 5);
    qtest_memwrite(qts, PLP_BUFFER + 0x1000, "SECOND", 6);

    qtest_writel(qts, DMA_A_ADDR_LO, 0x80000000u | PLP_BUFFER);
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | 5);
    qtest_writel(qts, DMA_B_ADDR_LO, 0x80000000u | (PLP_BUFFER + 0x1000));
    qtest_writel(qts, DMA_B_COUNT, COUNT_ARM | COUNT_LAST | 6);
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_MODE(MODE_COMPAT_FIFO) | ECR_DMA_ENABLE);

    g_assert_cmphex(qtest_readl(qts, DMA_CONTROL) & 0x3f, ==, DMA_B_LAST);
    plp_assert_the_file_holds(path, "FIRSTSECOND");

    /* Both contexts drained, and the last of them ended the chain. */
    g_assert_cmphex(qtest_readl(qts, INT_STATUS) & INT_PARALLEL, ==,
                    INT_PAR_SERVICE | INT_PAR_CONTEXT_A | INT_PAR_CONTEXT_B);

    qtest_quit(qts);
    unlink(path);
}

/*
 * A descriptor pointing where no memory answers. The engine refuses the
 * fetch rather than printing whatever it read, raises the port's DMA fault,
 * and leaves the context armed with its count intact. This is the
 * residual the driver recovers a failed transfer from.
 */
static void test_an_unreadable_buffer_faults_and_keeps_its_count(
    const void *data)
{
    g_autofree char *path = NULL;
    QTestState *qts = plp_start_with_a_file(&path);

    sn0_ioc3_attach(qts);

    /* Past the far end of this machine's memory. */
    qtest_writel(qts, DMA_A_ADDR_HI, 0x0000ffff);
    qtest_writel(qts, DMA_A_ADDR_LO, 0xffff0000);
    qtest_writel(qts, DMA_A_COUNT, COUNT_ARM | COUNT_LAST | PLP_PAYLOAD_LEN);
    qtest_writel(qts, DMA_CONTROL, DMA_ENABLE);
    qtest_writeb(qts, ECP_EXTENDED,
                 ECR_MODE(MODE_COMPAT_FIFO) | ECR_DMA_ENABLE);

    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT), ==,
                    COUNT_ARM | COUNT_LAST | PLP_PAYLOAD_LEN);
    g_assert_cmphex(qtest_readl(qts, INT_STATUS) & INT_PARALLEL, ==,
                    INT_PAR_ERROR);
    plp_assert_the_file_holds(path, "");

    qtest_quit(qts);
    unlink(path);
}

/*
 * The DMA registers are four bytes apart in a block whose neighbours,
 * the pin registers below it and the PS/2 controller above, are live
 * registers of their own. Distinct values at three consecutive offsets
 * prove the stride, and the read back through the PS/2 controller's first
 * register proves the block stops where it should.
 */
static void test_the_dma_registers_are_four_bytes_apart(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    sn0_ioc3_attach(qts);

    qtest_writel(qts, DMA_A_ADDR_HI, 0x0a0a0a0a);
    qtest_writel(qts, DMA_A_ADDR_LO, 0x0b0b0b0b);
    qtest_writel(qts, DMA_A_COUNT, 0x0000c0c0);

    g_assert_cmphex(qtest_readl(qts, DMA_A_ADDR_HI), ==, 0x0a0a0a0a);
    g_assert_cmphex(qtest_readl(qts, DMA_A_ADDR_LO), ==, 0x0b0b0b0b);
    g_assert_cmphex(qtest_readl(qts, DMA_A_COUNT), ==, 0x0000c0c0);

    qtest_quit(qts);
}

/*
 * Which boards fit the port. The Origin 200's system board carries one,
 * and so does the MediaIO daughtercard, whose own manual lists a parallel
 * port among what it adds to the BaseIO it mounts on. The Octane's port
 * is documented in its owner's guide and attached by OpenBSD. Mainline
 * Linux is no evidence either way: its driver has no parallel sub-driver
 * on any board at all, so the port is missing from every row of its table
 * whether or not the board carries the hardware.
 */
typedef struct BoardParallel {
    const char *name;
    uint16_t subsystem_id;
    bool parallel;
} BoardParallel;

static const BoardParallel ioc3_boards[] = {
    { "ip27-baseio6g", 0xc300, false },
    { "ip27-mio",      0xc301, true  },
    { "ip27-baseio",   0xc302, false },
    { "ip29-sysboard", 0xc303, true  },
    { "ip30-sysboard", 0xc304, true  },
    { "menet",         0xc305, false },
    { "menet4",        0xc306, false },
    /*
     * Two unmatched identifiers, because the fall-through is the contract
     * rather than a row: 0xc307 is a real later SGI board the driver has
     * no entry for, and 0xbeef is nobody's.
     */
    { "cad-duo-io7",   0xc307, false },
    { "cad-duo-other", 0xbeef, false },
};

/*
 * Both faces of the port, probed by writing a register and reading it
 * back: a window with nothing behind it swallows the write and reads
 * zero, so one probe answers both ways round. Both are asserted because a
 * board that maps the register file without the DMA block, or the other
 * way about, is a board whose driver attaches and then cannot transfer.
 */
static void test_a_board_fits_the_port_or_does_not(const void *data)
{
    const BoardParallel *board = data;
    g_autofree char *args =
        g_strdup_printf("-M origin200 "
                        "-device sgi-ioc3,addr=3,subsystem-id=0x%04x",
                        board->subsystem_id);
    QTestState *qts = qtest_init(args);

    test_ioc3_attach(qts);

    /* The chip has no subsystem register: 0x2c repeats the 0x0c word. */
    qtest_writel(qts, CFG0(TEST_IOC3_DEVICE) + 0x0c, 0x2800);
    g_assert_cmphex(qtest_readl(qts, CFG0(TEST_IOC3_DEVICE) + PCI_SUBSYSTEM),
                    ==, 0x2800);

    qtest_writeb(qts, TEST_IOC3_BASE + 0x20150, 0x5a);
    g_assert_cmpint(qtest_readb(qts, TEST_IOC3_BASE + 0x20150) == 0x5a,
                    ==, board->parallel);

    qtest_writel(qts, TEST_IOC3_BASE + 0x084, 0x11112000);
    g_assert_cmpint(qtest_readl(qts, TEST_IOC3_BASE + 0x084) == 0x11112000,
                    ==, board->parallel);

    qtest_quit(qts);
}

/*
 * The Origin 2000 BaseIO-G, whose parallel port is on the MediaIO
 * daughtercard's IOC3 at Bridge device 6 rather than on the board IOC3 at
 * device 2. The BaseIO's Bridge answers at the same widget as the Origin
 * 200's, so the same XIO addresses reach it.
 */
#define IO6G_MACHINE     "-M origin2000,baseio-preset=io6g -smp 8 " \
                         "-display none"
#define IO6_MACHINE      "-M origin2000 -smp 8 -display none"
#define MIO_IOC3_DEVICE  6
#define MIO_IOC3_PCI_MMIO 0x11000000u
#define BRIDGE_DEVICE6   0xa00000
#define MIO_IOC3_BASE    (BRIDGE_BASE + BRIDGE_DEVICE6)
#define MIO_ECP_FIFO     (MIO_IOC3_BASE + 0x20150 + 0x08)
#define MIO_ECP_EXTENDED (MIO_IOC3_BASE + 0x20150 + 0x0a)

static void mio_ioc3_attach(QTestState *qts)
{
    qtest_writel(qts, CFG0(MIO_IOC3_DEVICE) + PCI_BAR0, MIO_IOC3_PCI_MMIO);
    qtest_writel(qts, CFG0(MIO_IOC3_DEVICE) + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, BRIDGE_DEVICE(MIO_IOC3_DEVICE),
                 DEV_MEMORY_SPACE | (MIO_IOC3_PCI_MMIO >> 20));
}

/* The driver's probe, answered by the MediaIO chip. */
static void test_io6g_mio_presence_check_reads_out_of_reset(const void *data)
{
    QTestState *qts = qtest_init(IO6G_MACHINE);

    mio_ioc3_attach(qts);

    g_assert_cmphex(qtest_readb(qts, MIO_ECP_EXTENDED), ==, ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

/* The same hardware-owned FIFO flags as the Origin 200's port. */
static void test_io6g_mio_fifo_flags_are_not_writable(const void *data)
{
    QTestState *qts = qtest_init(IO6G_MACHINE);

    mio_ioc3_attach(qts);

    qtest_writeb(qts, MIO_ECP_EXTENDED, ECR_FIFO_FULL);
    g_assert_cmphex(qtest_readb(qts, MIO_ECP_EXTENDED), ==, ECR_FIFO_EMPTY);

    qtest_writeb(qts, MIO_ECP_EXTENDED, 0);
    g_assert_cmphex(qtest_readb(qts, MIO_ECP_EXTENDED), ==, ECR_FIFO_EMPTY);

    qtest_quit(qts);
}

/*
 * "-parallel" reaches the MediaIO chip's port: bytes written to its
 * transmit FIFO land in the host file. Without the machine binding the
 * port has no backend and the file stays empty.
 */
static void test_io6g_mio_fifo_reaches_the_host(const void *data)
{
    g_autofree char *path = NULL;
    g_autofree char *args = NULL;
    int fd = g_file_open_tmp("qtest-sn0-mio-plp-XXXXXX", &path, NULL);
    QTestState *qts;
    size_t i;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    args = g_strdup_printf(IO6G_MACHINE " -chardev file,id=plp0,path=%s "
                           "-parallel chardev:plp0", path);
    qts = qtest_init(args);

    mio_ioc3_attach(qts);
    qtest_writeb(qts, MIO_ECP_EXTENDED, ECR_MODE(MODE_COMPAT_FIFO));
    for (i = 0; i < PLP_PAYLOAD_LEN; i++) {
        qtest_writeb(qts, MIO_ECP_FIFO, PLP_PAYLOAD[i]);
    }

    plp_assert_the_file_holds(path, PLP_PAYLOAD);

    qtest_quit(qts);
    unlink(path);
}

/*
 * The plain BaseIO's only IOC3 fits no parallel port, so its register
 * file swallows a write and reads zero. Its
 * serial A scratch register holding a byte first shows the window is
 * attached, so the zero is the missing port and not a missing chip.
 */
#define IO6_SERIAL_A_SCRATCH (IOC3_BASE + 0x020178 + 7)

static void test_io6_board_ioc3_fits_no_port(const void *data)
{
    QTestState *qts = qtest_init(IO6_MACHINE);

    sn0_ioc3_attach(qts);

    qtest_writeb(qts, IO6_SERIAL_A_SCRATCH, 0xa5);
    g_assert_cmphex(qtest_readb(qts, IO6_SERIAL_A_SCRATCH), ==, 0xa5);

    qtest_writeb(qts, IOC3_BASE + 0x20150, 0x5a);
    g_assert_cmphex(qtest_readb(qts, IOC3_BASE + 0x20150), ==, 0);

    qtest_quit(qts);
}

/*
 * A host backend aimed at that missing port is refused rather than left
 * connected to nothing.
 */
static void test_io6_refuses_a_parallel_backend(const void *data)
{
    QTestState *qts;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*fits no parallel port*");
        return;
    }
    qts = qtest_init(IO6_MACHINE " -chardev null,id=plp0 "
                     "-global sgi-xio-baseio.parallel-chardev=plp0 -S");
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    unsigned int i;

    g_test_init(&argc, &argv, NULL);

    qtest_add_data_func("sn0/ioc3/parallel-tl16-fifo-overrun", NULL,
                        test_tl16_fifo_wraps_and_overruns);
    qtest_add_data_func("sn0/ioc3/parallel-tl16-configuration-read-only", NULL,
                        test_tl16_configuration_is_read_only);
    qtest_add_data_func("sn0/ioc3/parallel-tl16-control-reset", NULL,
                        test_tl16_control_resets_to_0xc0);
    qtest_add_data_func("sn0/ioc3/parallel-tl16-fifo-savevm-loadvm", NULL,
                        test_tl16_fifo_survives_savevm_loadvm);
    qtest_add_data_func("sn0/ioc3/parallel-part-must-match-on-load", NULL,
                        test_parallel_part_must_match_when_loading);

    qtest_add_data_func("fuel/parallel-ti-fifo-overrun", NULL,
                        test_fuel_ti_fifo_wraps_and_overruns);
    qtest_add_data_func("fuel/parallel-ti-configuration-read-only", NULL,
                        test_fuel_ti_configuration_is_read_only);
    qtest_add_data_func("sn0/ioc3/parallel-ti-part-fifo-capacity", NULL,
                        test_ti_part_selects_fifo_capacity);
    qtest_add_data_func("fuel/parallel-ti-fifo-savevm-loadvm", NULL,
                        test_fuel_ti_fifo_survives_savevm_loadvm);

    qtest_add_data_func("sn0/ioc3/parallel-presence-check-out-of-reset", NULL,
                        test_the_presence_check_reads_out_of_reset);
    qtest_add_data_func("sn0/ioc3/parallel-fifo-flags-are-not-writable", NULL,
                        test_the_fifo_flags_are_not_writable);
    qtest_add_data_func("sn0/ioc3/parallel-extended-control-holds-its-bits",
                        NULL,
                        test_the_extended_control_holds_its_control_bits);
    qtest_add_data_func("sn0/ioc3/parallel-mode-field-holds-each-encoding",
                        NULL, test_the_mode_field_holds_each_encoding);
    qtest_add_data_func("sn0/ioc3/parallel-transmit-fifo-never-fills", NULL,
                        test_the_transmit_fifo_never_fills);
    qtest_add_data_func("sn0/ioc3/parallel-test-mode-fifo-occupancy", NULL,
                        test_the_test_mode_fifo_reports_occupancy);
    qtest_add_data_func("sn0/ioc3/parallel-test-fifo-default-depth", NULL,
                        test_unconfigured_test_fifo_stays_empty);
    qtest_add_data_func("sn0/ioc3/parallel-test-fifo-savevm-loadvm", NULL,
                        test_test_fifo_occupancy_survives_savevm_loadvm);
    qtest_add_data_func("sn0/ioc3/parallel-test-fifo-reset-clears-storage",
                        NULL, test_reset_clears_the_test_fifo_storage);
    qtest_add_data_func("sn0/ioc3/parallel-data-register-holds-a-byte", NULL,
                        test_the_data_register_holds_a_byte);
    qtest_add_data_func("sn0/ioc3/parallel-status-reports-an-empty-cable",
                        NULL, test_the_status_register_reports_an_empty_cable);
    qtest_add_data_func("sn0/ioc3/fuel-parallel-status-empty-cable", NULL,
                        test_fuel_status_reports_an_empty_cable);
    qtest_add_data_func("sn0/ioc3/fuel-parallel-status-peripheral", NULL,
                        test_fuel_status_reports_a_peripheral);
    qtest_add_data_func("sn0/ioc3/parallel-status-reports-a-peripheral",
                        NULL, test_the_status_register_reports_a_peripheral);
    qtest_add_data_func("sn0/ioc3/parallel-control-holds-its-lines", NULL,
                        test_the_control_register_holds_its_lines);
    qtest_add_data_func("sn0/ioc3/parallel-configuration-b-holds-a-byte", NULL,
                        test_the_configuration_b_register_holds_a_byte);
    qtest_add_data_func("sn0/ioc3/parallel-configuration-a-needs-its-mode",
                        NULL, test_configuration_a_needs_its_own_mode);
    qtest_add_data_func("sn0/ioc3/parallel-ecp-registers-are-a-byte-apart",
                        NULL, test_the_ecp_registers_are_a_byte_apart);
    qtest_add_data_func("sn0/ioc3/parallel-ecp-answers-a-byte-at-a-time",
                        NULL, test_the_ecp_file_answers_a_byte_at_a_time);
    qtest_add_data_func("sn0/ioc3/parallel-dma-contexts-are-distinct", NULL,
                        test_the_two_dma_contexts_are_distinct);
    qtest_add_data_func("sn0/ioc3/parallel-context-holds-count-arm-and-last",
                        NULL, test_a_context_holds_its_count_arm_and_last);
    qtest_add_data_func("sn0/ioc3/parallel-shared-control-reports-the-flags",
                        NULL,
                        test_the_shared_control_reports_the_context_flags);
    qtest_add_data_func("sn0/ioc3/parallel-shared-control-holds-its-own-bits",
                        NULL, test_the_shared_control_holds_its_own_bits);
    qtest_add_data_func("sn0/ioc3/parallel-engine-never-reports-busy", NULL,
                        test_the_engine_never_reports_a_busy_context);
    qtest_add_data_func("sn0/ioc3/parallel-engine-retires-a-transfer", NULL,
                        test_the_engine_retires_an_armed_transfer);
    qtest_add_data_func("sn0/ioc3/parallel-engine-needs-both-enables", NULL,
                        test_the_engine_needs_both_enables);
    qtest_add_data_func("sn0/ioc3/parallel-engine-takes-a-chain-in-order",
                        NULL, test_the_engine_takes_a_chain_in_order);
    qtest_add_data_func("sn0/ioc3/parallel-only-the-last-context-completes",
                        NULL, test_only_the_last_context_completes_the_chain);
    qtest_add_data_func("sn0/ioc3/parallel-unreadable-buffer-faults", NULL,
                        test_an_unreadable_buffer_faults_and_keeps_its_count);
    qtest_add_data_func("sn0/ioc3/parallel-dma-registers-four-bytes-apart",
                        NULL, test_the_dma_registers_are_four_bytes_apart);

    qtest_add_data_func("sn0/ioc3/parallel-io6g-mio-presence-check", NULL,
                        test_io6g_mio_presence_check_reads_out_of_reset);
    qtest_add_data_func("sn0/ioc3/parallel-io6g-mio-fifo-flags", NULL,
                        test_io6g_mio_fifo_flags_are_not_writable);
    qtest_add_data_func("sn0/ioc3/parallel-io6g-mio-fifo-reaches-the-host",
                        NULL, test_io6g_mio_fifo_reaches_the_host);
    qtest_add_data_func("sn0/ioc3/parallel-io6-board-ioc3-fits-no-port", NULL,
                        test_io6_board_ioc3_fits_no_port);
    qtest_add_data_func("sn0/ioc3/parallel-io6-refuses-a-backend", NULL,
                        test_io6_refuses_a_parallel_backend);

    for (i = 0; i < ARRAY_SIZE(ioc3_boards); i++) {
        g_autofree char *path =
            g_strdup_printf("sn0/ioc3/parallel-board-%s", ioc3_boards[i].name);

        qtest_add_data_func(path, &ioc3_boards[i],
                            test_a_board_fits_the_port_or_does_not);
    }

    return g_test_run();
}
