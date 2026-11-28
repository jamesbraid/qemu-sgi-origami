/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Register-contract tests for ti-pci2050 at device 2 of a PIC head, from the
 * TI PCI2050 data manual (SCPS053B) and the PCI bridge header it follows.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "hw/pci/pci_regs.h"

#define PIC             "/machine/peripheral/pic"
#define BASE            0x100000000000ULL
#define TARGET          0x20000000ULL
#define HEAD0           BASE
#define BRIDGE_CFG      (HEAD0 + 0x20000 + 2 * 0x1000)
#define TYPE1_SELECT    (HEAD0 + 0xc8)
#define TYPE1_CFG       (HEAD0 + 0x28000)
#define WINDOW0         (HEAD0 + 0x200000)
#define WINDOW0_DEVICE  (HEAD0 + 0x200)
#define PCI_MEM_BASE    0x04000000U
#define PCI_IO_BASE_ADDR 0x1000U

/* sgi-bridge-dma-test registers and its I/O scratch. */
#define REG_ADDRESS     0x00
#define REG_LENGTH      0x04
#define REG_SEED        0x08
#define REG_GO          0x0c
#define REG_INTERRUPT   0x10
#define REG_LANE_FIXED  0x20
#define REG_RESULT      0x28
#define LANE_FIXED      0x12345678
#define GO_FILL         1

/* Upstream DMA lands in the fabric RAM through the head's direct window. */
#define DMA_ADDR        0x80001000U
#define RAM_BUFFER      0x1000

/* The data manual's status defaults less the capability list bit. */
#define STATUS_MODELLED 0x0280

#define SEC_BUS         2
#define CHILD_DEV       3

static QTestState *start(const char *extra)
{
    return qtest_initf("-M none -cpu R10000 -S -d unimp,guest_errors %s "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ti-pci2050,id=br,bus=pic-head-0.0,addr=2 "
        "-device sgi-bridge-dma-test,id=child,bus=br,addr=%d,"
        "vendor-id=0xfeed,device-id=0x3510", extra, CHILD_DEV);
}

static QTestState *start_mapped(const char *extra)
{
    QTestState *qts = start(extra);

    qtest_sysbus_mmio_map(qts, PIC, 0, BASE);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    return qts;
}

static uint32_t bridge_l(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, BRIDGE_CFG + off);
}

static void bridge_wl(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, BRIDGE_CFG + off, v);
}

static void number_buses(QTestState *qts)
{
    bridge_wl(qts, PCI_PRIMARY_BUS, SEC_BUS << 8 | SEC_BUS << 16);
}

static void child_select(QTestState *qts)
{
    qtest_writeq(qts, TYPE1_SELECT, (uint64_t)SEC_BUS << 16 |
                 CHILD_DEV << 11);
}

static uint32_t child_l(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, TYPE1_CFG + off);
}

static void child_wl(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, TYPE1_CFG + off, v);
}

/* Point short window 0 at PCI memory or I/O address zero of @base. */
static void window0(QTestState *qts, uint32_t base, bool memory)
{
    qtest_writeq(qts, WINDOW0_DEVICE, (base >> 20) | (memory ? 1U << 12 : 0));
}

static void test_identity(void)
{
    QTestState *qts = start_mapped("");

    g_assert_cmphex(bridge_l(qts, PCI_VENDOR_ID), ==, 0xac28104c);
    /* Class 0604, programming interface 00; revision 01 is a choice. */
    g_assert_cmphex(bridge_l(qts, PCI_CLASS_REVISION), ==, 0x06040001);
    /* Header type 1, single function. */
    g_assert_cmphex(bridge_l(qts, PCI_CACHE_LINE_SIZE) >> 16 & 0xff, ==, 1);
    g_assert_cmphex(bridge_l(qts, PCI_COMMAND) & 0xffff, ==, 0);
    /* No interrupt pin of its own. */
    g_assert_cmphex(bridge_l(qts, PCI_INTERRUPT_LINE) >> 8 & 0xff, ==, 0);
    /* 32-bit I/O addressing: base and limit read 01h. */
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE) & 0xffff, ==, 0x0101);
    g_assert_cmphex(bridge_l(qts, PCI_PRIMARY_BUS), ==, 0);
    qtest_quit(qts);
}

/* Status and secondary status, SCPS053B p. 4-4 and 4-11: DEVSEL medium. */
static void test_status_registers(void)
{
    QTestState *qts = start_mapped("");

    /* DEVSEL 01, fast back-to-back set, 66 MHz and capabilities clear. */
    g_assert_cmphex(bridge_l(qts, PCI_COMMAND) >> 16, ==, STATUS_MODELLED);
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE) >> 16, ==, STATUS_MODELLED);
    /* The read-only bits stay when a driver writes ones, and after reset. */
    bridge_wl(qts, PCI_COMMAND, 0xffff0000);
    bridge_wl(qts, PCI_IO_BASE, 0xffff0000);
    g_assert_cmphex(bridge_l(qts, PCI_COMMAND) >> 16, ==, STATUS_MODELLED);
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE) >> 16, ==, STATUS_MODELLED);
    qtest_system_reset(qts);
    g_assert_cmphex(bridge_l(qts, PCI_COMMAND) >> 16, ==, STATUS_MODELLED);
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE) >> 16, ==, STATUS_MODELLED);
    qtest_quit(qts);
}

/* The part's power-management list (pointer DCh) is not modelled. */
static void test_no_capability_list(void)
{
    QTestState *qts = start_mapped("");

    g_assert_cmphex(bridge_l(qts, PCI_COMMAND) >> 16 & PCI_STATUS_CAP_LIST,
                    ==, 0);
    g_assert_cmphex(bridge_l(qts, PCI_CAPABILITY_LIST) & 0xff, ==, 0);
    g_assert_cmphex(bridge_l(qts, 0xdc), ==, 0);
    qtest_quit(qts);
}

static void test_command_and_bus_numbers(void)
{
    QTestState *qts = start_mapped("");

    /* Special-cycle and write-and-invalidate stay clear; bit 3 and 4. */
    bridge_wl(qts, PCI_COMMAND, 0xffff);
    g_assert_cmphex(bridge_l(qts, PCI_COMMAND) & 0xffff & 0x18, ==, 0);
    bridge_wl(qts, PCI_COMMAND, 0);

    bridge_wl(qts, PCI_PRIMARY_BUS, 0x00020400);
    g_assert_cmphex(bridge_l(qts, PCI_PRIMARY_BUS) & 0xffffff, ==, 0x020400);
    /* The I/O base upper halves are writable, so the part's 32-bit I/O. */
    bridge_wl(qts, PCI_IO_BASE_UPPER16, 0x00050003);
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE_UPPER16), ==, 0x00050003);
    qtest_system_reset(qts);
    g_assert_cmphex(bridge_l(qts, PCI_PRIMARY_BUS), ==, 0);
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE_UPPER16), ==, 0);
    g_assert_cmphex(bridge_l(qts, PCI_IO_BASE) & 0xffff, ==, 0x0101);
    qtest_quit(qts);
}

/* The type 1 cycle reaches the secondary bus only once its bus is numbered. */
static void test_type1_walk(void)
{
    QTestState *qts = start_mapped("");

    child_select(qts);
    g_assert_cmphex(child_l(qts, PCI_VENDOR_ID), ==, 0xffffffff);
    number_buses(qts);
    g_assert_cmphex(child_l(qts, PCI_VENDOR_ID), ==, 0x3510feed);
    qtest_quit(qts);
}

static void test_memory_forwarding(void)
{
    QTestState *qts = start_mapped("");

    number_buses(qts);
    child_select(qts);
    child_wl(qts, PCI_BASE_ADDRESS_0, PCI_MEM_BASE);
    child_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY);
    window0(qts, PCI_MEM_BASE, true);

    /* Window programmed, bridge closed: nothing answers. */
    g_assert_cmphex(qtest_readl(qts, WINDOW0 + REG_LANE_FIXED), ==, 0);
    bridge_wl(qts, PCI_MEMORY_BASE, 0x04000400);
    g_assert_cmphex(qtest_readl(qts, WINDOW0 + REG_LANE_FIXED), ==, 0);
    /* Memory enable opens the window. */
    bridge_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY);
    g_assert_cmphex(qtest_readl(qts, WINDOW0 + REG_LANE_FIXED), ==,
                    LANE_FIXED);
    /* An address past the limit does not forward. */
    bridge_wl(qts, PCI_MEMORY_BASE, 0x03f003f0);
    g_assert_cmphex(qtest_readl(qts, WINDOW0 + REG_LANE_FIXED), ==, 0);
    bridge_wl(qts, PCI_MEMORY_BASE, 0x04000400);
    bridge_wl(qts, PCI_COMMAND, 0);
    g_assert_cmphex(qtest_readl(qts, WINDOW0 + REG_LANE_FIXED), ==, 0);
    qtest_quit(qts);
}

static void test_io_forwarding(void)
{
    QTestState *qts = start_mapped("");

    number_buses(qts);
    child_select(qts);
    /* BAR2 is the 8-byte I/O scratch. */
    child_wl(qts, PCI_BASE_ADDRESS_2, PCI_IO_BASE_ADDR | 1);
    child_wl(qts, PCI_COMMAND, PCI_COMMAND_IO);
    window0(qts, 0, false);
    bridge_wl(qts, PCI_IO_BASE, 0x00001111);

    qtest_writeb(qts, WINDOW0 + PCI_IO_BASE_ADDR + 2, 0x5a);
    g_assert_cmphex(qtest_readb(qts, WINDOW0 + PCI_IO_BASE_ADDR + 2), ==, 0);
    bridge_wl(qts, PCI_COMMAND, PCI_COMMAND_IO);
    qtest_writeb(qts, WINDOW0 + PCI_IO_BASE_ADDR + 2, 0x5a);
    g_assert_cmphex(qtest_readb(qts, WINDOW0 + PCI_IO_BASE_ADDR + 2), ==,
                    0x5a);
    /* Another 4 KiB page is outside the window. */
    g_assert_cmphex(qtest_readb(qts, WINDOW0 + 0x2000 + 2), ==, 0);
    qtest_quit(qts);
}

static void test_secondary_device_range(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000", "-S",
        "-device", "sgi-pic,id=pic,test-fixture=on",
        "-device", "ti-pci2050,id=br,bus=pic-head-0.0,addr=2",
        "-device", "sgi-bridge-dma-test,bus=br,addr=16",
        "-display", "none", "-qtest", "stdio", "-accel", "qtest", NULL
    };
    g_autofree char *error_output = NULL;
    int wait_status = 0;

    g_assert_true(g_spawn_sync(NULL, (char **)args, NULL, 0, NULL, NULL,
                               NULL, &error_output, &wait_status, NULL));
    g_assert_false(g_spawn_check_exit_status(wait_status, NULL));
    g_assert_nonnull(strstr(error_output, "reserved"));
}

/* The child's INTA reaches the head as INTD of device 2: line 2 * 4 + 3. */
static void test_interrupt_swizzle(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("ti-pci2050-irq-XXXXXX", &error);
    g_autofree char *log_path = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;

    g_assert_no_error(error);
    log_path = g_build_filename(dir, "qemu.log", NULL);
    extra = g_strdup_printf("-D %s", log_path);
    qts = start_mapped(extra);
    number_buses(qts);
    child_select(qts);
    child_wl(qts, PCI_BASE_ADDRESS_0, PCI_MEM_BASE);
    child_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY);
    bridge_wl(qts, PCI_MEMORY_BASE, 0x04000400);
    bridge_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY);
    window0(qts, PCI_MEM_BASE, true);

    qtest_writel(qts, WINDOW0 + REG_INTERRUPT, 1);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(log, "head 0 PCI interrupt source 11 has no "
                                 "board wiring"));
    g_assert_null(strstr(log, "PCI interrupt source 3 "));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static char *log_start(QTestState **qts, char **dir, bool mapped)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *extra = NULL;
    char *log_path;

    *dir = g_dir_make_tmp("ti-pci2050-log-XXXXXX", &error);
    g_assert_no_error(error);
    log_path = g_build_filename(*dir, "qemu.log", NULL);
    extra = g_strdup_printf("-D %s", log_path);
    *qts = mapped ? start_mapped(extra) : start(extra);
    return log_path;
}

/* Registers 40h and up read 0, ignore writes and log LOG_UNIMP. */
static void test_extension_registers(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;
    static const unsigned extension[] = { 0x40, 0x44, 0x64, 0x68, 0xe4 };

    log_path = log_start(&qts, &dir, true);
    /* The header, up to the last register below 40h, is not logged. */
    g_assert_cmphex(bridge_l(qts, PCI_VENDOR_ID), ==, 0xac28104c);
    g_assert_cmphex(bridge_l(qts, 0x3c) & 0xff, ==, 0);
    for (unsigned i = 0; i < G_N_ELEMENTS(extension); i++) {
        bridge_wl(qts, extension[i], 0xffffffff);
        g_assert_cmphex(bridge_l(qts, extension[i]), ==, 0);
    }
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, &error));
    g_assert_no_error(error);
    for (unsigned i = 0; i < G_N_ELEMENTS(extension); i++) {
        g_autofree char *write = g_strdup_printf(
            "extension register write at 0x%x not modelled", extension[i]);
        g_autofree char *read = g_strdup_printf(
            "extension register read at 0x%x not modelled", extension[i]);

        g_assert_nonnull(strstr(log, write));
        g_assert_nonnull(strstr(log, read));
    }
    g_assert_null(strstr(log, "extension register read at 0x0 "));
    g_assert_null(strstr(log, "extension register read at 0x3c "));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* Program the child's DMA registers through window 0, then run a fill. */
static uint32_t child_dma(QTestState *qts, uint32_t seed)
{
    qtest_writel(qts, WINDOW0 + REG_ADDRESS, DMA_ADDR);
    qtest_writel(qts, WINDOW0 + REG_LENGTH, 4);
    qtest_writel(qts, WINDOW0 + REG_SEED, seed);
    qtest_writel(qts, WINDOW0 + REG_GO, GO_FILL);
    return qtest_readl(qts, WINDOW0 + REG_RESULT);
}

static unsigned ram_byte_sum(QTestState *qts)
{
    uint8_t buf[4];
    unsigned sum = 0;

    qtest_memread(qts, TARGET + RAM_BUFFER, buf, sizeof(buf));
    for (unsigned i = 0; i < sizeof(buf); i++) {
        sum += buf[i];
    }
    return sum;
}

/*
 * A secondary device's DMA goes upstream only while the bridge's own bus
 * master bit is set (SCPS053B p. 4-3), whatever the device's.
 */
static void test_bus_master_gate(void)
{
    QTestState *qts = start_mapped("");

    number_buses(qts);
    child_select(qts);
    child_wl(qts, PCI_BASE_ADDRESS_0, PCI_MEM_BASE);
    child_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    bridge_wl(qts, PCI_MEMORY_BASE, 0x04000400);
    bridge_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY);
    window0(qts, PCI_MEM_BASE, true);
    qtest_writeq(qts, HEAD0 + 0x80, 0);

    /* The device masters, the bridge does not: the transfer fails. */
    g_assert_cmpuint(child_dma(qts, 0x11), !=, 0);
    g_assert_cmpuint(ram_byte_sum(qts), ==, 0);
    bridge_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    g_assert_cmpuint(child_dma(qts, 0x11), ==, 0);
    g_assert_cmpuint(ram_byte_sum(qts), ==, 0x11 + 0x12 + 0x13 + 0x14);
    qtest_quit(qts);
}

/*
 * The part arbitrates nine secondary masters; the model has no arbiter, so
 * a tenth and later device works, here the last of eleven on the bus.
 */
static void test_more_than_nine_masters(void)
{
    const unsigned last = CHILD_DEV + 10;
    GString *devices = g_string_new("");
    QTestState *qts;

    for (unsigned dev = CHILD_DEV + 1; dev <= last; dev++) {
        g_string_append_printf(devices, "-device sgi-bridge-dma-test,"
            "bus=br,addr=%x,vendor-id=0xfeed,device-id=0x%x ",
            dev, 0x3510 + dev);
    }
    qts = qtest_initf("-M none -cpu R10000 -S -d unimp,guest_errors "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ti-pci2050,id=br,bus=pic-head-0.0,addr=2 "
        "-device sgi-bridge-dma-test,id=child,bus=br,addr=%d,"
        "vendor-id=0xfeed,device-id=0x3510 %s", CHILD_DEV, devices->str);
    g_string_free(devices, true);
    qtest_sysbus_mmio_map(qts, PIC, 0, BASE);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);

    number_buses(qts);
    for (unsigned dev = CHILD_DEV; dev <= last; dev++) {
        qtest_writeq(qts, TYPE1_SELECT, (uint64_t)SEC_BUS << 16 | dev << 11);
        g_assert_cmphex(child_l(qts, PCI_VENDOR_ID), ==,
                        (dev == CHILD_DEV ? 0x3510 : 0x3510 + dev) << 16 |
                        0xfeed);
    }
    qtest_writeq(qts, TYPE1_SELECT, (uint64_t)SEC_BUS << 16 | last << 11);
    child_wl(qts, PCI_BASE_ADDRESS_0, PCI_MEM_BASE);
    child_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    bridge_wl(qts, PCI_MEMORY_BASE, 0x04000400);
    bridge_wl(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    window0(qts, PCI_MEM_BASE, true);
    qtest_writeq(qts, HEAD0 + 0x80, 0);
    g_assert_cmpuint(child_dma(qts, 0x11), ==, 0);
    g_assert_cmpuint(ram_byte_sum(qts), ==, 0x11 + 0x12 + 0x13 + 0x14);
    qtest_quit(qts);
}

static void test_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("ti-pci2050-mig-XXXXXX", &error);
    g_autofree char *sock = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    sock = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", sock);
    from = start_mapped("");
    to = start("-incoming defer");

    number_buses(from);
    bridge_wl(from, PCI_MEMORY_BASE, 0x04000400);
    bridge_wl(from, PCI_IO_BASE, 0x00001111);
    bridge_wl(from, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_IO);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    qtest_sysbus_mmio_map(to, PIC, 0, BASE);
    g_assert_cmphex(bridge_l(to, PCI_PRIMARY_BUS) & 0xffffff, ==,
                    bridge_l(from, PCI_PRIMARY_BUS) & 0xffffff);
    g_assert_cmphex(bridge_l(to, PCI_MEMORY_BASE), ==, 0x04000400);
    g_assert_cmphex(bridge_l(to, PCI_IO_BASE) & 0xffff, ==, 0x1111);
    g_assert_cmphex(bridge_l(to, PCI_COMMAND) & 3, ==, 3);
    qtest_quit(from);
    qtest_quit(to);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ti-pci2050/identity", test_identity);
    qtest_add_func("ti-pci2050/status-registers", test_status_registers);
    qtest_add_func("ti-pci2050/no-capability-list", test_no_capability_list);
    qtest_add_func("ti-pci2050/command-and-bus-numbers",
                   test_command_and_bus_numbers);
    qtest_add_func("ti-pci2050/type1-walk", test_type1_walk);
    qtest_add_func("ti-pci2050/memory-forwarding", test_memory_forwarding);
    qtest_add_func("ti-pci2050/io-forwarding", test_io_forwarding);
    qtest_add_func("ti-pci2050/secondary-device-range",
                   test_secondary_device_range);
    qtest_add_func("ti-pci2050/extension-registers",
                   test_extension_registers);
    qtest_add_func("ti-pci2050/bus-master-gate", test_bus_master_gate);
    qtest_add_func("ti-pci2050/more-than-nine-masters",
                   test_more_than_nine_masters);
    qtest_add_func("ti-pci2050/interrupt-swizzle", test_interrupt_swizzle);
    qtest_add_func("ti-pci2050/migration", test_migration);
    return g_test_run();
}
