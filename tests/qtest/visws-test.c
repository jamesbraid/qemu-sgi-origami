/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The Visual Workstation 320 and 540 machines: limits, memory map, wiring.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "prereq.h"
#include "hw/core/registerfields.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "hw/core/registerfields.h"
#include "../../hw/i386/sgi/sgi-piix4-regs.h"
#include "../../hw/i386/sgi/pc87307-regs.h"
#include "../../hw/i386/sgi/lithium.h"
#include "../../hw/i386/sgi/cobalt_mc.h"

#define COBALT "/machine/cobalt"
#define SIO_CFG PC87307_CFG_INDEX_PORT
#define SIO_GPIO PC87307_GPIO_BASE
#define SIO_PM PC87307_PM_BASE
#define GPI     (PIIX4_PM_BASE + A_PIIX4_GPIREG)
#define GPO     (PIIX4_PM_BASE + A_PIIX4_GPOREG)
#define WIN_A ((uint64_t)LITHIUM_PCI_A_PHYS)
#define WIN_B ((uint64_t)LITHIUM_PCI_B_PHYS)
#define STAMP ((uint64_t)LITHIUM_STAMP_PHYS + A_LITHIUM_BUILD_STAMP)
#define MEM_A ((uint64_t)LITHIUM_BRIDGE_A_PCI_MEM_PHYS)
#define MEM_B ((uint64_t)LITHIUM_BRIDGE_B_PCI_MEM_PHYS)
#define PCI_MEM_BASE LITHIUM_PCI_MEM_BUS_BASE
/* The generated header gives no physical base for the memory controller. */
#define BANK(i) (0xc6000000ULL + A_COBALT_MC_BANK + \
                 COBALT_MC_BANK_STRIDE * (i))
#define FLASH 0xfff80000ULL
#define FLASH_SIZE (512 * 1024)
#define ENV 0x7a000
#define EDU_IRQ_RAISE 0x60
#define EDU_IRQ_LOWER 0x64
#define NO_NIC "-nic none "
#define SECOND 1000000000ULL

typedef struct {
    const char *name;
    unsigned board_type;
    unsigned max_cpus;
    const char *max_ram;
    uint64_t max_ram_bytes;
} Product;

static const Product products[] = {
    { "visws320", 0, 2, "1G", 1ULL << 30 },
    { "visws540", 1, 4, "2G", 2ULL << 30 },
};

static uint32_t le32(const void *p)
{
    return ldl_le_p(p);
}

static uint16_t le16(const void *p)
{
    return lduw_le_p(p);
}

static char *tmp_dir;
static char *log_path;
static unsigned serial;

static QTestState *start(const Product *p, const char *args)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    return qtest_initf("-machine %s -d unimp,guest_errors -D %s %s",
                       p->name, log_path, args);
}

/* The log is written as the machine runs, so give it a moment. */
static bool log_has(const char *text)
{
    for (unsigned i = 0; i < 50; i++) {
        g_autofree char *contents = NULL;

        if (g_file_get_contents(log_path, &contents, NULL, NULL) &&
            strstr(contents, text)) {
            return true;
        }
        g_usleep(100000);
    }
    return false;
}

/* For a machine that has quit: the log is complete, so no waiting. */
static bool log_final_has(const char *text)
{
    g_autofree char *contents = NULL;

    return g_file_get_contents(log_path, &contents, NULL, NULL) &&
           strstr(contents, text);
}

static uint32_t cfg(unsigned bus, unsigned dev, unsigned fn, unsigned reg)
{
    return 0x80000000 | bus << 16 | dev << 11 | fn << 8 | reg;
}

static uint32_t port_read(QTestState *qts, uint32_t addr)
{
    qtest_outl(qts, 0xcf8, addr);
    return qtest_inl(qts, 0xcfc);
}

static void port_write(QTestState *qts, uint32_t addr, uint32_t val)
{
    qtest_outl(qts, 0xcf8, addr);
    qtest_outl(qts, 0xcfc, val);
}

static uint8_t sio_read(QTestState *qts, uint8_t index)
{
    qtest_outb(qts, SIO_CFG + A_PC87307_CFG_INDEX, index);
    return qtest_inb(qts, SIO_CFG + A_PC87307_CFG_DATA);
}

static void sio_write(QTestState *qts, uint8_t index, uint8_t val)
{
    qtest_outb(qts, SIO_CFG + A_PC87307_CFG_INDEX, index);
    qtest_outb(qts, SIO_CFG + A_PC87307_CFG_DATA, val);
}

/* XBCS, the PIIX4's BIOS chip select register: a byte in its dword. */
static void xbcs(QTestState *qts, uint8_t val)
{
    qtest_outl(qts, 0xcf8, cfg(0, 4, 0, A_PIIX4_F0_XBCS & ~3));
    qtest_outb(qts, 0xcfc + (A_PIIX4_F0_XBCS & 3), val);
}

/* The wires of all sixteen Cobalt entries, as a bit mask. */
static unsigned lines(QTestState *qts)
{
    unsigned mask = 0;

    for (unsigned n = 0; n < 16; n++) {
        mask |= qtest_get_irq(qts, n) << n;
    }
    return mask;
}

static void intercept_cobalt(QTestState *qts)
{
    qtest_irq_intercept_in(qts, COBALT);
    qtest_writew(qts, WIN_A + A_LITHIUM_INT_ENABLE, 0x00ff);
    qtest_writew(qts, WIN_B + A_LITHIUM_INT_ENABLE, 0x00ff);
}

/* The firmware puts the power management block, and so GPIREG, at 0xf80. */
static void enable_pm(QTestState *qts)
{
    port_write(qts, cfg(0, 4, 3, A_PIIX4_F3_PMBA), PIIX4_PM_BASE);
    port_write(qts, cfg(0, 4, 3, A_PIIX4_F3_PMREGMISC),
               R_PIIX4_F3_PMREGMISC_PMIOSE_MASK);
}

static void identity(const void *data)
{
    const Product *p = data;
    QTestState *qts = start(p, "");

    g_assert_cmphex(qtest_readl(qts, 0xc2000008), ==, 0xa4);
    g_assert_cmphex(qtest_readl(qts, WIN_A), ==,
                    LITHIUM_DEVICE_ID << 16 | LITHIUM_VENDOR_ID);
    g_assert_cmphex(qtest_readl(qts, WIN_B), ==,
                    LITHIUM_DEVICE_ID << 16 | LITHIUM_VENDOR_ID);
    g_assert_cmphex(qtest_readl(qts, STAMP), ==,
                    LITHIUM_BUILD_STAMP_GENERATION_5);
    /* Bridge B is bus 0 and bridge A bus 1. */
    g_assert_cmphex(qtest_readb(qts, WIN_B + A_LITHIUM_BUS_NUMBER), ==, 0);
    g_assert_cmphex(qtest_readb(qts, WIN_A + A_LITHIUM_BUS_NUMBER), ==, 1);
    /* The PIIX4's four functions are on bus 0, device 4. */
    for (unsigned fn = 0; fn < 4; fn++) {
        g_assert_cmphex(port_read(qts, cfg(0, 4, fn, 0)), ==,
                        0x71108086 + 0x10000 * fn);
    }
    g_assert_cmphex(sio_read(qts, A_PC87307_SID), ==, 0xc0);
    g_assert_cmphex(qtest_inb(qts, GPI + 2), ==, 0xff);
    enable_pm(qts);
    g_assert_cmphex(qtest_inb(qts, GPI + 2), ==,
                    p->board_type << (R_PIIX4_GPIREG_BOARD_ID_SHIFT - 16));
    g_assert_cmphex(qtest_inb(qts, GPI + 1) & (R_PIIX4_GPIREG_GPI15_MASK >> 8),
                    ==,
                    0);
    /* 128 MiB of RAM from 0, filling one bank, and A20 open. */
    qtest_writel(qts, 0, 0x11111111);
    qtest_writel(qts, 0x100000, 0x22222222);
    qtest_writel(qts, 0x8000000 - 4, 0x33333333);
    g_assert_cmphex(qtest_readl(qts, 0), ==, 0x11111111);
    g_assert_cmphex(qtest_readl(qts, 0x8000000 - 4), ==, 0x33333333);
    g_assert_cmphex(qtest_readl(qts, BANK(0)), ==, COBALT_MC_BANK_FULL);
    g_assert_cmphex(qtest_readl(qts, BANK(1)), ==, 0);
    qtest_quit(qts);
}

/* The Super I/O's GPIO data is the board revision. */
static void board_revision(const void *data)
{
    QTestState *qts = start(data, "");

    sio_write(qts, A_PC87307_LDN, 8);
    sio_write(qts, A_PC87307_LD8_BASE_MSB, SIO_PM >> 8);
    sio_write(qts, A_PC87307_LD8_BASE_LSB, SIO_PM & 0xff);
    sio_write(qts, A_PC87307_LD8_ACTIVATE, R_PC87307_LD8_ACTIVATE_ACTIVE_MASK);
    sio_write(qts, A_PC87307_LDN, 7);
    sio_write(qts, A_PC87307_LD7_BASE_MSB, SIO_GPIO >> 8);
    sio_write(qts, A_PC87307_LD7_BASE_LSB, SIO_GPIO & 0xff);
    sio_write(qts, A_PC87307_LD7_ACTIVATE, R_PC87307_LD7_ACTIVATE_ACTIVE_MASK);
    qtest_outb(qts, SIO_PM + A_PC87307_PM_INDEX, A_PC87307_FER2);
    qtest_outb(qts, SIO_PM + A_PC87307_PM_DATA,
               qtest_inb(qts, SIO_PM + A_PC87307_PM_DATA) |
                   R_PC87307_FER2_GPIO_MASK);
    g_assert_cmphex(qtest_inb(qts, SIO_GPIO + A_PC87307_P1_DATA) &
                    R_PC87307_P1_DATA_BOARD_REV_MASK, ==, 0x11);
    /*
     * The PROM puts the SMBus at 0xfd0. It is not 64-byte aligned, so it
     * must not cover the Super I/O's GPIO and power management ports.
     */
    port_write(qts, cfg(0, 4, 3, A_PIIX4_F3_SMBBA), PIIX4_SMB_BASE | 1);
    port_write(qts, cfg(0, 4, 3, A_PIIX4_F3_SMBHSTCFG & ~3),
               0x09 << 8 * (A_PIIX4_F3_SMBHSTCFG & 3));
    g_assert_cmphex(qtest_inb(qts, SIO_GPIO + A_PC87307_P1_DATA) &
                    R_PC87307_P1_DATA_BOARD_REV_MASK, ==, 0x11);
    qtest_quit(qts);
}

static void gpio_and_cmos(const void *data)
{
    QTestState *qts = start(data, "");

    enable_pm(qts);
    /* The PIIX4's general-purpose output bytes are latches. */
    g_assert_cmphex(qtest_inb(qts, GPO + 1), ==, 0xbf);
    g_assert_cmphex(qtest_inb(qts, GPO + 3), ==, 0x7f);
    qtest_outb(qts, GPO + 3, 0x6f);
    g_assert_cmphex(qtest_inb(qts, GPO + 3), ==, 0x6f);
    qtest_outb(qts, GPI + 2, 0xff);
    g_assert_true(log_has("write to read-only GPIREG"));
    /* The extended CMOS bank answers once register 0xcb bit 2 is set. */
    qtest_outb(qts, A_PIIX4_RTCEI, 0x85);
    qtest_outb(qts, A_PIIX4_RTCED, 0x5a);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCED), ==, 0xff);
    port_write(qts, cfg(0, 4, 0, A_PIIX4_F0_RTCCFG & ~3),
               0x25 << 8 * (A_PIIX4_F0_RTCCFG & 3));
    qtest_outb(qts, A_PIIX4_RTCEI, 0x85);
    qtest_outb(qts, A_PIIX4_RTCED, 0x5a);
    qtest_outb(qts, A_PIIX4_RTCEI, 0x05);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCED), ==, 0x5a);
    qtest_outb(qts, A_PIIX4_RTCI, 0x05);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCD), ==, 0);
    qtest_quit(qts);
}

static void rtccfg(QTestState *qts, uint8_t val)
{
    qtest_outl(qts, 0xcf8, cfg(0, 4, 0, A_PIIX4_F0_RTCCFG & ~3));
    qtest_outb(qts, 0xcfc + (A_PIIX4_F0_RTCCFG & 3), val);
}

static void cmos_write(QTestState *qts, uint8_t index, uint8_t val)
{
    qtest_outb(qts, A_PIIX4_RTCI, index);
    qtest_outb(qts, A_PIIX4_RTCD, val);
}

static uint8_t cmos_read(QTestState *qts, uint8_t index)
{
    qtest_outb(qts, A_PIIX4_RTCI, index);
    return qtest_inb(qts, A_PIIX4_RTCD);
}

static void auto_continue(const void *data)
{
    const Product *p = data;
    g_autofree char *on = g_strdup_printf("%s,auto-continue=on", p->name);
    QTestState *qts = start(p, NO_NIC);

    g_assert_cmphex(cmos_read(qts, 0x7d), ==, 0);
    g_assert_cmphex(cmos_read(qts, 0x7e), ==, 0);
    qtest_quit(qts);

    /* The PROM consumes the marker, so a reset has to write it again. */
    qts = qtest_initf("-machine %s " NO_NIC, on);
    for (unsigned i = 0; i < 2; i++) {
        g_assert_cmphex(cmos_read(qts, 0x7d), ==, 0xbb);
        g_assert_cmphex(cmos_read(qts, 0x7e), ==, 0x71);
        cmos_write(qts, 0x7e, 0x8e);
        qtest_system_reset(qts);
    }
    qtest_quit(qts);
}

/* The PIIX4's and the Super I/O's clock RAMs share ports 0x70 and 0x71. */
static void two_cmos(const void *data)
{
    QTestState *qts = start(data, "");

    /* Bit 0 is set at reset: the PIIX4's RAM, where the bank codes go. */
    cmos_write(qts, 0x2e, 0x11);
    cmos_write(qts, 0x30, 0x22);
    g_assert_cmphex(cmos_read(qts, 0x2e), ==, 0x11);

    /* Clear, as the firmware does for the tag and the marker. */
    rtccfg(qts, 0x24);
    g_assert_cmphex(cmos_read(qts, 0x2e), ==, 0);
    g_assert_cmphex(cmos_read(qts, 0x30), ==, 0);
    cmos_write(qts, 0x2e, 0xa5);
    cmos_write(qts, 0x3f, 0x33);
    g_assert_cmphex(cmos_read(qts, 0x2e), ==, 0xa5);

    rtccfg(qts, 0x25);
    g_assert_cmphex(cmos_read(qts, 0x2e), ==, 0x11);
    g_assert_cmphex(cmos_read(qts, 0x30), ==, 0x22);
    g_assert_cmphex(cmos_read(qts, 0x3f), ==, 0);

    rtccfg(qts, 0x24);
    g_assert_cmphex(cmos_read(qts, 0x2e), ==, 0xa5);
    g_assert_cmphex(cmos_read(qts, 0x3f), ==, 0x33);
    g_assert_cmphex(cmos_read(qts, 0x30), ==, 0);
    qtest_quit(qts);
}

static void cpus(const void *data)
{
    const Product *p = data;
    g_autofree char *args = g_strdup_printf("-smp %u", p->max_cpus);
    QTestState *qts = start(p, args);
    g_autoptr(QDict) reply = qtest_qmp(qts,
                                       "{'execute': 'query-cpus-fast'}");
    g_autofree char *regs = qtest_hmp(qts, "info registers -a");
    const QListEntry *entry;
    const char *hlt = regs;
    unsigned n = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(reply, "return"), entry) {
        QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
        g_autoptr(QDict) id = qtest_qmp(qts,
            "{'execute': 'qom-get', 'arguments': {'path': %s, "
            "'property': 'apic-id'}}", qdict_get_str(cpu, "qom-path"));

        g_assert_cmpint(qdict_get_int(id, "return"), ==, n++);
    }
    g_assert_cmpuint(n, ==, p->max_cpus);
    /* Only the boot processor runs until it wakes the others. */
    for (unsigned i = 0; i < n; i++) {
        hlt = strstr(hlt, "HLT=");
        g_assert_nonnull(hlt);
        g_assert_cmpint(hlt[4] - '0', ==, i != 0);
        hlt++;
    }
    qtest_quit(qts);
}

static bool fails_with(const char *machine, const char *more, const char *text)
{
    g_autofree char *err = NULL;
    g_autofree char *cmd = g_strdup_printf("%s -machine %s %s -display none "
                                           "-nodefaults -S",
                                           qtest_qemu_binary(NULL), machine,
                                           more);
    g_auto(GStrv) argv = NULL;
    int status;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL,
                               NULL, NULL, NULL, &err, &status, NULL));
    return !g_spawn_check_exit_status(status, NULL) && strstr(err, text);
}

static void limits(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(products); i++) {
        const Product *p = &products[i];
        g_autofree char *args = g_strdup_printf("-m %s -smp %u",
                                                p->max_ram, p->max_cpus);
        QTestState *qts = start(p, args);

        /* The limits are accepted, and the banks follow the RAM size. */
        unsigned banks = p->max_ram_bytes / (128 << 20);

        g_assert_cmphex(qtest_readl(qts, BANK(banks - 1)), ==,
                        COBALT_MC_BANK_FULL);
        if (banks < 16) {
            g_assert_cmphex(qtest_readl(qts, BANK(banks)), ==, 0);
        }
        qtest_writel(qts, p->max_ram_bytes - 4, 0xdeadbeef);
        g_assert_cmphex(qtest_readl(qts, p->max_ram_bytes - 4), ==,
                        0xdeadbeef);
        qtest_quit(qts);

        g_assert_true(fails_with(p->name, "-m 64M", "multiple of 128 MiB"));
        g_assert_true(fails_with(p->name, "-m 192M", "multiple of 128 MiB"));
        g_assert_true(fails_with(p->name,
                                 p->board_type ? "-m 2176M" : "-m 1152M",
                                 "RAM is at most"));
        g_assert_true(fails_with(p->name, p->board_type ? "-smp 5" : "-smp 3",
                                 "Invalid SMP CPUs"));
        g_assert_true(fails_with(p->name, "-kernel /dev/null",
                                 "direct kernel loading"));
    }
}

/* The eight-bit write that makes a device raise its software interrupt. */
static void edu_irq(QTestState *qts, uint64_t reg, bool raise)
{
    qtest_writel(qts, reg + (raise ? EDU_IRQ_RAISE : EDU_IRQ_LOWER), 1);
}

static void edu_enable(QTestState *qts, unsigned bus, unsigned dev,
                       uint32_t bar)
{
    port_write(qts, cfg(bus, dev, 0, 0x10), bar);
    port_write(qts, cfg(bus, dev, 0, 0x04), 0x0006);
}

/* A device behind each bridge reaches the entry the HAL's table gives. */
static void wiring_pci(const void *data)
{
    QTestState *qts = start(data, NO_NIC "-device edu,bus=pci.1,addr=1 "
                                  "-device edu,bus=pci.0,addr=2");

    intercept_cobalt(qts);
    edu_enable(qts, 1, 1, PCI_MEM_BASE);
    edu_enable(qts, 0, 2, PCI_MEM_BASE);
    edu_irq(qts, MEM_A, true);
    g_assert_cmphex(lines(qts), ==, 1 << 1);
    edu_irq(qts, MEM_A, false);
    edu_irq(qts, MEM_B, true);
    g_assert_cmphex(lines(qts), ==, 1 << 10);
    edu_irq(qts, MEM_B, false);
    g_assert_cmphex(lines(qts), ==, 0);
    qtest_quit(qts);
}

/* The Ethernet is an i82557 at device 3 of bridge A, pin A to entry 3. */
static void wiring_ethernet(const void *data)
{
    QTestState *qts = start(data, "-nic user,model=i82557b");

    intercept_cobalt(qts);
    g_assert_cmphex(port_read(qts, cfg(1, 3, 0, 0)), ==, 0x12298086);
    g_assert_cmphex(port_read(qts, cfg(1, 3, 0, 8)) & 0xff, ==, 2);
    port_write(qts, cfg(1, 3, 0, 0x10), PCI_MEM_BASE);
    port_write(qts, cfg(1, 3, 0, 0x04), 0x0006);
    qtest_writeb(qts, MEM_A + 3, 0x02);     /* software interrupt */
    g_assert_cmphex(lines(qts), ==, 1 << 3);
    /* Windows' ISR ignores an interrupt while the mask byte reads nonzero. */
    g_assert_cmphex(qtest_readl(qts, MEM_A) >> 24, ==, 0);
    qtest_writeb(qts, MEM_A + 3, 0x03);
    g_assert_cmphex(qtest_readb(qts, MEM_A + 3), ==, 0x01);
    qtest_writeb(qts, MEM_A + 3, 0x02);
    qtest_writeb(qts, MEM_A + 1, 0x04);     /* acknowledge */
    g_assert_cmphex(lines(qts), ==, 0);
    /* The USB function uses pin D, which bridge B routes to entry 7. */
    g_assert_cmphex(port_read(qts, cfg(0, 4, 2, A_PIIX4_F2_INTPN & ~3)) >>
                    8 * (A_PIIX4_F2_INTPN & 3) & 0xff, ==, 4);
    qtest_quit(qts);
}

/* The PROM wants 08:00:69; an address the user picked is kept. */
static void ethernet_address(const void *data)
{
    QTestState *qts = start(data, "-nic user,model=i82557b");
    g_autofree char *net = qtest_hmp(qts, "info network");

    g_assert_nonnull(strstr(net, "macaddr=08:00:69:12:34:56"));
    qtest_quit(qts);

    qts = start(data, "-nic user,model=i82557b,mac=52:54:00:aa:bb:cc");
    g_free(net);
    net = qtest_hmp(qts, "info network");
    g_assert_nonnull(strstr(net, "macaddr=52:54:00:aa:bb:cc"));
    qtest_quit(qts);

    qts = start(data, "-nic user,model=i82557b,mac=52:54:00:12:34:56");
    g_free(net);
    net = qtest_hmp(qts, "info network");
    g_assert_nonnull(strstr(net, "macaddr=52:54:00:12:34:56"));
    qtest_quit(qts);
}

/* The onboard Ethernet has no boot ROM, so the PROM's ROM probe finds none. */
static void ethernet_no_boot_rom(const void *data)
{
    QTestState *qts = start(data, "-nic user,model=i82557b");

    port_write(qts, cfg(1, 3, 0, 0x30), 0xfffffffe);
    g_assert_cmphex(port_read(qts, cfg(1, 3, 0, 0x30)), ==, 0);
    qtest_quit(qts);
}

/* An ISP1080 card at device 0 of bridge A: the PROM probe, pin A to entry 0. */
static void wiring_scsi(const void *data)
{
    QTestState *qts = start(data, NO_NIC "-device qlogic-isp1080,bus=pci.1,"
                                  "addr=0");
    uint32_t ids = port_read(qts, cfg(1, 0, 0, 0));

    intercept_cobalt(qts);
    g_assert_cmphex(ids, ==, 0x10801077);
    g_assert_cmphex(port_read(qts, cfg(1, 0, 0, 0x30)), ==, 0);
    port_write(qts, cfg(1, 0, 0, 0x10), 0x9001);
    port_write(qts, cfg(1, 0, 0, 0x04), 0x0005);
    /* Bridge A decodes ports 0x8000 and up; the PROM starts at 0x9000. */
    qtest_outw(qts, 0x9008, 1);
    qtest_outw(qts, 0x90c0, 0x1000);
    qtest_outw(qts, 0x90c0, 0x3000);
    qtest_outw(qts, 0x90c0, 0x9000);
    g_assert_cmphex(qtest_inw(qts, 0x9070), ==, 0);
    g_assert_cmphex(qtest_inw(qts, 0x9072), ==, 0x4953);
    g_assert_cmphex(qtest_inw(qts, 0x9078), ==, 1);

    /* A completed mailbox command interrupts: enable, then submit a no-op. */
    qtest_outw(qts, 0x9008, 0x0006);
    qtest_outw(qts, 0x90c0, 0x5000);
    g_assert_cmphex(lines(qts), ==, 1 << 0);
    qtest_outw(qts, 0x90c0, 0x7000);
    qtest_outw(qts, 0x900c, 0);
    g_assert_cmphex(lines(qts), ==, 0);
    qtest_quit(qts);
}

/* UART 1 reaches the 8259 and the 8259 pair reaches entry 12. */
static void wiring_8259(const void *data)
{
    QTestState *qts = start(data, "");

    intercept_cobalt(qts);
    sio_write(qts, A_PC87307_LDN, 6);
    sio_write(qts, A_PC87307_LD6_ACTIVATE, R_PC87307_LD6_ACTIVATE_ACTIVE_MASK);
    qtest_outb(qts, 0x20, 0x11);
    qtest_outb(qts, 0x21, 0x08);
    qtest_outb(qts, 0x21, 0x04);
    qtest_outb(qts, 0x21, 0x01);
    qtest_outb(qts, 0x21, 0xff);
    qtest_outb(qts, 0x3fc, 0x08);
    qtest_outb(qts, 0x3f9, 0x02);
    g_assert_cmphex(lines(qts), ==, 0);
    qtest_outb(qts, 0x21, 0xef);
    g_assert_cmphex(lines(qts), ==, 1 << 12);
    /* Software finds the input by polling. */
    qtest_outb(qts, 0x20, 0x0c);
    g_assert_cmphex(qtest_inb(qts, 0x20), ==, 0x84);
    qtest_outb(qts, 0x3f9, 0);
    qtest_outb(qts, 0x20, 0x64);
    g_assert_cmphex(lines(qts), ==, 0);
    qtest_quit(qts);
}

/* The IDE channels bypass the 8259: primary to entry 4, secondary to 2. */
static void wiring_ide(const void *data)
{
    const Product *p = data;
    QTestState *qts = start(p, "-drive if=ide,index=0,file=null-co://,"
                               "format=raw -drive if=ide,index=2,"
                               "file=null-co://,format=raw");

    intercept_cobalt(qts);
    /* Bus-master I/O at 0x6000, inside bridge B's ports. */
    port_write(qts, cfg(0, 4, 1, A_PIIX4_F1_BMIBA), 0x6001);
    port_write(qts, cfg(0, 4, 1, A_PIIX4_F1_PCICMD),
               R_PIIX4_F1_PCICMD_IOSE_MASK);
    qtest_outb(qts, 0x1f7, 0xec);
    g_assert_cmphex(lines(qts), ==, 1 << 4);
    g_assert_cmphex(qtest_inb(qts, 0x6000 + A_PIIX4_BM_STATUS) &
                    R_PIIX4_BM_STATUS_IRQ_MASK, ==, R_PIIX4_BM_STATUS_IRQ_MASK);
    qtest_inb(qts, 0x1f7);
    g_assert_cmphex(lines(qts), ==, 0);
    g_assert_cmphex(qtest_inb(qts, 0x6000 + A_PIIX4_BM_STATUS_SEC) &
                    R_PIIX4_BM_STATUS_SEC_IRQ_MASK, ==, 0);
    qtest_outb(qts, 0x177, 0xec);
    g_assert_cmphex(lines(qts), ==, p->board_type ? 0 : 1 << 2);
    g_assert_cmphex(qtest_inb(qts, 0x6000 + A_PIIX4_BM_STATUS_SEC) &
                    R_PIIX4_BM_STATUS_SEC_IRQ_MASK, ==,
                        R_PIIX4_BM_STATUS_SEC_IRQ_MASK);
    qtest_inb(qts, 0x177);
    g_assert_cmphex(lines(qts), ==, 0);
    qtest_quit(qts);
}

/* The PROM asks a CD drive for all mode pages, and stops at an error. */
static void atapi_mode_sense(const void *data)
{
    static const uint16_t packet[6] = { 0x005a, 0x003f, 0, 0, 0x00fe, 0 };
    static const uint16_t expect[][2] = {
        { 0, 0x3400 }, { 1, 0x0070 }, { 4, 0x0601 }, { 8, 0x0e0e },
        { 16, 0x142a },
    };
    QTestState *qts = start(data, "-drive if=ide,index=0,media=cdrom,"
                                  "file=null-co://,format=raw");
    uint16_t reply[27];

    qtest_outb(qts, 0x1f6, 0xa0);
    qtest_outb(qts, 0x1f7, 0x08);   /* the PROM resets the drive first */
    qtest_outb(qts, 0x1f4, 0xfe);
    qtest_outb(qts, 0x1f5, 0);
    qtest_outb(qts, 0x1f7, 0xa0);
    g_assert_cmphex(qtest_inb(qts, 0x1f7) & 0x59, ==, 0x58);
    for (unsigned i = 0; i < ARRAY_SIZE(packet); i++) {
        qtest_outw(qts, 0x1f0, packet[i]);
    }
    /* A header and the three pages the model has: 54 bytes. */
    g_assert_cmphex(qtest_inb(qts, 0x1f7) & 0x59, ==, 0x58);
    g_assert_cmpuint(qtest_inb(qts, 0x1f4), ==, 54);
    for (unsigned i = 0; i < ARRAY_SIZE(reply); i++) {
        reply[i] = qtest_inw(qts, 0x1f0);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(expect); i++) {
        g_assert_cmphex(reply[expect[i][0]], ==, expect[i][1]);
    }
    g_assert_cmphex(qtest_inb(qts, 0x1f7) & 0x59, ==, 0x50);
    qtest_quit(qts);
}

/* The PIIX4's USB function, device 4 function 2, uses pin D: entry 7. */
static void wiring_usb(const void *data)
{
    QTestState *qts = start(data, "");
    QDict *rsp;

    intercept_cobalt(qts);
    port_write(qts, cfg(0, 4, 2, A_PIIX4_F2_USBBA), 0x6101);
    port_write(qts, cfg(0, 4, 2, A_PIIX4_F2_PCICMD), 0x0001);
    qtest_outw(qts, 0x6104, 0x2);       /* resume interrupt enable */
    qtest_outw(qts, 0x6100, 0x8);       /* global suspend */
    rsp = qtest_qmp(qts, "{'execute': 'device_add', 'arguments': "
                    "{'driver': 'usb-tablet', 'bus': 'usb-bus.0'}}");
    g_assert_true(qdict_haskey(rsp, "return"));
    qobject_unref(rsp);
    g_assert_cmphex(lines(qts), ==, 1 << 7);
    qtest_outw(qts, 0x6102, 0x4);       /* resume detect, write one to clear */
    g_assert_cmphex(lines(qts), ==, 0);
    qtest_quit(qts);
}

static void usb_io_enable(QTestState *qts)
{
    port_write(qts, cfg(0, 4, 2, A_PIIX4_F2_USBBA), 0x6101);
    port_write(qts, cfg(0, 4, 2, A_PIIX4_F2_PCICMD), 0x0001);
}

/* NT's USB driver writes the frame list base once, then resets the HC. */
static void usb_frame_list_survives_reset(const void *data)
{
    QTestState *qts = start(data, "");

    usb_io_enable(qts);
    qtest_outl(qts, 0x6108, 0x73f000);
    qtest_outw(qts, 0x6100, 0x84);      /* global reset */
    qtest_outw(qts, 0x6100, 0x80);
    g_assert_cmphex(qtest_inl(qts, 0x6108), ==, 0x73f000);
    qtest_outw(qts, 0x6100, 0x2);       /* host controller reset */
    g_assert_cmphex(qtest_inl(qts, 0x6108), ==, 0x73f000);
    qtest_outl(qts, 0x6100, 0x84);      /* 32-bit write, split in two */
    g_assert_cmphex(qtest_inl(qts, 0x6108), ==, 0x73f000);
    qtest_system_reset(qts);            /* a device reset clears it */
    usb_io_enable(qts);
    g_assert_cmphex(qtest_inl(qts, 0x6108), ==, 0);
    qtest_quit(qts);
}

static void reset(const void *data)
{
    const uint16_t ports[][2] = {
        { A_PIIX4_RC, R_PIIX4_RC_RCPU_MASK | R_PIIX4_RC_SRST_MASK }, { 0x64,
            0xfe }
    };

    for (unsigned i = 0; i < ARRAY_SIZE(ports); i++) {
        QTestState *qts = start(data, "");

        qtest_writel(qts, 0xc4000050, 0x2c);
        g_assert_cmphex(qtest_readl(qts, 0xc4000050), ==, 0x2c);
        qtest_outb(qts, ports[i][0], ports[i][1]);
        qtest_qmp_eventwait(qts, "RESET");
        g_assert_cmphex(qtest_readl(qts, 0xc4000050), ==, 0x10000);
        qtest_quit(qts);
    }
}

static void unclaimed(const void *data)
{
    QTestState *qts = start(data, "");

    /* PCI memory nothing claims is a master abort on both bridges. */
    g_assert_cmphex(qtest_readl(qts, 0xf2000000), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, 0xf6000000), ==, 0xffffffff);
    /* The Lithium-side block at 0xff004000 is not modelled. */
    g_assert_cmphex(qtest_readw(qts, 0xff004000), ==, 0xffff);
    qtest_writel(qts, 0xf8000100, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, 0xf8000100), ==, 0xffffffff);
    g_assert_true(log_has("write of 4 bytes at unclaimed 0xf8000100"));
    qtest_quit(qts);
}

static void flash_unlock(QTestState *qts)
{
    qtest_writew(qts, FLASH + 0xaaaa, 0xaa);
    qtest_writew(qts, FLASH + 0x5554, 0x55);
}

/* A flash image whose environment sector holds data, so it is not seeded. */
static QTestState *flash_with_env(const void *data, uint8_t *image,
                                  const char *path, const char *args)
{
    QTestState *qts;

    for (unsigned i = 0; i < FLASH_SIZE; i++) {
        image[i] = i * 7 + (i >> 8);
    }
    image[ENV] = 'x';
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = start(data, args);
    xbcs(qts, 0xf4);
    return qts;
}

static QTestState *flash_bios(const void *data, uint8_t *image)
{
    g_autofree char *path = g_strdup_printf("%s/flash-env.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf("-bios %s", path);

    return flash_with_env(data, image, path, args);
}

static void flash_erase_start(QTestState *qts)
{
    flash_unlock(qts);
    qtest_writew(qts, FLASH + 0xaaaa, 0x80);
    flash_unlock(qts);
    qtest_writew(qts, FLASH + ENV, 0x30);
}

/* A guest stalled for 10 ms still reads the window open, then busy 8 times. */
static void flash_erase_stall(const void *data)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    QTestState *qts = flash_bios(data, image);
    unsigned busy;
    uint16_t status;

    flash_erase_start(qts);
    qtest_clock_step(qts, 10 * SECOND / 1000);
    /* DQ7 and DQ3 are clear while the 50 us window is open. */
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV) & 0x88, ==, 0);
    /* Then DQ3 is set, DQ7 clear and DQ6 and DQ2 toggle while it erases. */
    status = qtest_readw(qts, FLASH + ENV);
    g_assert_cmphex(status & 0x88, ==, 0x08);
    g_assert_cmphex((status ^ qtest_readw(qts, FLASH + ENV)) & 0x44, ==, 0x44);
    busy = 2;
    while (qtest_readw(qts, FLASH + ENV) != 0xffff && busy < 64) {
        busy++;
    }
    /* The PROM needs three busy reads; the model gives eight. */
    g_assert_cmpuint(busy, >=, 3);
    g_assert_cmpuint(busy, <=, 8);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV + 8), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV - 0x1000), ==,
                    le16(image + ENV - 0x1000));
    qtest_quit(qts);
}

/* The window and the erase end by the clock, however often they are read. */
static void flash_erase_clock(const void *data)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    QTestState *qts = flash_bios(data, image);

    flash_erase_start(qts);
    for (unsigned i = 0; i < 100; i++) {
        g_assert_cmphex(qtest_readw(qts, FLASH + ENV) & 0x88, ==, 0);
    }
    qtest_clock_step(qts, 50 * 1000);
    for (unsigned i = 0; i < 100; i++) {
        g_assert_cmphex(qtest_readw(qts, FLASH + ENV) & 0x88, ==, 0x08);
    }
    qtest_clock_step(qts, 512 * 1000);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV), ==, 0xffff);
    qtest_quit(qts);
}

static void flash_word(QTestState *qts, const uint8_t *image, uint32_t off,
                       bool erased)
{
    g_assert_cmphex(qtest_readw(qts, FLASH + off), ==,
                    erased ? 0xffff : le16(image + off));
    g_assert_cmphex(le16(image + off), !=, 0xffff);
}

/* An erase covers its sector and no more; sectors in one window all go. */
static void flash_erase_sectors(const void *data)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    QTestState *qts = flash_bios(data, image);

    flash_erase_start(qts);
    qtest_clock_step(qts, SECOND);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV + 0x1ffe), ==, 0xffff);
    flash_word(qts, image, ENV - 2, false);
    flash_word(qts, image, ENV + 0x2000, false);

    flash_unlock(qts);
    qtest_writew(qts, FLASH + 0xaaaa, 0x80);
    flash_unlock(qts);
    qtest_writew(qts, FLASH + 0x78000, 0x30);
    qtest_writew(qts, FLASH + 0x7c000, 0x30);
    qtest_clock_step(qts, SECOND);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x78000), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x79ffe), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x7c000), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x7fffe), ==, 0xffff);
    flash_word(qts, image, 0x77ffe, false);
    qtest_quit(qts);
}

/* Erase and program through -drive reach the file; a program clears bits. */
static void flash_drive_persists(const void *data)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree uint8_t *file = NULL;
    g_autofree char *path = g_strdup_printf("%s/flash-drive.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf("-drive if=pflash,format=raw,"
                                            "file=%s", path);
    QTestState *qts = flash_with_env(data, image, path, args);
    gsize len;

    flash_erase_start(qts);
    qtest_clock_step(qts, SECOND);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV), ==, 0xffff);
    for (unsigned i = 0; i < 2; i++) {
        flash_unlock(qts);
        qtest_writew(qts, FLASH + 0xaaaa, 0xa0);
        qtest_writew(qts, FLASH + ENV + 8, i ? 0xff0f : 0x1234);
    }
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV + 8), ==, 0x1204);
    qtest_quit(qts);

    memset(image + ENV, 0xff, 0x2000);
    stw_le_p(image + ENV + 8, 0x1204);
    g_assert_true(g_file_get_contents(path, (char **)&file, &len, NULL));
    g_assert_cmpuint(len, ==, FLASH_SIZE);
    g_assert_cmpmem(file, len, image, FLASH_SIZE);
}

/* A reset command in the window aborts the erase and keeps the data. */
static void flash_erase_abort(const void *data)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    QTestState *qts = flash_bios(data, image);

    flash_erase_start(qts);
    qtest_writew(qts, FLASH, 0xf0);
    qtest_clock_step(qts, 5 * SECOND);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV + 8), ==,
                    le16(image + ENV + 8));
    qtest_quit(qts);
}

/*
 * Hand-assembled boot code and application-processor stub; the disassembly is
 * in the message of "tests/qtest: say what the visws wake-up bytes do".
 */
static const uint8_t wake_boot[] = {
    0xfa, 0xfc, 0x2e, 0x66, 0x0f, 0x01, 0x16, 0xf0, 0xc0, 0x0f, 0x20, 0xc0,
    0x0c, 0x01, 0x0f, 0x22, 0xc0, 0x66, 0xea, 0x19, 0xc0, 0xff, 0xff, 0x08,
    0x00, 0x66, 0xb8, 0x10, 0x00, 0x8e, 0xd8, 0x8e, 0xc0, 0x8e, 0xd0, 0xbc,
    0x00, 0x80, 0x00, 0x00, 0xbe, 0x00, 0x10, 0xff, 0xff, 0xbf, 0x00, 0x00,
    0x05, 0x00, 0xb9, 0x86, 0x00, 0x00, 0x00, 0xf3, 0xa4, 0x66, 0xc7, 0x05,
    0x00, 0x1e, 0x00, 0x00, 0x01, 0x00, 0xc6, 0x05, 0x06, 0x05, 0x00, 0x00,
    0x00, 0x81, 0x0d, 0xf0, 0x00, 0xe0, 0xfe, 0xff, 0x01, 0x00, 0x00, 0xbe,
    0x02, 0x1e, 0x00, 0x00, 0xc6, 0x06, 0x00, 0xa1, 0x20, 0x00, 0xe0, 0xfe,
    0xc1, 0xe8, 0x18, 0x88, 0x46, 0x01, 0xa1, 0x30, 0x00, 0xe0, 0xfe, 0x88,
    0x46, 0x02, 0xc6, 0x46, 0x03, 0x03, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x0f,
    0xa2, 0x89, 0x46, 0x04, 0x89, 0x56, 0x08, 0xc7, 0x05, 0x10, 0x03, 0xe0,
    0xfe, 0x00, 0x00, 0x00, 0x00, 0xc7, 0x05, 0x00, 0x03, 0xe0, 0xfe, 0x50,
    0x06, 0x0c, 0x00, 0xb9, 0x00, 0x00, 0x00, 0x01, 0x80, 0x3d, 0x06, 0x05,
    0x00, 0x00, 0xaa, 0x74, 0x02, 0xe2, 0xf5, 0xc7, 0x05, 0x10, 0x03, 0xe0,
    0xfe, 0x00, 0x00, 0x00, 0x01, 0xc7, 0x05, 0x00, 0x03, 0xe0, 0xfe, 0x00,
    0xc5, 0x0c, 0x00, 0xc7, 0x05, 0x10, 0x03, 0xe0, 0xfe, 0x00, 0x00, 0x00,
    0x01, 0xc7, 0x05, 0x00, 0x03, 0xe0, 0xfe, 0x00, 0x85, 0x0c, 0x00, 0xc7,
    0x05, 0x00, 0x06, 0x00, 0x00, 0x0d, 0x60, 0x00, 0x00, 0xf4, 0xeb, 0xfd,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00,
    0x00, 0x9b, 0xcf, 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00,
    0x17, 0x00, 0xd8, 0xc0, 0xff, 0xff,
};
static const uint8_t wake_stub[] = {
    0xfa, 0x2e, 0x66, 0x0f, 0x01, 0x16, 0x80, 0x00, 0x0f, 0x20, 0xc0, 0x0c,
    0x01, 0x0f, 0x22, 0xc0, 0x66, 0xea, 0x18, 0x00, 0x05, 0x00, 0x08, 0x00,
    0x66, 0xb8, 0x10, 0x00, 0x8e, 0xd8, 0x8e, 0xc0, 0x66, 0xf0, 0xff, 0x05,
    0x00, 0x1e, 0x00, 0x00, 0x0f, 0xb7, 0x05, 0x00, 0x1e, 0x00, 0x00, 0x48,
    0x6b, 0xf0, 0x14, 0x81, 0xc6, 0x02, 0x1e, 0x00, 0x00, 0xc6, 0x06, 0x00,
    0xa1, 0x20, 0x00, 0xe0, 0xfe, 0xc1, 0xe8, 0x18, 0x88, 0x46, 0x01, 0xa1,
    0x30, 0x00, 0xe0, 0xfe, 0x88, 0x46, 0x02, 0xc6, 0x46, 0x03, 0x01, 0xb8,
    0x01, 0x00, 0x00, 0x00, 0x0f, 0xa2, 0x89, 0x46, 0x04, 0x89, 0x56, 0x08,
    0xc6, 0x05, 0x06, 0x05, 0x00, 0x00, 0xaa, 0xf4, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0x9b, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00, 0x17, 0x00, 0x68, 0x00,
    0x05, 0x00,
};
#define WAKE_BOOT_AT 0x7c000
#define WAKE_STUB_AT 0x71000
#define WAKE_DONE 0x600d
#define WAKE_SPIN_AT 0x94
/*
 * The stub's "mov es, ax", which it does not need, as a PAUSE that ends the
 * processor's turn, or as a loop that never halts and counts its PAUSEs in
 * the dword at STUCK_TURNS + 4 * APIC id.
 */
#define WAKE_STUB_PAUSE_AT 0x1e
#define STUCK_TURNS 0x700
static const uint8_t pause_once[] = { 0xf3, 0x90 };
static const uint8_t pause_forever[] = {
    0xa1, 0x20, 0x00, 0xe0, 0xfe, 0xc1, 0xe8, 0x18, 0xff, 0x04, 0x85, 0x00,
    0x07, 0x00, 0x00, 0xf3, 0x90, 0xeb, 0xed,
};
/* Where the boot code loads the ICR's high and low words for each IPI. */
#define WAKE_SIPI_AT 0x7f
#define WAKE_INIT_AT(i) (0xa3 + 0x14 * (i))
#define WAKE_ICR_HIGH 6
#define WAKE_ICR_LOW 16
/*
 * A held INIT lets each started processor run once before it is retried. A
 * kick can end a turn before the PAUSE, so the tests allow one lost turn.
 */
#define INIT_HOLDS 4
#define INIT_HELD_LOG "INIT sent to a processor still in its start-up"

/* Physical APIC ids the IPIs go to; 0 is every processor but the sender. */
typedef struct {
    const uint8_t *stub;
    size_t stub_len;
    uint8_t sipi_to;
    uint8_t init_to[2];
    bool init_logical;
} WakeOpts;
#define ENTRY(i) (0x1e02 + 20 * (i))

/* Starts the wake-up image and returns once the boot processor is done. */
static QTestState *wake_start(const Product *p, unsigned cpus, uint32_t spin,
                              const char *accel, const WakeOpts *o)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/wake.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf(NO_NIC "-smp %u -accel %s "
                                            "-bios %s", cpus, accel, path);
    QTestState *qts;

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + WAKE_BOOT_AT, wake_boot, sizeof(wake_boot));
    stl_le_p(image + WAKE_BOOT_AT + WAKE_SPIN_AT, spin);
    memcpy(image + WAKE_STUB_AT, wake_stub, sizeof(wake_stub));
    if (o && o->stub) {
        memcpy(image + WAKE_STUB_AT + WAKE_STUB_PAUSE_AT, o->stub,
               o->stub_len);
    }
    if (o && o->sipi_to) {
        stl_le_p(image + WAKE_BOOT_AT + WAKE_SIPI_AT + WAKE_ICR_HIGH,
                 o->sipi_to << 24);
        stl_le_p(image + WAKE_BOOT_AT + WAKE_SIPI_AT + WAKE_ICR_LOW, 0x4650);
    }
    for (unsigned i = 0; o && i < 2; i++) {
        if (o->init_to[i]) {
            stl_le_p(image + WAKE_BOOT_AT + WAKE_INIT_AT(i) + WAKE_ICR_HIGH,
                     o->init_to[i] << 24);
            stl_le_p(image + WAKE_BOOT_AT + WAKE_INIT_AT(i) + WAKE_ICR_LOW,
                     o->init_logical ? 0xcd00 : 0xc500);
        }
    }
    /* The reset vector jumps to the boot code. */
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = start(p, args);
    for (unsigned i = 0; i < 500 && qtest_readl(qts, 0x600) != WAKE_DONE; i++) {
        g_usleep(20000);
    }
    g_assert_cmphex(qtest_readl(qts, 0x600), ==, WAKE_DONE);
    return qts;
}

static void wake_quit(QTestState *qts)
{
    g_autofree char *path = g_strdup_printf("%s/wake.bin", tmp_dir);

    qtest_quit(qts);
    unlink(path);
}

/* Returns the boot processor's ECX: what was left of the spin for 0xaa. */
static uint32_t smp_wake_boot(const Product *p, unsigned cpus, uint32_t spin,
                              const char *accel, const uint8_t *stub,
                              size_t stub_len)
{
    WakeOpts o = { .stub = stub, .stub_len = stub_len };
    QTestState *qts = wake_start(p, cpus, spin, accel, &o);
    uint32_t sig[2];
    g_autofree char *regs = NULL;
    const char *ecx;

    /* The PROM counts these entries and compares the processors' words. */
    g_assert_cmpuint(qtest_readw(qts, 0x1e00), ==, cpus);
    for (unsigned i = 0; i < cpus; i++) {
        g_assert_cmpuint(qtest_readb(qts, ENTRY(i) + 1), ==, i);
        g_assert_cmpuint(qtest_readb(qts, ENTRY(i) + 3), ==, i ? 1 : 3);
        sig[i] = qtest_readl(qts, ENTRY(i) + 4);
        g_assert_cmphex(sig[i], ==, sig[0]);
        g_assert_cmphex(qtest_readl(qts, ENTRY(i) + 8), ==,
                        qtest_readl(qts, ENTRY(0) + 8));
    }
    g_assert_cmphex(qtest_readb(qts, 0x506), ==, cpus > 1 ? 0xaa : 0);
    regs = qtest_hmp(qts, "info registers");
    ecx = strstr(regs, "ECX=");
    g_assert_nonnull(ecx);
    wake_quit(qts);
    g_assert_false(log_final_has(INIT_HELD_LOG));
    return g_ascii_strtoull(ecx + 4, NULL, 16);
}

/* The processor table the PROM reads has both processors, one of them alone. */
static void smp_wake(const void *data)
{
    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    smp_wake_boot(data, 1, 0x01000000, "tcg", NULL, 0);
    smp_wake_boot(data, 2, 0x01000000, "tcg", NULL, 0);
}

/*
 * The woken processor runs its stub before the boot processor's short spin
 * ends, as parallel processors would, even though both share one TCG thread.
 */
static void smp_wake_prompt(const void *data)
{
    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    g_assert_cmphex(smp_wake_boot(data, 2, 0x100000, "tcg", NULL, 0), !=, 0);
}

/*
 * A turn ended inside the second processor's start-up (here by PAUSE) does not
 * let the boot processor's INIT park it: the INIT waits until it has halted.
 */
static void smp_wake_cut(const void *data)
{
    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    smp_wake_boot(data, 2, 0x100000, "tcg", pause_once, sizeof(pause_once));
}

/*
 * A processor that never halts holds the INIT back for INIT_HOLDS turns and
 * not for good: each hold lets it run once more before the INIT goes.
 */
static void smp_wake_stuck(const void *data)
{
    WakeOpts o = { .stub = pause_forever, .stub_len = sizeof(pause_forever) };
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    qts = wake_start(data, 2, 0x100000, "tcg", &o);
    g_assert_cmpuint(qtest_readw(qts, 0x1e00), ==, 1);
    g_assert_true(log_has(INIT_HELD_LOG));
    g_assert_cmpuint(qtest_readl(qts, STUCK_TURNS + 4), >=, INIT_HOLDS);
    wake_quit(qts);
}

/*
 * An INIT is held for a started processor only if it reaches it: one to APIC
 * id 2 leaves the stuck processor 1 alone, one to id 1 or to a logical
 * destination waits.
 */
static void smp_wake_destination(const void *data)
{
    static const struct {
        uint8_t to;
        bool logical, held;
    } cases[] = {
        { 2, false, false }, { 1, false, true }, { 2, true, true },
    };
    const Product *p = data;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        WakeOpts o = { .stub = pause_forever, .stub_len = sizeof(pause_forever),
                       .sipi_to = 1, .init_logical = cases[i].logical,
                       .init_to = { cases[i].to, cases[i].to } };
        QTestState *qts = wake_start(p, 3, 0x100000, "tcg", &o);

        wake_quit(qts);
        g_assert_cmpint(log_final_has(INIT_HELD_LOG), ==, cases[i].held);
    }
}

/*
 * The hold count starts again for each INIT: a second INIT, to a second stuck
 * processor, is held for as many turns as the first one was.
 */
static void smp_wake_second_init(const void *data)
{
    const Product *p = data;
    WakeOpts o = { .stub = pause_forever, .stub_len = sizeof(pause_forever),
                   .init_to = { 1, 2 } };
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    qts = wake_start(p, 3, 0x100000, "tcg", &o);
    g_assert_cmpuint(qtest_readl(qts, STUCK_TURNS + 8), >=, 2 * INIT_HOLDS);
    wake_quit(qts);
}

/* KVM ignores a start-up IPI until an INIT, which the PROM never sends. */
static void smp_wake_kvm(const void *data)
{
    if (!qtest_has_accel("kvm") || access("/dev/kvm", R_OK | W_OK)) {
        qtest_prereq_missing("KVM", "no usable /dev/kvm");
        return;
    }
    smp_wake_boot(data, 2, 0x01000000, "kvm", NULL, 0);
}

/* A processor model with no local APIC leaves the ICR address unclaimed. */
static void no_apic_icr(const void *data)
{
    QTestState *qts = start(data, NO_NIC "-cpu 486 -smp 1");

    g_assert_cmphex(qtest_readl(qts, 0xfee00300), ==, 0xffffffff);
    qtest_writel(qts, 0xfee00300, 0x000c4600);
    qtest_quit(qts);
}

/* Boot code that programs the master 8259's mask and then marks RAM. */
static void pic_mask_boot(const Product *p, const char *accel)
{
    static const uint8_t code[] = {
        0xfa, 0xb0, 0x55, 0xe6, 0x21,       /* cli; mov $0x55,%al; out %al,$0x21 */
        0xc6, 0x06, 0x00, 0x06, 0x0d,       /* movb $0xd,0x600 */
        0xf4,                               /* hlt */
    };
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/pic.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf(NO_NIC "-accel %s -bios %s", accel,
                                            path);
    g_autofree char *pic = NULL;
    QTestState *qts;

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + WAKE_BOOT_AT, code, sizeof(code));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = start(p, args);
    for (unsigned i = 0; i < 500 && qtest_readb(qts, 0x600) != 0x0d; i++) {
        g_usleep(20000);
    }
    g_assert_cmphex(qtest_readb(qts, 0x600), ==, 0x0d);
    /* The 8259 pair feeds a Cobalt entry, so it has to be ours. */
    pic = qtest_hmp(qts, "info pic");
    g_assert_true(strstr(pic, " imr=0x55 "));
    qtest_quit(qts);
    unlink(path);
}

static void pic_in_user_space(const void *data)
{
    pic_mask_boot(data, "tcg");
    if (qtest_has_accel("kvm") && !access("/dev/kvm", R_OK | W_OK)) {
        pic_mask_boot(data, "kvm");
    }
}

/* Boot code that stores CPUID.1's EDX at 0x600. */
static uint32_t cpuid_edx_boot(const Product *p, const char *accel)
{
    /* cli; cpuid(1); mov %edx,0x600; hlt */
    static const uint8_t code[] = {
        0xfa, 0x66, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x0f, 0xa2,
        0x66, 0x89, 0x16, 0x00, 0x06, 0xf4,
    };
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/cpuid.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf(NO_NIC "-accel %s -bios %s", accel,
                                            path);
    QTestState *qts;
    uint32_t edx = 0;

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + WAKE_BOOT_AT, code, sizeof(code));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = start(p, args);
    for (unsigned i = 0; i < 500 && !(edx = qtest_readl(qts, 0x600)); i++) {
        g_usleep(20000);
    }
    g_assert_cmphex(edx, !=, 0);
    qtest_quit(qts);
    unlink(path);
    return edx;
}

/*
 * TCG gives both products the real part's FXSR. KVM gives FXSR only to guests
 * that also have SSE: the 320's have none, and a guest with SSE and no FXSR
 * never sets CR4.OSFXSR.
 */
static void cpuid_fxsr(const void *data)
{
    uint32_t edx = cpuid_edx_boot(data, "tcg");

    g_assert_cmphex(edx & BIT(24), ==, BIT(24));
    if (qtest_has_accel("kvm") && !access("/dev/kvm", R_OK | W_OK)) {
        edx = cpuid_edx_boot(data, "kvm");
        g_assert_cmphex((edx >> 24) & 1, ==, (edx >> 25) & 1);
    }
}

/*
 * Guest code that leaves real mode with a flat data segment, so it makes no
 * further exit, and then stores through the engine's windows.
 */
enum { PROBE_ONE, PROBE_EXEC, PROBE_LOOP };

#define PROBE_POOL_WINDOW 0x80042010u
#define PROBE_POOL_RAM    0x1000000u
#define PROBE_ENGINE      0xc8000000u

static void probe_boot(const Product *p, int mode, QTestState **out)
{
    uint8_t code[96] = {
        0xfa,                                       /* cli */
        0x66, 0x2e, 0x0f, 0x01, 0x16, 0x00, 0xd0,   /* lgdt %cs:0xd000 */
        0x0f, 0x20, 0xc0, 0x66, 0x83, 0xc8, 0x01,   /* cr0 |= PE */
        0x0f, 0x22, 0xc0,
        0xb8, 0x08, 0x00, 0x8e, 0xd8,               /* ds = flat */
        0x0f, 0x20, 0xc0, 0x66, 0x83, 0xe0, 0xfe,   /* cr0 &= ~PE */
        0x0f, 0x22, 0xc0,
        0x66, 0xb8, 0, 0, 0, 0,                     /* mov $addr,%eax */
        0x66, 0xbb, 0, 0, 0, 0,                     /* mov $value,%ebx */
    };
    /* store, or 2000 stores, then mark RAM and halt */
    static const uint8_t one[] = {
        0x67, 0x66, 0x89, 0x18, 0xb0, 0x0d, 0xa2, 0x00, 0x06, 0xf4,
    };
    static const uint8_t loop[] = {
        0x66, 0xb9, 0xd0, 0x07, 0x00, 0x00,         /* mov $2000,%ecx */
        0x67, 0x66, 0x89, 0x18,                     /* 1: mov %ebx,(%eax) */
        0x66, 0x83, 0xc0, 0x04,                     /* add $4,%eax */
        0x66, 0x49, 0x75, 0xf4,                     /* dec %ecx; jnz 1b */
        0xb0, 0x0d, 0xa2, 0x00, 0x06, 0xf4,
    };
    static const uint8_t gdtr[] = { 0x0f, 0x00, 0x10, 0xd0, 0xff, 0xff };
    static const uint8_t gdt[] = {
        0, 0, 0, 0, 0, 0, 0, 0,
        0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00,
    };
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/probe.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf(NO_NIC "-S -accel kvm -bios %s",
                                            path);
    const uint8_t *tail = mode == PROBE_LOOP ? loop : one;
    size_t tail_len = mode == PROBE_LOOP ? sizeof(loop) : sizeof(one);
    QTestState *qts;

    stl_le_p(code + 35, mode == PROBE_EXEC ? PROBE_ENGINE + 0x10000 :
                                             PROBE_POOL_WINDOW);
    stl_le_p(code + 41, mode == PROBE_EXEC ? 0x800 : 0xdeadbeef);
    memcpy(code + 45, tail, tail_len);
    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + WAKE_BOOT_AT, code, 45 + tail_len);
    memcpy(image + WAKE_BOOT_AT + 0x1000, gdtr, sizeof(gdtr));
    memcpy(image + WAKE_BOOT_AT + 0x1010, gdt, sizeof(gdt));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = start(p, args);
    qtest_writel(qts, PROBE_ENGINE + 0xc000, 0x5200);       /* DESC(0) */
    qtest_writel(qts, PROBE_ENGINE + 0x8000,                /* TLB(0) */
                 PROBE_POOL_RAM >> 12);
    if (mode == PROBE_EXEC) {
        qtest_writel(qts, PROBE_POOL_RAM, 1 | (128 << 12));     /* owned node */
    }
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    for (unsigned i = 0; i < 5000 && qtest_readb(qts, 0x600) != 0x0d; i++) {
        g_usleep(2000);
    }
    g_assert_cmphex(qtest_readb(qts, 0x600), ==, 0x0d);
    unlink(path);
    *out = qts;
}

static int64_t probe_mmio_exits(QTestState *qts)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'query-stats', 'arguments': "
                         "{'target': 'vcpu', 'providers': "
                         "[{'provider': 'kvm', 'names': ['mmio_exits']}]}}");
    QList *vcpus = qdict_get_qlist(r, "return");
    QDict *cpu = qobject_to(QDict, qlist_first(vcpus)->value);
    QList *stats = qdict_get_qlist(cpu, "stats");
    QDict *stat = qobject_to(QDict, qlist_first(stats)->value);
    int64_t n = qnum_get_int(qobject_to(QNum, qdict_get(stat, "value")));

    qobject_unref(r);
    return n;
}

/*
 * KVM queues the CPU's stores to the engine's buffer windows. A store to the
 * engine's registers must still act with no later CPU access, and a screen
 * refresh flushes what is left.
 */
static void kvm_window_stores(const void *data)
{
    g_autofree char *shot = g_strdup_printf("%s/screen.ppm", tmp_dir);
    QTestState *qts;
    unsigned i;

    if (!qtest_has_accel("kvm") || access("/dev/kvm", R_OK | W_OK)) {
        qtest_prereq_missing("KVM", "no usable /dev/kvm");
        return;
    }
    /* 2000 stores are queued, not 2000 exits to user space. */
    probe_boot(data, PROBE_LOOP, &qts);
    g_assert_cmpint(probe_mmio_exits(qts), <, 1000);
    qtest_quit(qts);

    /* A store to EXEC reaches the engine with no later access of the CPU. */
    probe_boot(data, PROBE_EXEC, &qts);
    for (i = 0; i < 100 && (qtest_readl(qts, PROBE_POOL_RAM) & 1); i++) {
        g_usleep(20000);
    }
    g_assert_cmpuint(qtest_readl(qts, PROBE_POOL_RAM) & 1, ==, 0);
    qtest_quit(qts);

    /*
     * A screen refresh flushes the queue (Arsenic's pre-update). Other
     * threads sometimes flush it first, so repeat to catch a missing flush.
     */
    for (i = 0; i < 8; i++) {
        probe_boot(data, PROBE_ONE, &qts);
        qobject_unref(qtest_qmp(qts, "{'execute': 'screendump', "
                                "'arguments': {'filename': %s}}", shot));
        g_assert_cmphex(qtest_readl(qts, PROBE_POOL_RAM + 0x42010), ==,
                        0xdeadbeef);
        qtest_quit(qts);
    }
    unlink(shot);
}

/* KVM queues the cache-operation stores; only the read before each exits. */
static void kvm_cacheop_stores(const void *data)
{
    const Product *p = data;
    uint8_t code[128] = {
        0xfa,                                       /* cli */
        0x66, 0x2e, 0x0f, 0x01, 0x16, 0x00, 0xd0,   /* lgdt %cs:0xd000 */
        0x0f, 0x20, 0xc0, 0x66, 0x83, 0xc8, 0x01,   /* cr0 |= PE */
        0x0f, 0x22, 0xc0,
        0xb8, 0x08, 0x00, 0x8e, 0xd8,               /* ds = flat */
        0x0f, 0x20, 0xc0, 0x66, 0x83, 0xe0, 0xfe,   /* cr0 &= ~PE */
        0x0f, 0x22, 0xc0,
        0x66, 0xbe, 0x40, 0x00, 0x00, 0xc2,         /* mov $0xc2000040,%esi */
        0x66, 0xbf, 0x48, 0x00, 0x00, 0xc2,         /* mov $0xc2000048,%edi */
        0x66, 0xbb, 0x07, 0x00, 0x05, 0x00,         /* mov $0x50007,%ebx */
        0x66, 0xba, 0x60, 0x34, 0x12, 0x00,         /* mov $0x123460,%edx */
        0x66, 0xb9, 0xe8, 0x03, 0x00, 0x00,         /* mov $1000,%ecx */
        0x67, 0x66, 0x8b, 0x06,                     /* 1: mov (%esi),%eax */
        0x67, 0x66, 0x89, 0x1e,                     /* mov %ebx,(%esi) */
        0x67, 0x66, 0x89, 0x17,                     /* mov %edx,(%edi) */
        0x66, 0x49, 0x75, 0xf0,                     /* dec %ecx; jnz 1b */
        0x67, 0x66, 0x8b, 0x06,                     /* mov (%esi),%eax */
        0x67, 0x66, 0x8b, 0x0f,                     /* mov (%edi),%ecx */
        0x66, 0x67, 0xa3, 0x10, 0x06, 0x00, 0x00,   /* mov %eax,0x610 */
        0x67, 0x66, 0x89, 0x0d, 0x14, 0x06, 0x00, 0x00, /* mov %ecx,0x614 */
        0xb0, 0x0d, 0xa2, 0x00, 0x06, 0xf4,         /* marker, hlt */
    };
    static const uint8_t gdtr[] = { 0x0f, 0x00, 0x10, 0xd0, 0xff, 0xff };
    static const uint8_t gdt[] = {
        0, 0, 0, 0, 0, 0, 0, 0,
        0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00,
    };
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/cacheop.bin", tmp_dir);
    QTestState *qts;
    int64_t exits;

    if (!qtest_has_accel("kvm") || access("/dev/kvm", R_OK | W_OK)) {
        qtest_prereq_missing("KVM", "no usable /dev/kvm");
        return;
    }
    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + WAKE_BOOT_AT, code, sizeof(code));
    memcpy(image + WAKE_BOOT_AT + 0x1000, gdtr, sizeof(gdtr));
    memcpy(image + WAKE_BOOT_AT + 0x1010, gdt, sizeof(gdt));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = qtest_initf("-machine %s " NO_NIC "-accel kvm -bios %s", p->name,
                      path);
    for (unsigned i = 0; i < 500 && qtest_readb(qts, 0x600) != 0x0d; i++) {
        g_usleep(20000);
    }
    g_assert_cmphex(qtest_readb(qts, 0x600), ==, 0x0d);
    /* Three accesses a request are 3000 exits unqueued. */
    exits = probe_mmio_exits(qts);
    g_test_message("%" PRId64 " MMIO exits for 1000 requests", exits);
    g_assert_cmpint(exits, <, 1500);
    g_assert_cmphex(qtest_readl(qts, 0x610), ==, 0x40007);
    g_assert_cmphex(qtest_readl(qts, 0x614), ==, 0x123460);
    qtest_quit(qts);
    unlink(path);
}

/* Boot code that stores CPUID.2's EAX..EDX at 0x600 and then a marker. */
static void cpuid2_boot(const char *machine, const char *accel, uint32_t eax,
                        uint32_t ecx, uint32_t edx)
{
    static const uint8_t code[] = {
        0xfa,                               /* cli */
        0x66, 0xb8, 0x02, 0x00, 0x00, 0x00, /* mov $2,%eax */
        0x0f, 0xa2,                         /* cpuid */
        0x66, 0xa3, 0x00, 0x06,             /* mov %eax,0x600 */
        0x66, 0x89, 0x1e, 0x04, 0x06,       /* mov %ebx,0x604 */
        0x66, 0x89, 0x0e, 0x08, 0x06,       /* mov %ecx,0x608 */
        0x66, 0x89, 0x16, 0x0c, 0x06,       /* mov %edx,0x60c */
        0xc6, 0x06, 0x10, 0x06, 0x01,       /* movb $1,0x610 */
        0xf4,
    };
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/cpuid2.bin", tmp_dir);
    QTestState *qts;

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + WAKE_BOOT_AT, code, sizeof(code));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = qtest_initf("-machine %s -nic none -accel %s -bios %s", machine,
                      accel, path);
    for (unsigned i = 0; i < 500 && !qtest_readb(qts, 0x610); i++) {
        g_usleep(20000);
    }
    g_assert_cmphex(qtest_readb(qts, 0x610), ==, 1);
    g_assert_cmphex(qtest_readl(qts, 0x600), ==, eax);
    g_assert_cmphex(qtest_readl(qts, 0x604), ==, 0);
    g_assert_cmphex(qtest_readl(qts, 0x608), ==, ecx);
    g_assert_cmphex(qtest_readl(qts, 0x60c), ==, edx);
    qtest_quit(qts);
    unlink(path);
}

/* The PROM faults on QEMU's one-call leaf 2, so the board gives a P6 list. */
static void cpuid_leaf2(const void *data)
{
    const Product *p = data;

    cpuid2_boot(p->name, "tcg", 0x03020101, 0, 0x0c040843);
    if (qtest_has_accel("kvm") && !access("/dev/kvm", R_OK | W_OK)) {
        cpuid2_boot(p->name, "kvm", 0x03020101, 0, 0x0c040843);
    }
}

/* Other machines keep the encoder's answer, with its L3 byte in ECX. */
static void cpuid_leaf2_pc(void)
{
    cpuid2_boot("pc -cpu pentium2", "tcg", 0x00000001, 0x4d, 0x002c307d);
}

static void port61_refresh_toggles(const void *data)
{
    QTestState *qts = start(data, "");
    uint8_t first = qtest_inb(qts, 0x61);

    /* Firmware polls bit 4 for a change; a constant bit never ends the loop. */
    g_assert_cmphex(first & 0x10, !=, qtest_inb(qts, 0x61) & 0x10);
    qtest_outb(qts, 0x61, 0x01);
    g_assert_cmphex(qtest_inb(qts, 0x61) & 0x01, ==, 1);
    qtest_quit(qts);
}

/*
 * The PROM's wait for woken processors is shorter than a vCPU thread's cold
 * start, so TCG runs the vCPUs on one thread unless asked otherwise.
 */
static void smp_one_thread(const void *data)
{
    const Product *p = data;
    const char *both[] = { "-accel tcg", "-accel tcg,thread=multi -accel tcg" };

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(both); i++) {
        g_autofree char *args = g_strdup_printf(NO_NIC "-smp 2 %s", both[i]);
        QTestState *qts = start(p, args);
        g_autoptr(QDict) reply = qtest_qmp(qts,
                                           "{'execute': 'query-cpus-fast'}");
        const QListEntry *entry = qlist_first(qdict_get_qlist(reply, "return"));
        int64_t first = qdict_get_int(qobject_to(QDict, qlist_entry_obj(entry)),
                                      "thread-id");
        int64_t second = qdict_get_int(qobject_to(QDict,
            qlist_entry_obj(qlist_next(entry))), "thread-id");

        g_assert_cmpint(first == second, ==, i == 0);
        qtest_quit(qts);
    }
}

/* The image from -bios is the 512 KiB flash; its environment gets a console. */
static void flash(const void *data)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree uint8_t *env = g_malloc(0x2000);
    g_autofree char *path = g_strdup_printf("%s/flash.bin", tmp_dir);
    g_autofree char *args = NULL;
    QTestState *qts;
    uint32_t sum = 0;

    for (unsigned i = 0; i < FLASH_SIZE; i++) {
        image[i] = i * 7 + (i >> 8);
    }
    memset(image + ENV, 0xff, 0x2000);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    args = g_strdup_printf("-bios %s", path);
    qts = start(data, args);

    /* Only the top 64 KiB shows until XBCS decodes the rest. */
    g_assert_cmphex(qtest_readl(qts, FLASH + 0x1234), ==, 0xffffffff);
    g_assert_cmphex(qtest_readb(qts, FLASH + 0x60003), ==, 0xff);
    xbcs(qts, 0x80);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x1234), ==, le16(image + 0x1234));
    g_assert_cmphex(qtest_readb(qts, FLASH + 0x60003), ==, 0xff);
    xbcs(qts, 0x40);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x1234), ==, 0xffff);
    g_assert_cmphex(qtest_readb(qts, FLASH + 0x60003), ==, image[0x60003]);
    xbcs(qts, 0xf4);

    /* Readable at once from the reset vector and the whole window. */
    g_assert_cmphex(qtest_readl(qts, 0xfffffff0), ==,
                    le32(image + FLASH_SIZE - 16));
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x1234), ==,
                    le16(image + 0x1234));
    g_assert_cmphex(qtest_readb(qts, 0xffff0003), ==, image[0x70003]);
    /* An erased environment sector gets a valid one that selects serial. */
    qtest_memread(qts, FLASH + ENV, env, 0x2000);
    g_assert_cmpstr((char *)env, ==, "console=d");
    for (unsigned i = 0; i < 0x2000; i += 4) {
        sum += le32(env + i);
    }
    g_assert_cmphex(sum, ==, 0);
    /* Autoselect, then back to the array. */
    flash_unlock(qts);
    qtest_writew(qts, FLASH + 0xaaaa, 0x90);
    g_assert_cmphex(qtest_readw(qts, FLASH), ==, 0x20);
    g_assert_cmphex(qtest_readw(qts, FLASH + 2), ==, 0xd5);
    qtest_writew(qts, FLASH, 0xf0);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x1234), ==,
                    le16(image + 0x1234));
    /* Erase the 8 KiB environment sector and program a word in it. */
    flash_unlock(qts);
    qtest_writew(qts, FLASH + 0xaaaa, 0x80);
    flash_unlock(qts);
    qtest_writew(qts, FLASH + ENV, 0x30);
    qtest_clock_step(qts, 5 * SECOND);
    g_assert_cmphex(qtest_readl(qts, FLASH + ENV), ==, 0xffffffff);
    flash_unlock(qts);
    qtest_writew(qts, FLASH + 0xaaaa, 0xa0);
    qtest_writew(qts, FLASH + ENV + 8, 0x1234);
    qtest_clock_step(qts, SECOND);
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV + 8), ==, 0x1234);
    /* The sector below is untouched. */
    g_assert_cmphex(qtest_readw(qts, FLASH + ENV - 0x1000), ==,
                    le16(image + ENV - 0x1000));
    qtest_quit(qts);

    /* A sector that holds something is left alone. */
    image[ENV] = 'x';
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    qts = start(data, args);
    g_assert_cmphex(qtest_readb(qts, FLASH + ENV), ==, 'x');
    /* A reset puts the decode back to the top 64 KiB. */
    xbcs(qts, 0xf4);
    g_assert_cmphex(qtest_readb(qts, FLASH + 0x1234), ==, image[0x1234]);
    qtest_outb(qts, PIIX4_RC_PORT, 0x06);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readb(qts, FLASH + 0x1234), ==, 0xff);
    qtest_quit(qts);

    /* No image: an erased flash that still answers autoselect. */
    qts = start(data, "");
    g_assert_cmphex(qtest_readl(qts, 0xfffffff0), ==, 0xffffffff);
    qtest_quit(qts);
    g_assert_true(fails_with(((Product *)data)->name, "-bios /dev/null",
                             "-bios must name"));
    unlink(path);
}

/* The task-priority patcher: on by default, active under KVM with one CPU. */
#define TPR_ROM 0xd8000

static bool tpr_rom_present(QTestState *qts)
{
    uint8_t head[3];

    qtest_memread(qts, TPR_ROM, head, sizeof(head));
    return head[0] == 0x55 && head[1] == 0xaa && head[2] == 0x12;
}

/* The test hook's error text, or NULL when it installed the ROM. */
static char *tpr_test_install(QTestState *qts)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'qom-set', 'arguments': {'path': "
                         "'/machine', 'property': 'x-test-tpr-install', "
                         "'value': 1}}");
    QDict *err = qdict_get_qdict(r, "error");
    char *desc = err ? g_strdup(qdict_get_str(err, "desc")) : NULL;

    qobject_unref(r);
    return desc;
}

static void tpr_patching(const void *data)
{
    const Product *p = data;
    g_autofree char *off = g_strdup_printf("%s,tpr-patching=off", p->name);
    g_autofree char *err = NULL;
    char sig[9] = "";
    QTestState *qts;
    char *mtree;

    /* The opt-out installs nothing, and the test hook says why. */
    qts = qtest_initf("-machine %s -S " NO_NIC, off);
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "tpr-patching"));
    err = tpr_test_install(qts);
    g_assert_nonnull(err);
    g_assert_nonnull(strstr(err, "not active"));
    g_assert_false(tpr_rom_present(qts));
    qtest_quit(qts);

    /* Two processors: it starts, quietly, and the patcher is not active. */
    g_free(err);
    qts = start(p, NO_NIC "-smp 2");
    g_assert_true(qtest_qom_get_bool(qts, "/machine", "tpr-patching"));
    err = tpr_test_install(qts);
    g_assert_nonnull(err);
    g_assert_nonnull(strstr(err, "not active"));
    g_assert_false(tpr_rom_present(qts));
    qtest_quit(qts);

    /* Default: the control port answers, and the install puts the ROM in. */
    qts = qtest_initf("-machine %s -S " NO_NIC, p->name);
    g_assert_true(qtest_qom_get_bool(qts, "/machine", "tpr-patching"));
    g_assert_cmphex(qtest_inw(qts, 0x7e), ==, 0xffff);
    g_assert_false(tpr_rom_present(qts));

    /* A reset leaves alone what is there when nothing was installed. */
    qtest_memwrite(qts, TPR_ROM + 0x20, "notkvmap", 8);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    qtest_qmp_eventwait(qts, "RESET");
    qtest_memread(qts, TPR_ROM + 0x20, sig, 8);
    g_assert_cmpstr(sig, ==, "notkvmap");

    g_free(err);
    err = tpr_test_install(qts);
    g_assert_null(err);
    g_assert_true(tpr_rom_present(qts));
    qtest_memread(qts, TPR_ROM + 0x20, sig, 8);
    g_assert_cmpstr(sig, ==, "kvm aPiC");
    mtree = qtest_hmp(qts, "info mtree");
    g_assert_nonnull(strstr(mtree, "kvmvapic-rom"));
    g_free(mtree);

    /* A reset clears the ROM's signature, so a rebooted guest is patched. */
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    qtest_qmp_eventwait(qts, "RESET");
    qtest_memread(qts, TPR_ROM + 0x20, sig, 8);
    g_assert_cmpuint(ldq_le_p(sig), ==, 0);
    qtest_quit(qts);
}

/*
 * Reset-vector guest: paging with 0x80000000 over RAM, the APIC page at
 * 0xfffe0000, a KPCR behind FS, then a task-priority read in a loop.
 */
static const uint8_t tpr_guest_code[] = {
    0xfa, 0xfc, 0x2e, 0x66, 0x0f, 0x01, 0x16, 0x40, 0x00, 0x0f, 0x20, 0xc0,
    0x0c, 0x01, 0x0f, 0x22, 0xc0, 0x66, 0xea, 0x46, 0x00, 0xff, 0xff, 0x08,
    0x00, 0x2e, 0x8d, 0xb4, 0x00, 0x00, 0x89, 0xf6, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0x9b, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00, 0xff, 0x0f, 0x00, 0x20,
    0x00, 0x93, 0x40, 0x80, 0x1f, 0x00, 0x20, 0x00, 0xff, 0xff, 0x66, 0xb8,
    0x10, 0x00, 0x8e, 0xd8, 0x8e, 0xc0, 0x8e, 0xd0, 0xbc, 0x00, 0x70, 0x00,
    0x00, 0x31, 0xc0, 0xbf, 0x00, 0x00, 0x01, 0x00, 0xb9, 0x00, 0x0c, 0x00,
    0x00, 0xf3, 0xab, 0xbf, 0x00, 0x10, 0x01, 0x00, 0xb8, 0x03, 0x00, 0x00,
    0x00, 0xb9, 0x00, 0x04, 0x00, 0x00, 0xab, 0x05, 0x00, 0x10, 0x00, 0x00,
    0xe2, 0xf8, 0xc7, 0x05, 0x80, 0x2f, 0x01, 0x00, 0x13, 0x00, 0xe0, 0xfe,
    0xbf, 0xc0, 0x2f, 0x01, 0x00, 0xb8, 0x03, 0x00, 0xff, 0xff, 0xb9, 0x10,
    0x00, 0x00, 0x00, 0xab, 0x05, 0x00, 0x10, 0x00, 0x00, 0xe2, 0xf8, 0xc7,
    0x05, 0x00, 0x00, 0x01, 0x00, 0x03, 0x10, 0x01, 0x00, 0xc7, 0x05, 0x00,
    0x08, 0x01, 0x00, 0x03, 0x10, 0x01, 0x00, 0xc7, 0x05, 0xfc, 0x0f, 0x01,
    0x00, 0x03, 0x20, 0x01, 0x00, 0xbe, 0xe4, 0x00, 0xff, 0xff, 0xbf, 0x00,
    0x10, 0x00, 0x00, 0xb9, 0x3a, 0x00, 0x00, 0x00, 0xf3, 0xa4, 0xb8, 0x00,
    0x00, 0x01, 0x00, 0x0f, 0x22, 0xd8, 0x0f, 0x20, 0xc0, 0x0d, 0x00, 0x00,
    0x00, 0x80, 0x0f, 0x22, 0xc0, 0xb8, 0x00, 0x10, 0x00, 0x80, 0xff, 0xe0,
    0xbc, 0x00, 0x70, 0x00, 0x80, 0xc7, 0x05, 0x1c, 0x20, 0x00, 0x80, 0x00,
    0x20, 0x00, 0x80, 0x66, 0xb8, 0x18, 0x00, 0x8e, 0xe0,
    /* Map engine page 0x18000 at 0xfffd0000, write a register, set a marker. */
    0xc7, 0x05, 0x40, 0x2f, 0x01, 0x80, 0x13, 0x80, 0x01, 0xc8,
    0xc7, 0x05, 0x38, 0x01, 0xfd, 0xff, 0x00, 0x00, 0x00, 0x00,
    0xc7, 0x05, 0x00, 0x30, 0x00, 0x80, 0x78, 0x56, 0x34, 0x12,
    0xa1, 0x80, 0x00, 0xfe, 0xff, 0xeb, 0xf9,
};
#define TPR_GUEST_READ 0x1033
#define TPR_GUEST_MARKER 0x3000

/* Runs the guest to its marker; the hook installs when it is the patcher. */
static void tpr_guest_run(const Product *p, const char *opts,
                          const char *args, bool kick, bool patched)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/tpr.bin", tmp_dir);
    g_autofree char *cmd = NULL;
    QTestState *qts;
    unsigned i;

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + FLASH_SIZE - 0x10000, tpr_guest_code,
           sizeof(tpr_guest_code));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0x00 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    cmd = g_strdup_printf("-machine %s%s %s -S -bios %s " NO_NIC, p->name,
                          opts, args, path);
    qts = qtest_init(cmd);
    if (kick) {
        g_autofree char *err = tpr_test_install(qts);

        g_assert_null(err);
    }
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    for (i = 0; i < 5000 &&
         qtest_readl(qts, TPR_GUEST_MARKER) != 0x12345678; i++) {
        g_usleep(2000);
    }
    g_assert_cmphex(qtest_readl(qts, TPR_GUEST_MARKER), ==, 0x12345678);
    g_assert_cmpint(tpr_rom_present(qts), ==, kick || patched);
    if (kick || patched) {
        /* kvmvapic reports the read, then rewrites it into a call (0xe8). */
        for (i = 0; i < 5000 && qtest_readb(qts, TPR_GUEST_READ) != 0xe8;
             i++) {
            g_usleep(2000);
        }
        g_assert_cmphex(qtest_readb(qts, TPR_GUEST_READ), ==, 0xe8);
    }
    qtest_quit(qts);
    unlink(path);
}

static void tpr_guest(const void *data)
{
    bool kvm = qtest_has_accel("kvm") && !access("/dev/kvm", R_OK | W_OK);

    if (qtest_has_accel("tcg")) {
        /* The test hook installs under TCG; a guest's own write does not. */
        tpr_guest_run(data, "", "-accel tcg", true, false);
        tpr_guest_run(data, "", "-accel tcg", false, false);
    }
    if (kvm) {
        tpr_guest_run(data, "", "-accel kvm", true, true);
        tpr_guest_run(data, "", "-accel kvm", false, true);
        tpr_guest_run(data, ",tpr-patching=off", "-accel kvm", false, false);
        tpr_guest_run(data, "", "-accel kvm -smp 2", false, false);
    }
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*fn)(const void *);
    } per_product[] = {
        { "identity", identity }, { "board-revision", board_revision },
        { "gpio-and-cmos", gpio_and_cmos }, { "cpus", cpus },
        { "wiring-pci", wiring_pci }, { "wiring-ethernet", wiring_ethernet },
        { "ethernet-address", ethernet_address },
        { "ethernet-no-boot-rom", ethernet_no_boot_rom },
        { "wiring-scsi", wiring_scsi },
        { "wiring-8259", wiring_8259 }, { "wiring-ide", wiring_ide },
        { "atapi-mode-sense", atapi_mode_sense }, { "wiring-usb", wiring_usb },
        { "usb-frame-list", usb_frame_list_survives_reset },
        { "reset", reset }, { "unclaimed", unclaimed }, { "flash", flash },
        { "flash-erase-stall", flash_erase_stall },
        { "flash-erase-abort", flash_erase_abort },
        { "flash-erase-clock", flash_erase_clock },
        { "flash-erase-sectors", flash_erase_sectors },
        { "flash-drive", flash_drive_persists },
        { "smp-wake", smp_wake }, { "smp-wake-prompt", smp_wake_prompt },
        { "smp-wake-cut", smp_wake_cut },
        { "smp-wake-stuck", smp_wake_stuck },
        { "smp-wake-destination", smp_wake_destination },
        { "smp-wake-second-init", smp_wake_second_init },
        { "smp-wake-kvm", smp_wake_kvm },
        { "smp-one-thread", smp_one_thread }, { "no-apic-icr", no_apic_icr },
        { "pic-in-user-space", pic_in_user_space },
        { "cpuid-fxsr", cpuid_fxsr },
        { "kvm-window-stores", kvm_window_stores },
        { "kvm-cacheop-stores", kvm_cacheop_stores },
        { "cpuid-leaf2", cpuid_leaf2 },
        { "port61-refresh", port61_refresh_toggles },
        { "two-cmos", two_cmos },
        { "auto-continue", auto_continue },
        { "tpr-patching", tpr_patching },
        { "tpr-guest", tpr_guest },
    };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("visws-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    for (unsigned i = 0; i < ARRAY_SIZE(products); i++) {
        for (unsigned t = 0; t < ARRAY_SIZE(per_product); t++) {
            g_autofree char *path = g_strdup_printf("/visws/%s/%s",
                products[i].name, per_product[t].name);

            /* These start a third processor, which a 320 does not have. */
            if (products[i].max_cpus < 3 &&
                (per_product[t].fn == smp_wake_destination ||
                 per_product[t].fn == smp_wake_second_init)) {
                continue;
            }
            qtest_add_data_func(path, &products[i], per_product[t].fn);
        }
    }
    qtest_add_func("/visws/limits", limits);
    qtest_add_func("/visws/pc-cpuid-leaf2", cpuid_leaf2_pc);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
