/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Lithium PCI bridges on the x-lithium-test machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "hw/core/registerfields.h"
#include "../../hw/i386/sgi/lithium.h"

#define WIN_A ((uint64_t)LITHIUM_PCI_A_PHYS)
#define WIN_B ((uint64_t)LITHIUM_PCI_B_PHYS)
#define MEM_A ((uint64_t)LITHIUM_BRIDGE_A_PCI_MEM_PHYS)
#define MEM_B ((uint64_t)LITHIUM_BRIDGE_B_PCI_MEM_PHYS)
#define GENERATION ((uint64_t)LITHIUM_STAMP_PHYS + A_LITHIUM_BUILD_STAMP)
#define LITHIUM "/machine/lithium"
#define AUDIO ((uint64_t)LITHIUM_AUDIO_PHYS)
#define SILENCE ((uint64_t)LITHIUM_AUDIO_PAGE1)
#define WORDS ((uint64_t)LITHIUM_AUDIO_PAGE2)
#define WINDOW ((uint64_t)LITHIUM_TABLE_WINDOW_PHYS)

#define R_CMD A_LITHIUM_BRIDGE_CMD
#define R_STATUS A_LITHIUM_BRIDGE_STATUS
#define R_REV A_LITHIUM_BRIDGE_REV
#define R_BUS A_LITHIUM_BUS_NUMBER
#define R_IRQ_EN A_LITHIUM_INT_ENABLE
#define R_ERR A_LITHIUM_ERR_STATUS
#define R_58 A_LITHIUM_BRIDGE_58
#define R_DW(n) (A_LITHIUM_DMA_CTL + LITHIUM_DMA_CTL_STRIDE * (n))
#define LITHIUM_IDENTITY (LITHIUM_DEVICE_ID << 16 | LITHIUM_VENDOR_ID)
#define MASTER_ABORT LITHIUM_STATUS_MASTER_ABORT

#define A_MASK A_LITHIUM_INTR_MASK
#define A_CMD A_LITHIUM_CODEC_COMMAND
#define A_DATA A_LITHIUM_CODEC_DATA
#define A_IN_CTL A_LITHIUM_COMM1_CTL
#define A_OUT_CTL A_LITHIUM_COMM2_CTL
#define A_COPY(n) (A_LITHIUM_DMA_POINTER_COPY + \
                   LITHIUM_DMA_POINTER_COPY_STRIDE * (n))
#define A_SILENCE A_LITHIUM_SILENCE_WORD
#define A_PAST_REGS (A_LITHIUM_COMM2_CFG + 4)

#define MS 1000000ULL
#define US 1000ULL
#define RING 0x10000
#define EDU_ID 0x010000ed
#define EDU_VENDOR_DEVICE 0x11e81234
#define EDU_IRQ_RAISE 0x60
#define EDU_IRQ_LOWER 0x64
#define PCI_MEM_BASE LITHIUM_PCI_MEM_BUS_BASE

static char *tmp_dir;
static char *log_path;
static unsigned serial;
static unsigned log_seen;

static QTestState *start(const char *args)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    log_seen = 0;
    return qtest_initf("-machine x-lithium-test -d unimp,guest_errors "
                       "-D %s %s", log_path, args);
}

static unsigned log_count(void)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(log_path, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, "sgi-lithium")); p++) {
            n++;
        }
    }
    return n;
}

/* A refused or unmodelled access is logged, once, and the VM keeps running. */
static void assert_logged(void)
{
    for (unsigned i = 0; i < 100 && log_count() <= log_seen; i++) {
        g_usleep(100000);
    }
    g_assert_cmpuint(log_count(), ==, log_seen + 1);
    log_seen++;
}

static bool log_has(const char *text)
{
    g_autofree char *contents = NULL;

    return g_file_get_contents(log_path, &contents, NULL, NULL) &&
           strstr(contents, text);
}

static uint32_t cfg(unsigned bus, unsigned dev, unsigned fn, unsigned reg)
{
    return 0x80000000 | bus << 16 | dev << 11 | fn << 8 | reg;
}

/* Configuration cycles through a bridge window and through the ports. */
static uint32_t win_read(QTestState *qts, uint64_t win, uint32_t addr)
{
    qtest_writel(qts, win + A_LITHIUM_CFG_ADDR, addr);
    return qtest_readl(qts, win + A_LITHIUM_CFG_DATA);
}

static void win_write(QTestState *qts, uint64_t win, uint32_t addr,
                      uint32_t val)
{
    qtest_writel(qts, win + A_LITHIUM_CFG_ADDR, addr);
    qtest_writel(qts, win + A_LITHIUM_CFG_DATA, val);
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

/* Give an EDU device its register block at PCI memory @bar and enable it. */
static void edu_enable(QTestState *qts, uint64_t win, unsigned bus,
                       unsigned dev, uint32_t bar)
{
    win_write(qts, win, cfg(bus, dev, 0, 0x10), bar);
    win_write(qts, win, cfg(bus, dev, 0, 0x04), 0x0006);
}

static uint64_t cpu_addr(uint64_t window, uint32_t bar)
{
    return window + bar - PCI_MEM_BASE;
}

static void identity(void)
{
    QTestState *qts = start("");

    for (uint64_t win = WIN_A; win <= WIN_B; win += WIN_B - WIN_A) {
        g_assert_cmphex(qtest_readl(qts, win), ==, LITHIUM_IDENTITY);
        g_assert_cmphex(qtest_readw(qts, win), ==, LITHIUM_VENDOR_ID);
        g_assert_cmphex(qtest_readw(qts, win + 2), ==,
                        LITHIUM_DEVICE_ID);
        g_assert_cmphex(qtest_readb(qts, win + R_REV), ==, 1);
        /* The identification is read-only. */
        qtest_writel(qts, win, 0);
        assert_logged();
        g_assert_cmphex(qtest_readl(qts, win), ==, LITHIUM_IDENTITY);
    }
    g_assert_cmphex(qtest_readl(qts, GENERATION), ==,
                    LITHIUM_BUILD_STAMP_GENERATION_5);
    g_assert_cmphex(qtest_readl(qts, GENERATION - 4), ==, 0);
    assert_logged();
    qtest_quit(qts);
}

static void stored_registers(void)
{
    QTestState *qts = start("");

    for (uint64_t win = WIN_A; win <= WIN_B; win += WIN_B - WIN_A) {
        /* PROM 1.0002 reads +0x40, sets bit 5 and a top byte, and stores. */
        g_assert_cmphex(qtest_readl(qts, win + A_LITHIUM_BRIDGE_40), ==, 0);
        qtest_writel(qts, win + A_LITHIUM_BRIDGE_40,
                     qtest_readl(qts, win + A_LITHIUM_BRIDGE_40) | 0x01000020);
        g_assert_cmphex(qtest_readl(qts, win + A_LITHIUM_BRIDGE_40), ==,
                        0x01000020);
        /* The firmware's writes, read back. */
        qtest_writel(qts, win + R_ERR, 0xffffffff);
        qtest_writel(qts, win + R_58, 0x81f);
        qtest_writel(qts, win + R_58, qtest_readl(qts, win + R_58) | 0x1f);
        for (unsigned n = 0; n < 5; n++) {
            qtest_writel(qts, win + R_DW(n), 0x20c2 | 0x400);
            g_assert_cmphex(qtest_readl(qts, win + R_DW(n)), ==, 0x24c2);
        }
        qtest_writew(qts, win + R_CMD, 0xffff);
        /* The error status clears by writing ones. */
        g_assert_cmphex(qtest_readl(qts, win + R_ERR), ==, 0);
        g_assert_cmphex(qtest_readl(qts, win + R_58), ==, 0x81f);
        g_assert_cmphex(qtest_readw(qts, win + R_CMD), ==, 0xffff);
        /* Status clears by writing ones. */
        qtest_writew(qts, win + R_STATUS, 0xf800);
        g_assert_cmphex(qtest_readw(qts, win + R_STATUS), ==, 0);
        /* Nothing else is modelled: zero and a log line. */
        g_assert_cmphex(qtest_readl(qts, win + R_ERR + 4), ==, 0);
        assert_logged();
        qtest_writel(qts, win + R_DW(LITHIUM_DMA_CTL_COUNT), 1);
        assert_logged();
        g_assert_cmphex(qtest_readl(qts, win + R_DW(LITHIUM_DMA_CTL_COUNT)), ==,
                        0);
        assert_logged();
    }
    /* The two bridges hold separate values. */
    qtest_writel(qts, WIN_A + R_58, 0);
    g_assert_cmphex(qtest_readl(qts, WIN_B + R_58), ==, 0x81f);
    qtest_quit(qts);
}

/* One word per PCI device number, 0x60 to 0xdc, and the enable bits above 7. */
static void device_words(void)
{
    QTestState *qts = start("");

    for (unsigned n = 0; n < LITHIUM_DMA_CTL_COUNT; n++) {
        qtest_writel(qts, WIN_B + R_DW(n), 0x01000000 * n + 0x24c2);
    }
    for (unsigned n = 0; n < LITHIUM_DMA_CTL_COUNT; n++) {
        g_assert_cmphex(qtest_readl(qts, WIN_B + R_DW(n)), ==,
                        0x01000000 * n + 0x24c2);
    }
    g_assert_cmphex(qtest_readl(qts, WIN_A + R_DW(LITHIUM_DMA_CTL_COUNT - 1)),
                    ==, 0);
    /* The self-test sets bits 13:8 of the enable word and restores it. */
    qtest_writew(qts, WIN_A + R_IRQ_EN, 0x3f00);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_IRQ_EN), ==, 0x3f00);
    qtest_writel(qts, WIN_A + R_BUS, 0x3f00ff01);
    g_assert_cmphex(qtest_readl(qts, WIN_A + R_BUS), ==, 0x3f00ff01);
    qtest_quit(qts);
}

static void bus_numbers(void)
{
    QTestState *qts = start("-device edu,bus=pci.0,addr=1 "
                            "-device edu,bus=pci.1,addr=3");

    g_assert_cmphex(qtest_readw(qts, WIN_B + R_BUS), ==, 0xff00);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_BUS), ==, 0xff01);
    /* B owns bus 0 and A bus 1, for both paths. */
    g_assert_cmphex(win_read(qts, WIN_B, cfg(0, 1, 0, 0)), ==,
                    EDU_VENDOR_DEVICE);
    g_assert_cmphex(win_read(qts, WIN_A, cfg(1, 3, 0, 0)), ==,
                    EDU_VENDOR_DEVICE);
    g_assert_cmphex(port_read(qts, cfg(0, 1, 0, 0)), ==, EDU_VENDOR_DEVICE);
    g_assert_cmphex(port_read(qts, cfg(1, 3, 0, 0)), ==, EDU_VENDOR_DEVICE);

    /* The firmware numbers the buses itself, a byte at a time. */
    qtest_writeb(qts, WIN_A + R_BUS, 0xff);
    qtest_writeb(qts, WIN_B + R_BUS + 1, 0xfe);
    qtest_writeb(qts, WIN_B + R_BUS + 1, 0);
    qtest_writeb(qts, WIN_A + R_BUS, 1);
    qtest_writew(qts, WIN_A + R_BUS, 0xff05);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_BUS), ==, 0xff05);
    g_assert_cmphex(qtest_readb(qts, WIN_A + R_BUS), ==, 5);
    g_assert_cmphex(qtest_readb(qts, WIN_A + R_BUS + 1), ==, 0xff);
    g_assert_cmphex(win_read(qts, WIN_A, cfg(5, 3, 0, 0)), ==,
                    EDU_VENDOR_DEVICE);
    g_assert_cmphex(port_read(qts, cfg(5, 3, 0, 0)), ==, EDU_VENDOR_DEVICE);
    /* The old number no longer answers, on either path. */
    g_assert_cmphex(win_read(qts, WIN_A, cfg(1, 3, 0, 0)), ==, 0xffffffff);
    g_assert_cmphex(port_read(qts, cfg(1, 3, 0, 0)), ==, 0xffffffff);
    qtest_quit(qts);
}

static void config_access(void)
{
    QTestState *qts = start("-device edu,bus=pci.0,addr=1 "
                            "-device edu,bus=pci.1,addr=3");

    /* Byte and halfword accesses pick their lane from the address. */
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_ADDR, cfg(0, 1, 0, 0));
    g_assert_cmphex(qtest_readb(qts, WIN_B + A_LITHIUM_CFG_DATA + 1), ==, 0x12);
    g_assert_cmphex(qtest_readw(qts, WIN_B + A_LITHIUM_CFG_DATA + 2), ==,
                    0x11e8);
    g_assert_cmphex(qtest_readl(qts, WIN_B + A_LITHIUM_CFG_ADDR), ==,
                    cfg(0, 1, 0, 0));
    /* A byte at +0xff or port 0xcff reaches the top byte of a register. */
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_ADDR, cfg(0, 1, 0, 0x10));
    qtest_writeb(qts, WIN_B + A_LITHIUM_CFG_DATA + 3, 0x80);
    g_assert_cmphex(port_read(qts, cfg(0, 1, 0, 0x10)), ==, 0x80000000);
    qtest_outl(qts, 0xcf8, cfg(0, 1, 0, 0x10));
    qtest_outb(qts, 0xcff, 0x90);
    g_assert_cmphex(qtest_readb(qts, WIN_B + A_LITHIUM_CFG_DATA + 3), ==, 0x90);
    /* The enable bit is bit 31. */
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_ADDR, cfg(0, 1, 0, 0) & 0x7fffffff);
    g_assert_cmphex(qtest_readl(qts, WIN_B + A_LITHIUM_CFG_DATA), ==,
                    0xffffffff);

    /* A device that does not answer reads all ones and aborts. */
    g_assert_cmphex(win_read(qts, WIN_B, cfg(0, 2, 0, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_STATUS), ==, MASTER_ABORT);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_STATUS), ==, 0);
    qtest_writew(qts, WIN_B + R_STATUS, MASTER_ABORT);
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_STATUS), ==, 0);
    /* A window does not reach the other bridge's bus. */
    g_assert_cmphex(win_read(qts, WIN_B, cfg(1, 3, 0, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_STATUS), ==, MASTER_ABORT);
    g_assert_cmphex(win_read(qts, WIN_A, cfg(0, 1, 0, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_STATUS), ==, MASTER_ABORT);
    /* The ports name the bridge by the bus number. */
    qtest_writew(qts, WIN_A + R_STATUS, MASTER_ABORT);
    g_assert_cmphex(port_read(qts, cfg(1, 4, 0, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_STATUS), ==, MASTER_ABORT);
    qtest_quit(qts);
}

/* Linux's power-off writes the stop-grant special cycle through the ports. */
static void special_cycle(void)
{
    QTestState *qts = start("");

    port_write(qts, 0x8000ff00, 0x120002);
    assert_logged();
    g_assert_true(log_has("special cycle 0x120002"));
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_STATUS), ==, 0);
    win_write(qts, WIN_B, 0x8000ff00, 0x120002);
    assert_logged();
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_STATUS), ==, 0);
    qtest_quit(qts);
}

/* BARs placed through the windows appear at the processors' addresses. */
static void memory_windows(void)
{
    QTestState *qts = start("-device edu,bus=pci.0,addr=1 "
                            "-device edu,bus=pci.1,addr=3");

    edu_enable(qts, WIN_B, 0, 1, PCI_MEM_BASE);
    edu_enable(qts, WIN_A, 1, 3, PCI_MEM_BASE + 0x100000);
    g_assert_cmphex(qtest_readl(qts, MEM_B), ==, EDU_ID);
    g_assert_cmphex(qtest_readl(qts, MEM_A + 0x100000), ==, EDU_ID);
    /* Each bridge's memory is its own: the other bus has nothing there. */
    g_assert_cmphex(qtest_readl(qts, MEM_A), !=, EDU_ID);
    g_assert_cmphex(qtest_readl(qts, MEM_B + 0x100000), !=, EDU_ID);
    /* Memory no device claims is a master abort and reads all ones. */
    g_assert_cmphex(qtest_readl(qts, MEM_A + 0x2000000), ==, 0xffffffff);
    g_assert_cmphex(qtest_readb(qts, MEM_B + 0x3000000), ==, 0xff);
    qtest_writel(qts, MEM_A + 0x100000 + 4, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, MEM_A + 0x100004), ==, ~0x12345678u);
    qtest_quit(qts);
}

/* The test device's port BAR answers a name byte once a test is selected. */
static uint8_t port_name(QTestState *qts, uint16_t base)
{
    qtest_outb(qts, base, 0);
    return qtest_inb(qts, base + 16);
}

static void io_windows(void)
{
    QTestState *qts = start("-device pci-testdev,bus=pci.0,addr=1 "
                            "-device pci-testdev,bus=pci.1,addr=3");

    win_write(qts, WIN_B, cfg(0, 1, 0, 0x14), 0x1001);
    win_write(qts, WIN_B, cfg(0, 1, 0, 0x04), 0x0001);
    win_write(qts, WIN_A, cfg(1, 3, 0, 0x14), 0x9001);
    win_write(qts, WIN_A, cfg(1, 3, 0, 0x04), 0x0001);
    g_assert_cmphex(port_name(qts, 0x1000), ==, 'p');
    g_assert_cmphex(port_name(qts, 0x9000), ==, 'p');
    /* Bridge A's ports start at 0x8000, bridge B's end below it. */
    win_write(qts, WIN_A, cfg(1, 3, 0, 0x14), 0x1101);
    g_assert_cmphex(port_name(qts, 0x1100), ==, 0xff);
    win_write(qts, WIN_B, cfg(0, 1, 0, 0x14), 0x9101);
    g_assert_cmphex(port_name(qts, 0x9100), ==, 0xff);
    qtest_quit(qts);
}

/* The wires of all sixteen entries, as a bit mask. */
static unsigned lines(QTestState *qts)
{
    unsigned mask = 0;

    for (unsigned n = 0; n < 16; n++) {
        mask |= qtest_get_irq(qts, n) << n;
    }
    return mask;
}

static void edu_irq(QTestState *qts, uint64_t reg, bool raise)
{
    qtest_writel(qts, reg + (raise ? EDU_IRQ_RAISE : EDU_IRQ_LOWER), 1);
}

/* INTA of devices 0 to 4 of each bridge reaches the entry the table gives. */
static void routing(void)
{
    static const int line_a[5] = { 0, 1, 2, 3, -1 };
    static const int line_b[5] = { 8, 9, 10, 11, -1 };
    g_autoptr(GString) args = g_string_new("");
    QTestState *qts;

    for (unsigned dev = 0; dev < 5; dev++) {
        g_string_append_printf(args, "-device edu,bus=pci.0,addr=%u "
                               "-device edu,bus=pci.1,addr=%u ", dev, dev);
    }
    qts = start(args->str);
    qtest_irq_intercept_out(qts, LITHIUM);
    qtest_writew(qts, WIN_A + R_IRQ_EN, 0x00ff);
    qtest_writew(qts, WIN_B + R_IRQ_EN, 0x00ff);
    for (unsigned dev = 0; dev < 5; dev++) {
        uint32_t bar = PCI_MEM_BASE + dev * 0x100000;

        edu_enable(qts, WIN_A, 1, dev, bar);
        edu_enable(qts, WIN_B, 0, dev, bar);
        for (unsigned b = 0; b < 2; b++) {
            uint64_t reg = cpu_addr(b ? MEM_B : MEM_A, bar);
            int line = (b ? line_b : line_a)[dev];

            edu_irq(qts, reg, true);
            g_assert_cmphex(lines(qts), ==, line < 0 ? 0 : 1u << line);
            edu_irq(qts, reg, false);
            g_assert_cmphex(lines(qts), ==, 0);
        }
    }
    qtest_quit(qts);
}

/* Bridge A's bit n gates entry n, and bridge B's bit n entry 8 + n. */
static void enable_bits(void)
{
    QTestState *qts = start("-device edu,bus=pci.0,addr=0 "
                            "-device edu,bus=pci.1,addr=3");
    const uint64_t b0 = cpu_addr(MEM_B, PCI_MEM_BASE);
    const uint64_t a3 = cpu_addr(MEM_A, PCI_MEM_BASE);

    qtest_irq_intercept_out(qts, LITHIUM);
    edu_enable(qts, WIN_B, 0, 0, PCI_MEM_BASE);
    edu_enable(qts, WIN_A, 1, 3, PCI_MEM_BASE);
    g_assert_cmphex(qtest_readw(qts, WIN_A + R_IRQ_EN), ==, 0);
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_IRQ_EN), ==, 0);

    edu_irq(qts, b0, true);
    edu_irq(qts, a3, true);
    g_assert_cmphex(lines(qts), ==, 0);
    /* The firmware sets one bit at a time: read, OR, write. */
    qtest_writew(qts, WIN_B + R_IRQ_EN, qtest_readw(qts, WIN_B + R_IRQ_EN) | 1);
    g_assert_cmphex(lines(qts), ==, 1u << 8);
    qtest_writew(qts, WIN_A + R_IRQ_EN,
                 qtest_readw(qts, WIN_A + R_IRQ_EN) | 1 << 3);
    g_assert_cmphex(lines(qts), ==, 1u << 8 | 1u << 3);
    qtest_writew(qts, WIN_B + R_IRQ_EN,
                 qtest_readw(qts, WIN_B + R_IRQ_EN) | 1 << 1);
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_IRQ_EN), ==, 3);
    g_assert_cmphex(lines(qts), ==, 1u << 8 | 1u << 3);
    /* A bit of the other bridge does not gate it. */
    qtest_writew(qts, WIN_B + R_IRQ_EN, 0);
    qtest_writew(qts, WIN_A + R_IRQ_EN, 0xff);
    g_assert_cmphex(lines(qts), ==, 1u << 3);
    edu_irq(qts, a3, false);
    g_assert_cmphex(lines(qts), ==, 0);

    /* Sources that are not PCI functions pass through the same bits. */
    qtest_writew(qts, WIN_A + R_IRQ_EN, 1 << 4);
    qtest_set_irq_in(qts, LITHIUM, "unnamed-gpio-in", 4, 1);
    qtest_set_irq_in(qts, LITHIUM, "unnamed-gpio-in", 12, 1);
    g_assert_cmphex(lines(qts), ==, 1u << 4);
    qtest_writew(qts, WIN_B + R_IRQ_EN, 1 << 4);
    g_assert_cmphex(lines(qts), ==, 1u << 4 | 1u << 12);
    qtest_set_irq_in(qts, LITHIUM, "unnamed-gpio-in", 4, 0);
    g_assert_cmphex(lines(qts), ==, 1u << 12);
    /* A reset clears the enables, and so every wire. */
    qtest_system_reset(qts);
    g_assert_cmphex(lines(qts), ==, 0);
    g_assert_cmphex(qtest_readw(qts, WIN_B + R_IRQ_EN), ==, 0);
    qtest_quit(qts);
}

/* Behind a PCI-to-PCI bridge, the swizzled pins reach the shared entries. */
static void routing_behind_bridge(void)
{
    QTestState *qts = start("-device pci-bridge,id=br,chassis_nr=1,"
                            "bus=pci.0,addr=1,shpc=off "
                            "-device edu,bus=br,addr=0 -device edu,bus=br,addr=1 "
                            "-device edu,bus=br,addr=2 -device edu,bus=br,addr=3");
    static const unsigned line[4] = { 9, 15, 13, 14 };

    qtest_irq_intercept_out(qts, LITHIUM);
    qtest_writew(qts, WIN_B + R_IRQ_EN, 0x00ff);
    /* Bus 2 behind device 1 of bus 0, with the window the cards sit in. */
    win_write(qts, WIN_B, cfg(0, 1, 0, 0x18), 0x00020200);
    win_write(qts, WIN_B, cfg(0, 1, 0, 0x20), 0x80f08000);
    win_write(qts, WIN_B, cfg(0, 1, 0, 0x04), 0x0006);
    for (unsigned slot = 0; slot < 4; slot++) {
        uint32_t bar = PCI_MEM_BASE + slot * 0x100000;

        g_assert_cmphex(win_read(qts, WIN_B, cfg(2, slot, 0, 0)), ==,
                        EDU_VENDOR_DEVICE);
        edu_enable(qts, WIN_B, 2, slot, bar);
        edu_irq(qts, cpu_addr(MEM_B, bar), true);
        g_assert_cmphex(lines(qts), ==, 1u << line[slot]);
        edu_irq(qts, cpu_addr(MEM_B, bar), false);
    }
    g_assert_cmphex(lines(qts), ==, 0);
    /* The ports reach the same bus. */
    g_assert_cmphex(port_read(qts, cfg(2, 1, 0, 0)), ==, EDU_VENDOR_DEVICE);
    qtest_quit(qts);
}

/* Bus masters reach RAM below 2 GiB and no other device's registers. */
static void bus_master(void)
{
    QTestState *qts = start("-device edu,bus=pci.1,addr=3,dma_mask=0xffffffff "
                            "-device edu,bus=pci.1,addr=2");
    const uint64_t dma = cpu_addr(MEM_A, PCI_MEM_BASE);
    const uint64_t peer = cpu_addr(MEM_A, PCI_MEM_BASE + 0x100000);
    uint32_t word = 0x11223344, back = 0;

    edu_enable(qts, WIN_A, 1, 3, PCI_MEM_BASE);
    edu_enable(qts, WIN_A, 1, 2, PCI_MEM_BASE + 0x100000);
    qtest_memwrite(qts, 0x1000, &word, 4);
    /* RAM to the device's buffer at 0x40000 and back to other RAM. */
    qtest_writel(qts, dma + 0x80, 0x1000);
    qtest_writel(qts, dma + 0x88, 0x40000);
    qtest_writel(qts, dma + 0x90, 4);
    qtest_writel(qts, dma + 0x98, 1);
    qtest_clock_step(qts, 200000000);
    qtest_writel(qts, dma + 0x80, 0x40000);
    qtest_writel(qts, dma + 0x88, 0x2000);
    qtest_writel(qts, dma + 0x90, 4);
    qtest_writel(qts, dma + 0x98, 3);
    qtest_clock_step(qts, 200000000);
    qtest_memread(qts, 0x2000, &back, 4);
    g_assert_cmphex(back, ==, 0x11223344);
    /* A write into the other device's register block goes nowhere. */
    qtest_writel(qts, dma + 0x80, 0x40000);
    qtest_writel(qts, dma + 0x88, PCI_MEM_BASE + 0x100004);
    qtest_writel(qts, dma + 0x90, 4);
    qtest_writel(qts, dma + 0x98, 3);
    qtest_clock_step(qts, 200000000);
    g_assert_cmphex(qtest_readl(qts, peer + 4), ==, 0);
    qtest_quit(qts);
}

/* Link up as the Windows driver does it, then the PROM's store. */
static void audio_host_control(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(qtest_readw(qts, AUDIO), ==, 0);
    qtest_writew(qts, AUDIO, 0x8000);
    g_assert_cmphex(qtest_readw(qts, AUDIO) & 4, ==, 0);
    qtest_writew(qts, AUDIO, 0);
    qtest_writew(qts, AUDIO, 0x4000);
    /* Neither exactly 0x4000 nor with bit 1: Linux finds a codec. */
    g_assert_cmphex(qtest_readw(qts, AUDIO), ==, 0x4001);
    qtest_writel(qts, AUDIO, 0x4100);
    g_assert_cmphex(qtest_readl(qts, AUDIO), ==, 0x4101);
    /* Bits 1 and 2 are never set, whatever is written. */
    qtest_writel(qts, AUDIO, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, AUDIO), ==, 0xfffffff9);
    qtest_writew(qts, AUDIO, 0x0100);
    g_assert_cmphex(qtest_readw(qts, AUDIO), ==, 0x0100);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, AUDIO), ==, 0);
    qtest_quit(qts);
}

static void codec_set(QTestState *qts, unsigned reg, uint16_t val)
{
    qtest_writew(qts, AUDIO + A_DATA, val);
    qtest_writew(qts, AUDIO + A_CMD, reg);
}

static uint16_t codec_get(QTestState *qts, unsigned reg)
{
    qtest_writew(qts, AUDIO + A_CMD, 0x80 | reg);
    return qtest_readw(qts, AUDIO + A_DATA);
}

static void audio_link(QTestState *qts)
{
    qtest_writew(qts, AUDIO, 0x8000);
    qtest_writew(qts, AUDIO, 0);
    qtest_writew(qts, AUDIO, 0x4000);
}

/* The driver's start-up: link, INIT, power-up, then the converters. */
static void audio_ready(QTestState *qts)
{
    audio_link(qts);
    qtest_clock_step(qts, 2 * MS);
    codec_set(qts, 26, 0x0195);
    codec_set(qts, 28, 0x4400);
    qtest_clock_step(qts, 480 * MS);
    codec_set(qts, 27, 0x01d3);
    codec_set(qts, 28, 0x5c00);
    codec_set(qts, 15, 0x0205);
}

static void audio_codec_port(void)
{
    QTestState *qts = start("");

    /* Without the link a codec access is refused. */
    qtest_writew(qts, AUDIO + A_CMD, 0x80);
    assert_logged();
    audio_link(qts);
    qtest_clock_step(qts, MS);
    /* Status register 0 reads PDNO and the revision, and the port is idle. */
    g_assert_cmphex(codec_get(qts, 0), ==, 0x4001);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_CMD), ==, 0x80);
    /* A write: data first, then the register number. */
    codec_set(qts, 26, 0x0195);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_CMD), ==, 26);
    /* A read: the read flag and the number, then the data. */
    qtest_writew(qts, AUDIO + A_DATA, 0);
    g_assert_cmphex(codec_get(qts, 26), ==, 0x0195);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_CMD), ==, 0x80 | 26);
    /* Everything else holds the data sheet's reset value. */
    g_assert_cmphex(codec_get(qts, 27), ==, 0x00c0);
    g_assert_cmphex(codec_get(qts, 3), ==, 0x8888);
    g_assert_cmphex(codec_get(qts, 17), ==, 48000);
    g_assert_cmphex(codec_get(qts, 28), ==, 0xc400);
    qtest_quit(qts);
}

static void audio_codec_timing(void)
{
    QTestState *qts = start("");

    audio_link(qts);
    qtest_clock_step(qts, 599 * US);
    /* A command waits, busy, for INIT to clear and then reads it clear. */
    qtest_writew(qts, AUDIO + A_CMD, 0x80);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_CMD), ==, 0x8080);
    qtest_clock_step(qts, 1 * US);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_CMD), ==, 0x80);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_DATA), ==, 0x4001);
    /* Clearing PDNI starts the 470 ms power-up and 4 ms autocalibration. */
    codec_set(qts, 28, 0x4400);
    qtest_clock_step(qts, 473 * MS);
    g_assert_cmphex(codec_get(qts, 0), ==, 0x4001);
    qtest_clock_step(qts, 1 * MS);
    g_assert_cmphex(codec_get(qts, 0), ==, 0x0001);
    /* Reset puts INIT and PDNO back and the registers at their defaults. */
    codec_set(qts, 27, 0x01d3);
    g_assert_cmphex(codec_get(qts, 27), ==, 0x01d3);
    audio_link(qts);
    qtest_clock_step(qts, MS);
    g_assert_cmphex(codec_get(qts, 0), ==, 0x4001);
    g_assert_cmphex(codec_get(qts, 27), ==, 0x00c0);
    qtest_quit(qts);
}

/* Linux's li_init and first codec read: reset, 1 us, link, 1 us, poll busy. */
static void audio_linux_probe(void)
{
    QTestState *qts = start("");
    unsigned polls = 0;

    qtest_writel(qts, AUDIO, 0x8000);
    qtest_clock_step(qts, 1 * US);
    qtest_writel(qts, AUDIO, 0x4000);
    qtest_clock_step(qts, 1 * US);
    qtest_writel(qts, AUDIO + A_CMD, 0x80);
    while (qtest_readl(qts, AUDIO + A_CMD) & 0x8000) {
        /* The driver gives up after two jiffies, 20 ms at 100 Hz. */
        g_assert_cmpuint(++polls, <, 200);
        qtest_clock_step(qts, 100 * US);
    }
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_DATA) & 0x8000, ==, 0);
    qtest_quit(qts);
}

static void audio_storage(void)
{
    QTestState *qts = start("");

    for (unsigned off = A_LITHIUM_COMM1_BASE; off < A_PAST_REGS; off += 4) {
        if (off != A_IN_CTL && off != A_OUT_CTL) {
            qtest_writel(qts, AUDIO + off, 0x20000000 + off);
            g_assert_cmphex(qtest_readl(qts, AUDIO + off), ==,
                            0x20000000 + off);
        }
    }
    for (unsigned off = A_LITHIUM_AUDIO1_UST;
         off < A_LITHIUM_AUDIO2_MSC + 4; off += 4) {
        qtest_writel(qts, AUDIO + off, 0x1000 + off);
        g_assert_cmphex(qtest_readl(qts, AUDIO + off), ==, 0x1000 + off);
    }
    /* The interrupt status clears by writing ones; the mask is plain. */
    qtest_writel(qts, AUDIO + A_LITHIUM_INTR_STATUS, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 0);
    qtest_writew(qts, AUDIO + A_LITHIUM_INTR_STATUS, 0x8000);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 0);
    qtest_writel(qts, AUDIO + A_MASK, 0x8f);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_MASK), ==, 0x8f);
    qtest_writel(qts, AUDIO + A_LITHIUM_UST_LOW, 5);
    qtest_writel(qts, AUDIO + A_LITHIUM_UST_HIGH, 6);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_UST_LOW), ==, 5);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_UST_HIGH), ==, 6);

    /* The pointers are bytes; a whole-word control store loads both. */
    qtest_writeb(qts, AUDIO + A_IN_CTL, 0x12);
    qtest_writeb(qts, AUDIO + A_IN_CTL + 1, 0x34);
    g_assert_cmphex(qtest_readw(qts, AUDIO + A_IN_CTL), ==, 0x3412);
    qtest_writel(qts, AUDIO + A_IN_CTL, 0x5000abcd);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_IN_CTL), ==, 0x5000abcd);
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 0x56);
    qtest_writel(qts, AUDIO + A_OUT_CTL, 0x70000000);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_OUT_CTL), ==, 0x70000000);

    qtest_writel(qts, SILENCE + A_SILENCE, 0x80808080);
    g_assert_cmphex(qtest_readl(qts, SILENCE + A_SILENCE), ==, 0x80808080);
    qtest_writel(qts, WORDS + A_COPY(0), 0);
    qtest_writel(qts, WORDS + A_COPY(1), 0x11);
    g_assert_cmphex(qtest_readl(qts, WORDS + A_COPY(1)), ==, 0x11);
    /* Everything else of the engine is refused and logged. */
    g_assert_cmphex(qtest_readl(qts, AUDIO + 0x20), ==, 0);
    assert_logged();
    qtest_writel(qts, AUDIO + 0x400, 1);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_PAST_REGS), ==, 0);
    assert_logged();
    g_assert_cmphex(qtest_readl(qts, SILENCE), ==, 0);
    assert_logged();
    qtest_writel(qts, WORDS, 1);
    assert_logged();
    qtest_quit(qts);
}

/* A ring at RING, as the NT driver programs it: 16-bit stereo, 8 KiB. */
static void audio_ring(QTestState *qts, unsigned row, uint32_t cfg)
{
    const uint64_t base = AUDIO + (row ? A_LITHIUM_COMM2_BASE :
                                         A_LITHIUM_COMM1_BASE);

    qtest_writel(qts, base, RING >> 8 | 1 << 29);
    qtest_writel(qts, base + 8, cfg);
    qtest_writel(qts, base + 4, 7 << 28 | R_LITHIUM_COMM1_CTL_DMA_ENABLE_MASK);
}

static void audio_output_ring(void)
{
    QTestState *qts = start("");
    uint8_t data[2048];

    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = i * 37;
    }
    qtest_memwrite(qts, RING, data, sizeof(data));
    audio_ready(qts);
    audio_ring(qts, 1, 1 | 4 | 8);
    /* The driver hands over 64 steps (2 KiB) with a one-byte store. */
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 64);
    /* 5 ms at 48 kHz is 240 frames of 4 bytes: 30 steps of 32 bytes. */
    qtest_clock_step(qts, 5 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 30);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL), ==, 64);
    g_assert_cmpuint(qtest_readl(qts, AUDIO + A_LITHIUM_AUDIO2_MSC), ==, 240);
    g_assert_cmpuint(qtest_readl(qts, AUDIO + A_LITHIUM_AUDIO2_UST), ==,
                     qtest_readl(qts, AUDIO + A_LITHIUM_UST_LOW));
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 0);
    /* The ring runs dry at the driver's pointer and says so. */
    qtest_clock_step(qts, 20 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 64);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 4);
    /* Dry time is not repaid when data arrives. */
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 70);
    qtest_clock_step(qts, 1 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 70);
    /* Link down stops the clock. */
    qtest_writew(qts, AUDIO, 0);
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 100);
    qtest_clock_step(qts, 20 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 70);
    qtest_quit(qts);
}

/* The Linux assignment: DAC1 on generator 1, the ADC on generator 2. */
static void audio_rate_generators(void)
{
    QTestState *qts = start("");

    audio_ready(qts);
    codec_set(qts, 17, 24000);
    codec_set(qts, 20, 12000);
    audio_ring(qts, 1, 1 | 4 | 8);
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 200);
    /* NT: DAC1 on generator 2, 12 kHz: 10 ms is 120 frames, 15 steps. */
    qtest_clock_step(qts, 10 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 15);
    codec_set(qts, 15, 0x010a);
    qtest_clock_step(qts, 10 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 15 + 30);
    /* A generator that is switched off gives no clock. */
    codec_set(qts, 28, 0x4400);
    qtest_clock_step(qts, 10 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 15 + 30);
    qtest_quit(qts);
}

static void audio_input_ring(void)
{
    QTestState *qts = start("");
    uint8_t ones[512], back[512];

    memset(ones, 0xff, sizeof(ones));
    qtest_memwrite(qts, RING, ones, sizeof(ones));
    audio_ready(qts);
    audio_ring(qts, 0, 1 | 4);
    /* 1 ms is 48 frames of 4 bytes: 6 steps of silence into the ring. */
    qtest_clock_step(qts, 1 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_IN_CTL), ==, 6);
    qtest_memread(qts, RING, back, sizeof(back));
    for (unsigned i = 0; i < sizeof(back); i++) {
        g_assert_cmphex(back[i], ==, i < 192 ? 0 : 0xff);
    }
    /* With nobody reading, the ring fills to one step short and overflows. */
    qtest_clock_step(qts, 200 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_IN_CTL), ==, 255);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 1);
    qtest_quit(qts);
}

/* Cobalt line 22 follows status and mask; the status clears with ones. */
static void audio_interrupt(void)
{
    QTestState *qts = start("");

    qtest_irq_intercept_out_named(qts, "/machine/lithium-audio",
                                  "sysbus-irq");
    audio_ready(qts);
    audio_ring(qts, 1, 1 | 4 | 8);
    qtest_clock_step(qts, 1 * MS);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 4);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_writel(qts, AUDIO + A_MASK, 4);
    g_assert_true(qtest_get_irq(qts, 0));
    qtest_writel(qts, AUDIO + A_LITHIUM_INTR_STATUS, 1);
    g_assert_true(qtest_get_irq(qts, 0));
    qtest_writel(qts, AUDIO + A_LITHIUM_INTR_STATUS, 0xffffffff);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_quit(qts);
}

static void audio_time_counter(void)
{
    QTestState *qts = start("");
    uint32_t low = qtest_readl(qts, AUDIO + A_LITHIUM_UST_LOW);

    g_assert_cmpuint(low, ==, 0);
    qtest_clock_step(qts, 1 * MS);
    g_assert_cmpuint(qtest_readl(qts, AUDIO + A_LITHIUM_UST_LOW), ==, 1000);
    /* The time driver stores zero to both words at load. */
    qtest_writel(qts, AUDIO + A_LITHIUM_UST_LOW, 0xfffffff0);
    qtest_writel(qts, AUDIO + A_LITHIUM_UST_HIGH, 3);
    qtest_clock_step(qts, 16 * US);
    g_assert_cmpuint(qtest_readl(qts, AUDIO + A_LITHIUM_UST_LOW), ==, 0);
    g_assert_cmpuint(qtest_readl(qts, AUDIO + A_LITHIUM_UST_HIGH), ==, 4);
    qtest_system_reset(qts);
    g_assert_cmpuint(qtest_readl(qts, AUDIO + A_LITHIUM_UST_HIGH), ==, 0);
    qtest_quit(qts);
}

/* The host hears the ring: a wav file of what the ring held is not silent. */
static void audio_play_to_wav(void)
{
    g_autofree char *wav = g_strdup_printf("%s/play.wav", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=a,path=%s -global sgi-lithium-audio.audiodev=a", wav);
    QTestState *qts = start(args);
    g_autofree char *contents = NULL;
    uint8_t data[2048];
    gsize len;
    bool loud = false;

    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = (i & 2) ? 0x40 : 0xc0;
    }
    qtest_memwrite(qts, RING, data, sizeof(data));
    audio_ready(qts);
    /* The driver's last start-up step unmutes DAC1 at 0 dB. */
    codec_set(qts, 9, 0x0808);
    audio_ring(qts, 1, 1 | 4 | 8);
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 64);
    qtest_clock_step(qts, 30 * MS);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(wav, &contents, &len, NULL));
    g_assert_cmpuint(len, >, 44 + 1024);
    for (gsize i = 44; i < len; i++) {
        loud |= contents[i] != 0;
    }
    g_assert_true(loud);
    unlink(wav);
}

/* Without a host backend the engine still runs and the ring still drains. */
static void audio_play_to_none(void)
{
    QTestState *qts = start("-audiodev none,id=a "
                            "-global sgi-lithium-audio.audiodev=a");

    audio_ready(qts);
    audio_ring(qts, 1, 1 | 4 | 8);
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 64);
    qtest_clock_step(qts, 5 * MS);
    g_assert_cmpuint(qtest_readb(qts, AUDIO + A_OUT_CTL + 1), ==, 30);
    qtest_quit(qts);
}

/* A 16-bit stereo WAV: `first` frames of (l0, r0), then (l, r). */
static char *write_wav(unsigned rate, unsigned frames, int16_t l0, int16_t r0,
                        unsigned first, int16_t l, int16_t r)
{
    static unsigned wavs;
    char *path = g_strdup_printf("%s/in-%u.wav", tmp_dir, wavs++);
    uint8_t *w = g_malloc0(44 + frames * 4);

    memcpy(w, "RIFFxxxxWAVEfmt ", 16);
    stl_le_p(w + 4, 36 + frames * 4);
    stl_le_p(w + 16, 16);
    stw_le_p(w + 20, 1);
    stw_le_p(w + 22, 2);
    stl_le_p(w + 24, rate);
    stl_le_p(w + 28, rate * 4);
    stw_le_p(w + 32, 4);
    stw_le_p(w + 34, 16);
    memcpy(w + 36, "data", 4);
    stl_le_p(w + 40, frames * 4);
    for (unsigned i = 0; i < frames; i++) {
        stw_le_p(w + 44 + i * 4, i < first ? l0 : l);
        stw_le_p(w + 46 + i * 4, i < first ? r0 : r);
    }
    g_assert_true(g_file_set_contents(path, (char *)w, 44 + frames * 4, NULL));
    g_free(w);
    return path;
}

/* Record 100 ms of a constant host input: silent frames, last frame. */
static unsigned record(const char *wav, uint16_t reg2, uint16_t reg27,
                       int16_t *l, int16_t *r)
{
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=a,input-path=%s,path=%s/rec.wav "
        "-global sgi-lithium-audio.audiodev=a", wav, tmp_dir);
    QTestState *qts = start(args);
    uint8_t ring[8192];
    unsigned frames, silent = 0;

    memset(ring, 0xff, sizeof(ring));
    qtest_memwrite(qts, RING, ring, sizeof(ring));
    audio_ready(qts);
    /* 8 kHz keeps the 8 KiB ring from filling in 100 ms. */
    codec_set(qts, 17, 8000);
    codec_set(qts, 2, reg2);
    codec_set(qts, 27, reg27);
    audio_ring(qts, 0, 1 | 4);
    qtest_clock_step(qts, 100 * MS);
    frames = qtest_readb(qts, AUDIO + A_IN_CTL) * 8;
    qtest_memread(qts, RING, ring, sizeof(ring));
    g_assert_cmpuint(frames, ==, 800);
    /* Nothing past the write pointer was touched. */
    for (unsigned i = frames * 4; i < sizeof(ring); i++) {
        g_assert_cmphex(ring[i], ==, 0xff);
    }
    for (unsigned i = 0; i < frames; i++) {
        silent += !ldl_le_p(ring + i * 4);
    }
    g_test_message("%u of %u frames silent", silent, frames);
    *l = lduw_le_p(ring + (frames - 1) * 4);
    *r = lduw_le_p(ring + (frames - 1) * 4 + 2);
    qtest_quit(qts);
    return silent;
}

/* The ring takes what the host delivers, after the host's start-up silence. */
static void audio_capture_host_input(void)
{
    g_autofree char *wav = write_wav(8000, 8000, 0, 0, 0, 1000, -2000);
    int16_t l, r;
    unsigned silent = record(wav, 0, 0x01d3, &l, &r);

    g_assert_cmpint(l, ==, 1000);
    g_assert_cmpint(r, ==, -2000);
    /* The 20 ms head start on top of the host's own start: 15 ms at least. */
    g_assert_cmpuint(silent, >=, 120);
    g_assert_cmpuint(silent, <, 400);
    unlink(wav);
}

/* A ring nobody empties loses the host's audio; it is not replayed. */
static void audio_capture_overflow(void)
{
    /* 0.5 s of one frame, then another. */
    g_autofree char *wav = write_wav(8000, 24000, 1000, -2000, 4000,
                                      3000, -4000);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=a,input-path=%s,path=%s/rec.wav "
        "-global sgi-lithium-audio.audiodev=a", wav, tmp_dir);
    QTestState *qts = start(args);
    uint8_t ring[8192];
    unsigned old, new, fresh;

    audio_ready(qts);
    codec_set(qts, 17, 8000);
    audio_ring(qts, 0, 1 | 4);
    /* The 8 KiB ring holds 256 ms: it is full long before 600 ms. */
    qtest_clock_step(qts, 600 * MS);
    old = qtest_readb(qts, AUDIO + A_IN_CTL);
    g_assert_cmpuint(old, ==, 255);
    g_assert_cmphex(qtest_readl(qts, AUDIO + A_LITHIUM_INTR_STATUS), ==, 1);
    qtest_writeb(qts, AUDIO + A_IN_CTL + 1, old);
    qtest_clock_step(qts, 60 * MS);
    new = qtest_readb(qts, AUDIO + A_IN_CTL);
    fresh = ((new - old) & 255) * 8;
    g_assert_cmpuint(fresh, >, 300);
    qtest_memread(qts, RING, ring, sizeof(ring));
    for (unsigned i = 0; i < fresh; i++) {
        unsigned at = ((old * 32 + i * 4) & 8191);

        g_assert_cmpint((int16_t)lduw_le_p(ring + at), ==, 3000);
        g_assert_cmpint((int16_t)lduw_le_p(ring + at + 2), ==, -4000);
    }
    qtest_quit(qts);
    unlink(wav);
}

/* Register 2 selects the source and the gain; register 27 enables the ADCs. */
static void audio_capture_levels(void)
{
    static const struct {
        uint16_t reg2, reg27;
        int l, r;
    } cases[] = {
        { 0x0000, 0x01d3, 1000, -2000 },
        { 0x0f0f, 0x01d3, 13335, -26670 },      /* 22.5 dB */
        { 0x2020, 0x01d3, 1000, -2000 },        /* microphone */
        { 0x3030, 0x01d3, 10000, -20000 },      /* microphone, 20 dB boost */
        { 0x0000, 0x01d1, 1000, 0 },            /* right ADC off */
        { 0x6000, 0x01d3, 0, -2000 },           /* left: CD input, silent */
        { 0xe0e0, 0x01d3, 0, 0 },               /* DAC2 output: unmodelled */
    };
    g_autofree char *wav = write_wav(8000, 8000, 0, 0, 0, 1000, -2000);

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        int16_t l, r;

        record(wav, cases[i].reg2, cases[i].reg27, &l, &r);
        g_test_message("case %u: %d, %d", i, l, r);
        g_assert_cmpint(abs(l - cases[i].l), <=, 3);
        g_assert_cmpint(abs(r - cases[i].r), <=, 3);
    }
    /* A source the model cannot feed is logged. */
    g_assert_true(log_has("has no host input"));
    unlink(wav);
}

/* Play a constant at the given output level; return the peaks of the wav. */
static void play_level(uint16_t reg9, uint16_t reg11, int *l, int *r)
{
    g_autofree char *wav = g_strdup_printf("%s/level.wav", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=a,path=%s -global sgi-lithium-audio.audiodev=a", wav);
    QTestState *qts = start(args);
    g_autofree char *contents = NULL;
    uint8_t data[2048];
    gsize len;

    for (unsigned i = 0; i < sizeof(data); i += 4) {
        stw_le_p(data + i, 0x4000);
        stw_le_p(data + i + 2, -0x4000);
    }
    qtest_memwrite(qts, RING, data, sizeof(data));
    audio_ready(qts);
    codec_set(qts, 9, reg9);
    codec_set(qts, 11, reg11);
    audio_ring(qts, 1, 1 | 4 | 8);
    qtest_writeb(qts, AUDIO + A_OUT_CTL, 64);
    qtest_clock_step(qts, 30 * MS);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(wav, &contents, &len, NULL));
    *l = *r = 0;
    for (gsize i = 44; i + 4 <= len; i += 4) {
        *l = MAX(*l, abs((int16_t)lduw_le_p(contents + i)));
        *r = MAX(*r, abs((int16_t)lduw_le_p(contents + i + 2)));
    }
    unlink(wav);
}

/* Registers 9 and 11 set the output level, a mute bit for each side. */
static void audio_output_levels(void)
{
    static const struct {
        uint16_t reg9, reg11;
        int l, r;
    } cases[] = {
        { 0x8888, 0x0000, 0, 0 },               /* reset: muted */
        { 0x0808, 0x0000, 16384, 16384 },       /* 0 dB */
        { 0x0c0c, 0x0000, 8211, 8211 },         /* -6 dB */
        { 0x0000, 0x0000, 32767, 32768 },       /* +12 dB clips */
        { 0x8808, 0x0000, 0, 16384 },           /* left muted */
        { 0x0888, 0x0000, 16384, 0 },           /* right muted */
        { 0x0808, 0x0808, 4116, 4116 },         /* -12 dB digital */
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        int l, r;

        play_level(cases[i].reg9, cases[i].reg11, &l, &r);
        g_test_message("case %u: %d, %d", i, l, r);
        g_assert_cmpint(abs(l - cases[i].l), <=, 3);
        g_assert_cmpint(abs(r - cases[i].r), <=, 3);
    }
}

/* The firmware copies 117 dwords into the four pages at 0xff018000. */
static void audio_window(void)
{
    QTestState *qts = start("");

    for (unsigned i = 0; i < 117; i++) {
        qtest_writel(qts, WINDOW + 4 * i, 0x1000 + i);
    }
    qtest_writel(qts, WINDOW + 0x3ffc, 0xfeedface);
    for (unsigned i = 0; i < 117; i++) {
        g_assert_cmphex(qtest_readl(qts, WINDOW + 4 * i), ==, 0x1000 + i);
    }
    g_assert_cmphex(qtest_readl(qts, WINDOW + 0x3ffc), ==, 0xfeedface);
    qtest_quit(qts);
}

/* Pending state arrives with the registers. */
static void migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("-device edu,bus=pci.1,addr=3");
    QTestState *to = start("-device edu,bus=pci.1,addr=3 -incoming defer");

    qtest_writew(from, WIN_A + R_BUS, 0xff07);
    qtest_writew(from, WIN_B + R_IRQ_EN, 0x00ff);
    qtest_writel(from, WIN_B + R_58, 0x81f);
    qtest_writel(from, WIN_A + A_LITHIUM_BRIDGE_40, 0x01000020);
    qtest_writel(from, WIN_A + A_LITHIUM_CFG_ADDR, cfg(7, 3, 0, 0));
    audio_ready(from);
    codec_set(from, 2, 0x3a3a);
    codec_set(from, 9, 0x0c0c);
    audio_ring(from, 1, 1 | 4 | 8);
    qtest_writeb(from, AUDIO + A_OUT_CTL, 64);
    qtest_clock_step(from, 3 * MS);
    qtest_writel(from, AUDIO + A_LITHIUM_UST_HIGH, 9);
    qtest_writel(from, WINDOW, 0xfeedface);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(qtest_readw(to, WIN_A + R_BUS), ==, 0xff07);
    g_assert_cmphex(qtest_readw(to, WIN_B + R_IRQ_EN), ==, 0x00ff);
    g_assert_cmphex(qtest_readl(to, WIN_B + R_58), ==, 0x81f);
    g_assert_cmphex(qtest_readl(to, WIN_A + A_LITHIUM_BRIDGE_40), ==,
                    0x01000020);
    g_assert_cmphex(qtest_readl(to, WIN_A + A_LITHIUM_CFG_DATA), ==,
                    EDU_VENDOR_DEVICE);
    g_assert_cmphex(qtest_readw(to, AUDIO), ==, 0x4001);
    g_assert_cmphex(codec_get(to, 26), ==, 0x0195);
    g_assert_cmphex(codec_get(to, 15), ==, 0x0205);
    g_assert_cmphex(codec_get(to, 2), ==, 0x3a3a);
    g_assert_cmphex(codec_get(to, 9), ==, 0x0c0c);
    g_assert_cmphex(codec_get(to, 0), ==, 0x0001);
    g_assert_cmpuint(qtest_readl(to, AUDIO + A_LITHIUM_UST_HIGH), ==, 9);
    /* A running ring carries on from where it was. */
    g_assert_cmpuint(qtest_readb(to, AUDIO + A_OUT_CTL + 1), ==, 18);
    qtest_clock_step(to, 2 * MS);
    g_assert_cmpuint(qtest_readb(to, AUDIO + A_OUT_CTL + 1), ==, 30);
    g_assert_cmphex(qtest_readl(to, WINDOW), ==, 0xfeedface);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

/* Equal bus numbers on both bridges: a port cycle tries bridge B first. */
static void port_bus_order(void)
{
    QTestState *qts = start("-device edu,bus=pci.0,addr=1 "
                            "-device pci-testdev,bus=pci.1,addr=1");

    qtest_writeb(qts, WIN_A + R_BUS, 0);
    g_assert_cmphex(port_read(qts, cfg(0, 1, 0, 0)), ==, EDU_VENDOR_DEVICE);
    qtest_writeb(qts, WIN_A + R_BUS, 1);
    g_assert_cmphex(port_read(qts, cfg(1, 1, 0, 0)), !=, EDU_VENDOR_DEVICE);
    g_assert_cmphex(port_read(qts, cfg(1, 1, 0, 0)), ==, 0x00051b36);
    qtest_quit(qts);
}

/* Bus masters reach RAM below 2 GiB and nothing above it. */
static void bus_master_limit(void)
{
    QTestState *qts = start("-m 2560M "
                            "-device edu,bus=pci.1,addr=3,dma_mask=0xffffffff");
    const uint64_t dma = cpu_addr(MEM_A, PCI_MEM_BASE);
    uint32_t word = 0x55aa55aa;
    static const uint32_t targets[] = { 0x7ffffff0, 0x90000000 };

    edu_enable(qts, WIN_A, 1, 3, PCI_MEM_BASE);
    qtest_memwrite(qts, 0x1000, &word, 4);
    for (unsigned i = 0; i < ARRAY_SIZE(targets); i++) {
        /* RAM to the device's buffer, then the buffer out to the target. */
        qtest_writel(qts, dma + 0x80, 0x1000);
        qtest_writel(qts, dma + 0x88, 0x40000);
        qtest_writel(qts, dma + 0x90, 4);
        qtest_writel(qts, dma + 0x98, 1);
        qtest_clock_step(qts, 200000000);
        qtest_writel(qts, dma + 0x80, 0x40000);
        qtest_writel(qts, dma + 0x88, targets[i]);
        qtest_writel(qts, dma + 0x90, 4);
        qtest_writel(qts, dma + 0x98, 3);
        qtest_clock_step(qts, 200000000);
        g_assert_cmphex(qtest_readl(qts, targets[i]), ==,
                        i ? 0 : 0x55aa55aa);
    }
    qtest_quit(qts);
}

/* Introspecting the type makes a second instance beside the machine's own. */
static void audio_second_instance(void)
{
    QTestState *qts = start("");
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-list-properties',"
                           " 'arguments': {'typename': 'sgi-lithium-audio'}}");

    g_assert_true(qdict_haskey(rsp, "return"));
    qobject_unref(rsp);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-lithium-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-lithium/identity", identity);
    qtest_add_func("/sgi-lithium/stored-registers", stored_registers);
    qtest_add_func("/sgi-lithium/device-words", device_words);
    qtest_add_func("/sgi-lithium/bus-numbers", bus_numbers);
    qtest_add_func("/sgi-lithium/config-access", config_access);
    qtest_add_func("/sgi-lithium/special-cycle", special_cycle);
    qtest_add_func("/sgi-lithium/memory-windows", memory_windows);
    qtest_add_func("/sgi-lithium/io-windows", io_windows);
    qtest_add_func("/sgi-lithium/routing", routing);
    qtest_add_func("/sgi-lithium/enable-bits", enable_bits);
    qtest_add_func("/sgi-lithium/routing-behind-bridge", routing_behind_bridge);
    qtest_add_func("/sgi-lithium/bus-master", bus_master);
    qtest_add_func("/sgi-lithium/audio-host-control", audio_host_control);
    qtest_add_func("/sgi-lithium/audio-codec-port", audio_codec_port);
    qtest_add_func("/sgi-lithium/audio-codec-timing", audio_codec_timing);
    qtest_add_func("/sgi-lithium/audio-linux-probe", audio_linux_probe);
    qtest_add_func("/sgi-lithium/audio-storage", audio_storage);
    qtest_add_func("/sgi-lithium/audio-output-ring", audio_output_ring);
    qtest_add_func("/sgi-lithium/audio-rate-generators", audio_rate_generators);
    qtest_add_func("/sgi-lithium/audio-input-ring", audio_input_ring);
    qtest_add_func("/sgi-lithium/audio-interrupt", audio_interrupt);
    qtest_add_func("/sgi-lithium/audio-time-counter", audio_time_counter);
    qtest_add_func("/sgi-lithium/audio-play-to-wav", audio_play_to_wav);
    qtest_add_func("/sgi-lithium/audio-play-to-none", audio_play_to_none);
    qtest_add_func("/sgi-lithium/audio-capture-host-input",
                   audio_capture_host_input);
    qtest_add_func("/sgi-lithium/audio-capture-levels", audio_capture_levels);
    qtest_add_func("/sgi-lithium/audio-capture-overflow",
                   audio_capture_overflow);
    qtest_add_func("/sgi-lithium/audio-output-levels", audio_output_levels);
    qtest_add_func("/sgi-lithium/audio-window", audio_window);
    qtest_add_func("/sgi-lithium/port-bus-order", port_bus_order);
    qtest_add_func("/sgi-lithium/bus-master-limit", bus_master_limit);
    qtest_add_func("/sgi-lithium/audio-second-instance", audio_second_instance);
    qtest_add_func("/sgi-lithium/migration", migration);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
