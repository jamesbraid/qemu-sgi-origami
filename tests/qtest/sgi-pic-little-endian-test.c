/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The PIC's processor view with Control bit 9 clear. A little-endian
 * processor is a big-endian read byte-reversed; values are literals.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "hw/pci/pci_regs.h"

#define PIC_CHILD "/machine/peripheral/fabric/pic"
#define BASE 0x100000000000ULL
#define CPU_BASE (BASE + 0x100000000ULL)
#define HEAD(n) (BASE + (n) * 0x800000ULL)
#define CPU_HEAD(n) (CPU_BASE + (n) * 0x800000ULL)
#define TARGET 0x20000000ULL
#define CFG(n, dev) (HEAD(n) + 0x20000 + (dev) * 0x1000)
#define CPU_CFG(n, dev) (CPU_HEAD(n) + 0x20000 + (dev) * 0x1000)

#define CONTROL 0x20
#define CONTROL_BE 0x0f00320fULL
#define CONTROL_LE 0x0f00300fULL
#define DEVICE(w) (0x200 + (w) * 8)
#define DEVICE_MEMORY (1U << 12)

/* IOC4 at head 0 device 1, ISP12160 at head 0 device 2, a card at head 1. */
#define IOC4_BAR 0x01000000ULL
#define ISP_BAR 0x05000000ULL
#define CARD_BAR1 0x04000000ULL
#define RAW(head, pci) (BASE + ((head) ? 0xc0000000ULL : 0x40000000ULL) + (pci))
#define CPU_LARGE(head, pci) \
    (CPU_BASE + ((head) ? 0xc0000000ULL : 0x40000000ULL) + (pci))
#define IOC4_VIEW (CPU_HEAD(0) + 0x600000)
#define ISP_VIEW (CPU_HEAD(0) + 0x700000)
#define CARD_VIEW (CPU_HEAD(1) + 0x600000)

#define UART_SCR 0x387

static const uint8_t wide_fixed[8] = {
    0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01,
};

static QTestState *start_profile(const char *profile)
{
    QTestState *qts = qtest_initf(
        "-M none -cpu R10000 -S -d unimp,guest_errors "
        "-device sgi-xio-test-target,id=fabric,size=65536,pic-peer=on,"
        "pic-runtime-profile=on,%spic-linked=off,pic-bedrock-interrupts=off "
        "-device ds1742,id=clock "
        /* attach-compat only makes the IOC4 accept 16-bit accesses. */
        "-device sgi-ioc4,bus=pic-head-0.0,addr=1,clock-hz=33333333,"
        "attach-compat=on,clock=/machine/peripheral/clock/memory-region "
        "-device qlogic-isp12160,bus=pic-head-0.0,addr=2 "
        "-device sgi-bridge-dma-test,bus=pic-head-1.0,addr=1", profile);

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 1, BASE);
    qtest_sysbus_mmio_map(qts, PIC_CHILD, 0, CPU_BASE);

    /* Through the packet view, which does not follow bit 9. */
    qtest_writel(qts, CFG(0, 1) + 0x10, IOC4_BAR);
    qtest_writel(qts, CFG(0, 1) + 4, PCI_COMMAND_MEMORY);
    qtest_writel(qts, CFG(0, 2) + 0x14, ISP_BAR);
    qtest_writel(qts, CFG(0, 2) + 4, PCI_COMMAND_MEMORY);
    qtest_writel(qts, CFG(1, 1) + 0x14, CARD_BAR1);
    qtest_writel(qts, CFG(1, 1) + 4, PCI_COMMAND_MEMORY);
    qtest_writeq(qts, HEAD(0) + DEVICE(2), 0x10 | DEVICE_MEMORY);
    qtest_writeq(qts, HEAD(0) + DEVICE(3), 0x50 | DEVICE_MEMORY);
    qtest_writeq(qts, HEAD(1) + DEVICE(2), 0x40 | DEVICE_MEMORY);
    return qts;
}

static QTestState *start(void)
{
    return start_profile("");
}

static void clear_bit9(QTestState *qts, unsigned head)
{
    qtest_writeq(qts, CPU_HEAD(head) + CONTROL, CONTROL_LE);
}

static uint64_t le_read(QTestState *qts, uint64_t addr, unsigned size)
{
    switch (size) {
    case 1:
        return qtest_readb(qts, addr);
    case 2:
        return bswap16(qtest_readw(qts, addr));
    case 4:
        return bswap32(qtest_readl(qts, addr));
    default:
        return bswap64(qtest_readq(qts, addr));
    }
}

static void le_write(QTestState *qts, uint64_t addr, unsigned size,
                     uint64_t value)
{
    switch (size) {
    case 1:
        qtest_writeb(qts, addr, value);
        break;
    case 2:
        qtest_writew(qts, addr, bswap16(value));
        break;
    case 4:
        qtest_writel(qts, addr, bswap32(value));
        break;
    default:
        qtest_writeq(qts, addr, bswap64(value));
        break;
    }
}

/* Lanes through a short window and a large window, then the other order. */
static void test_pio_lanes(void)
{
    QTestState *qts = start();
    const uint64_t views[] = { CARD_VIEW, CPU_LARGE(1, CARD_BAR1) };
    const uint64_t raw = RAW(1, CARD_BAR1);

    /* Bit 9 set: a big-endian processor finds the big-endian lanes. */
    g_assert_cmphex(qtest_readb(qts, CARD_VIEW), ==, 0x89);
    g_assert_cmphex(qtest_readw(qts, CARD_VIEW), ==, 0x89ab);
    g_assert_cmphex(qtest_readl(qts, CARD_VIEW), ==, 0x89abcdef);

    clear_bit9(qts, 0);
    clear_bit9(qts, 1);
    g_assert_cmphex(qtest_readq(qts, HEAD(1) + CONTROL), ==, CONTROL_LE);

    for (unsigned v = 0; v < ARRAY_SIZE(views); v++) {
        uint64_t view = views[v];

        for (unsigned i = 0; i < 8; i++) {
            g_assert_cmphex(le_read(qts, view + i, 1), ==, wide_fixed[i]);
        }
        g_assert_cmphex(le_read(qts, view, 2), ==, 0xcdef);
        g_assert_cmphex(le_read(qts, view + 2, 2), ==, 0x89ab);
        g_assert_cmphex(le_read(qts, view + 6, 2), ==, 0x0123);
        g_assert_cmphex(le_read(qts, view, 4), ==, 0x89abcdef);
        g_assert_cmphex(le_read(qts, view + 4, 4), ==, 0x01234567);
        g_assert_cmphex(le_read(qts, view, 8), ==, 0x0123456789abcdefULL);

        le_write(qts, view + 9, 1, 0xa5);
        g_assert_cmphex(qtest_readb(qts, raw + 9), ==, 0xa5);
        le_write(qts, view + 10, 2, 0x1234);
        g_assert_cmphex(qtest_readb(qts, raw + 10), ==, 0x34);
        g_assert_cmphex(qtest_readb(qts, raw + 11), ==, 0x12);
        le_write(qts, view + 8, 4, 0x89abcdef);
        g_assert_cmphex(qtest_readb(qts, raw + 8), ==, 0xef);
        g_assert_cmphex(qtest_readb(qts, raw + 11), ==, 0x89);
        le_write(qts, view + 8, 8, 0x1122334455667788ULL);
        for (unsigned i = 0; i < 8; i++) {
            g_assert_cmphex(qtest_readb(qts, raw + 8 + i), ==, 0x88 - 0x11 * i);
        }
    }

    /* A big-endian processor against the little-endian system: reversed. */
    g_assert_cmphex(qtest_readb(qts, CARD_VIEW + 1), ==, 0xcd);
    g_assert_cmphex(qtest_readw(qts, CARD_VIEW), ==, 0xefcd);
    g_assert_cmphex(qtest_readl(qts, CARD_VIEW), ==, 0xefcdab89);

    /* Setting bit 9 again brings the big-endian lanes back. */
    qtest_writeq(qts, CPU_HEAD(1) + CONTROL, bswap64(CONTROL_BE));
    g_assert_cmphex(qtest_readq(qts, HEAD(1) + CONTROL), ==, CONTROL_BE);
    g_assert_cmphex(qtest_readb(qts, CARD_VIEW), ==, 0x89);
    qtest_quit(qts);
}

/* A 64-bit register is the numeric doubleword, its low word at +0. */
static void test_register_view(void)
{
    QTestState *qts = start();
    const uint64_t number = 0x0123456789abcdefULL;

    g_assert_cmphex(qtest_readq(qts, CPU_HEAD(0)), ==, 0x3d102049);
    qtest_writeq(qts, CPU_HEAD(0) + CONTROL, CONTROL_LE);
    g_assert_cmphex(qtest_readq(qts, HEAD(0) + CONTROL), ==, CONTROL_LE);

    g_assert_cmphex(le_read(qts, CPU_HEAD(0) + CONTROL, 8), ==, CONTROL_LE);
    g_assert_cmphex(le_read(qts, CPU_HEAD(0), 8), ==, 0x3d102049);
    g_assert_cmphex(le_read(qts, CPU_HEAD(0), 4), ==, 0x3d102049);
    g_assert_cmphex(le_read(qts, CPU_HEAD(0) + CONTROL, 4), ==, CONTROL_LE);
    /* The word at +4 keeps answering, as on the XBridge. */
    g_assert_cmphex(le_read(qts, CPU_HEAD(0) + CONTROL + 4, 4), ==,
                    CONTROL_LE);

    le_write(qts, CPU_HEAD(0) + 0x28, 4, 0x1234);
    g_assert_cmphex(qtest_readq(qts, HEAD(0) + 0x28), ==, 0x1234);
    le_write(qts, CPU_HEAD(0) + 0x28, 8, number);
    g_assert_cmphex(qtest_readq(qts, HEAD(0) + 0x28), ==, number);
    g_assert_cmphex(le_read(qts, CPU_HEAD(0) + 0x28, 8), ==, number);
    le_write(qts, CPU_HEAD(0) + 0x2c, 4, 0x77);
    g_assert_cmphex(qtest_readq(qts, HEAD(0) + 0x28), ==,
                    0x0123456700000077ULL);
    g_assert_cmphex(qtest_readq(qts, HEAD(0) + CONTROL), ==, CONTROL_LE);

    /* Head 1 is the other part number. */
    clear_bit9(qts, 1);
    g_assert_cmphex(le_read(qts, CPU_HEAD(1), 8), ==, 0x3d112049);

    /* A big-endian processor reads the doubleword reversed. */
    g_assert_cmphex(qtest_readq(qts, CPU_HEAD(0) + 0x28), ==,
                    0x7700000067452301ULL);
    qtest_quit(qts);
}

/* A configuration register is at its own offset, whatever the width. */
static void test_configuration(void)
{
    QTestState *qts = start();
    uint32_t id = qtest_readl(qts, CFG(0, 2));
    uint64_t cfg = CPU_CFG(0, 2);

    g_assert_cmphex(id, ==, 0x12161077);
    /* Bit 9 set: a halfword load finds the vendor at +2. */
    g_assert_cmphex(qtest_readw(qts, cfg + 2), ==, 0x1077);

    clear_bit9(qts, 0);
    g_assert_cmphex(le_read(qts, cfg, 4), ==, 0x12161077);
    g_assert_cmphex(le_read(qts, cfg, 2), ==, 0x1077);
    g_assert_cmphex(le_read(qts, cfg + 2, 2), ==, 0x1216);
    g_assert_cmphex(le_read(qts, cfg, 1), ==, 0x77);
    g_assert_cmphex(le_read(qts, cfg + 1, 1), ==, 0x10);
    g_assert_cmphex(le_read(qts, cfg + 3, 1), ==, 0x12);

    le_write(qts, cfg + 4, 2, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    g_assert_cmphex(qtest_readl(qts, CFG(0, 2) + 4) & 0xffff, ==, 6);
    le_write(qts, cfg + 0xd, 1, 0x40);
    g_assert_cmphex((qtest_readl(qts, CFG(0, 2) + 0xc) >> 8) & 0xff, ==, 0x40);
    le_write(qts, cfg + 0x3c, 4, 0x1a2b3c4d);
    g_assert_cmphex(le_read(qts, cfg + 0x3c, 4) & 0xff, ==, 0x4d);

    /* A big-endian processor reads the same bytes in the other order. */
    g_assert_cmphex(qtest_readl(qts, cfg), ==, 0x77101612);
    g_assert_cmphex(qtest_readw(qts, cfg), ==, 0x7710);
    qtest_quit(qts);
}

/* The IOC4 numbers its bytes big-endian across the lanes. */
static void test_ioc4_lanes(void)
{
    QTestState *qts = start();
    const uint64_t raw = RAW(0, IOC4_BAR);

    clear_bit9(qts, 0);

    /* Byte registers sit at offset xor 3, as the mirrored lanes put them. */
    qtest_writeb(qts, raw + UART_SCR, 0x5a);
    g_assert_cmphex(le_read(qts, IOC4_VIEW + (UART_SCR ^ 3), 1), ==, 0x5a);
    le_write(qts, IOC4_VIEW + (UART_SCR ^ 3), 1, 0xa5);
    g_assert_cmphex(qtest_readb(qts, raw + UART_SCR), ==, 0xa5);
    /* The plain offset is another register. */
    g_assert_cmphex(le_read(qts, IOC4_VIEW + UART_SCR, 1), !=, 0xa5);
    le_write(qts, IOC4_VIEW + UART_SCR, 1, 0x01);
    g_assert_cmphex(qtest_readb(qts, raw + UART_SCR), ==, 0xa5);

    /*
     * The empty ATA channel's 16-bit data register is at BAR offset 0x102
     * and its error register, a byte, at 0x107.
     */
    g_assert_cmphex(le_read(qts, IOC4_VIEW + 0x100, 2), ==, 0xff7f);
    g_assert_cmphex(le_read(qts, IOC4_VIEW + 0x104, 1), ==, 0x7f);

    /* A 32-bit register is at its offset with its value. */
    le_write(qts, IOC4_VIEW + 0x10, 4, 0x40);
    g_assert_cmphex(bswap32(qtest_readl(qts, raw + 0x10)), ==, 0x40);
    g_assert_cmphex(le_read(qts, IOC4_VIEW + 0x10, 4), ==, 0x40);
    g_assert_cmphex(qtest_readl(qts, IOC4_VIEW + 0x10), ==, 0x40000000);
    qtest_quit(qts);
}

/* An ordinary function's halfwords keep their value at their own offset. */
static void test_isp_halfwords(void)
{
    QTestState *qts = start();
    const uint64_t raw = RAW(0, ISP_BAR);

    clear_bit9(qts, 0);
    g_assert_cmphex(le_read(qts, ISP_VIEW + 0x72, 2), ==, 0x4953);
    g_assert_cmphex(qtest_readw(qts, raw + 0x72), ==, 0x4953);
    le_write(qts, ISP_VIEW + 0x70, 2, 0x0006);
    le_write(qts, ISP_VIEW + 0xc0, 2, 0x5000);
    g_assert_cmphex(le_read(qts, ISP_VIEW + 0x70, 2), ==, 0x4000);
    g_assert_cmphex(qtest_readw(qts, raw + 0x70), ==, 0x4000);
    g_assert_cmphex(le_read(qts, ISP_VIEW + 0x70, 4), ==, 0x49534000);

    /* The big-endian processor's halfword reads are reversed. */
    g_assert_cmphex(qtest_readw(qts, ISP_VIEW + 0x72), ==, 0x5349);
    qtest_quit(qts);
}

/* The SHub profile keeps the big-endian rules with the bit clear. */
static void test_shub_profile_ignores_the_bit(void)
{
    QTestState *qts = start_profile("pic-shub-profile=on,");

    qtest_writeq(qts, HEAD(0) + CONTROL, CONTROL_LE);
    g_assert_cmphex(qtest_readq(qts, HEAD(0) + CONTROL), ==, CONTROL_LE);
    g_assert_cmphex(qtest_readq(qts, CPU_HEAD(0)), ==, 0x3d102049);
    g_assert_cmphex(qtest_readl(qts, CPU_HEAD(0) + 4), ==, 0x3d102049);
    qtest_writeq(qts, HEAD(1) + CONTROL, CONTROL_LE);
    g_assert_cmphex(qtest_readb(qts, CARD_VIEW), ==, 0x89);
    g_assert_cmphex(qtest_readl(qts, CARD_VIEW), ==, 0x89abcdef);
    qtest_quit(qts);
}

/* A reset sets the bit again, and the big-endian rules with it. */
static void test_reset_restores_big_endian(void)
{
    QTestState *qts = start();

    clear_bit9(qts, 0);
    g_assert_cmphex(le_read(qts, CPU_HEAD(0), 8), ==, 0x3d102049);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, CPU_HEAD(0) + CONTROL), ==, CONTROL_BE);
    g_assert_cmphex(qtest_readq(qts, CPU_HEAD(0)), ==, 0x3d102049);
    g_assert_cmphex(qtest_readl(qts, CPU_HEAD(0) + 4), ==, 0x3d102049);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-pic-le/pio-lanes", test_pio_lanes);
    qtest_add_func("/sgi-pic-le/register-view", test_register_view);
    qtest_add_func("/sgi-pic-le/configuration", test_configuration);
    qtest_add_func("/sgi-pic-le/ioc4-lanes", test_ioc4_lanes);
    qtest_add_func("/sgi-pic-le/isp-halfwords", test_isp_halfwords);
    qtest_add_func("/sgi-pic-le/shub-profile",
                   test_shub_profile_ignores_the_bit);
    qtest_add_func("/sgi-pic-le/reset", test_reset_restores_big_endian);
    return g_test_run();
}
