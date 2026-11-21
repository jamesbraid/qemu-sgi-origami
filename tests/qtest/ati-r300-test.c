/*
 * ATI R300 and R350 PCI function (ati-r300): the shell's contract through a
 * PIC head. Configuration space, BAR sizes, the register window, the I/O
 * index and data ports, the frame buffer, the interrupt line, the option ROM
 * and a reset. The engine's own behaviour is tested in rust/ati-r300.
 *
 * Expected values come from the page docs/system/mips/sgi/hardware/ati-r300.rst
 * and the AMD register guides it cites, not from the device.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "hw/pci/pci_regs.h"
#include "sgi-migrate.h"
#include <glib/gstdio.h>

#define BASE            0x100000000000ULL
#define HEAD(n)         (BASE + (n) * 0x800000ULL)
#define CFG(slot)       (HEAD(0) + 0x20000 + (slot) * 0x1000)
#define PCI_MEMORY(a)   (HEAD(0) + 0x40000000ULL + (a))
#define SHORT_WINDOW(w) (HEAD(0) + (w == 0 ? 0x200000 : 0x400000))
#define SHORT_DEVICE(w) (HEAD(0) + 0x200 + (w) * 8)
#define SLOT            1

/* Where the test puts the BARs. */
#define BAR0_PCI        0x08000000u     /* 128 MiB, aligned to its size */
#define BAR2_PCI        0x01000000u
#define ROM_PCI         0x02000000u
#define IO_PCI          0x40u           /* a 1 MiB short window base, in MiB */

/* Register offsets from AMD's R3xx and R5xx guides. */
#define R_GEN_INT_CNTL   0x40
#define R_GEN_INT_STATUS 0x44
#define R_CP_ME_CNTL     0x7d0
#define R_SCRATCH_REG0   0x15e0
#define R_RB3D_CMASK     0x4e0c      /* RB3D_COLOR_CHANNEL_MASK */

#define INT_SW           (1u << 25)
#define INT_SW_FIRE      (1u << 26)
/* The status word's bit 3, seen through the dword that holds the command. */
#define PCI_STATUS_INTX  (1u << 19)

#define ROM_SIZE         0x10000

#define TARGET           0x20000000ULL /* the fabric's RAM, as the CPU sees it */
#define R_CP_RB_BASE     0x700
#define R_CP_RB_CNTL     0x704
#define R_CP_RB_RPTR_ADDR 0x70c
#define R_CP_RB_WPTR     0x714
#define R_CP_CSQ_CNTL    0x740
#define DEVICE_REG(slot) (HEAD(0) + 0x200 + 8 * ((slot) - 1))
#define DMA_BIT19        (1u << 19)

static char *rom_file(void)
{
    char *path = NULL;
    uint8_t rom[ROM_SIZE] = { 0x55, 0xaa };
    GError *err = NULL;
    int fd = g_file_open_tmp("ati-r300-rom-XXXXXX", &path, &err);

    g_assert_no_error(err);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, rom, sizeof(rom)), ==, sizeof(rom));
    close(fd);
    return path;
}

static QTestState *start_with(const char *qemu, const char *extra,
                              const char *romfile)
{
    QTestState *qts = qtest_initf("-M none -cpu R10000 -S "
        "-d unimp,guest_errors %s "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ati-r300,bus=pic-head-0.0,addr=%d%s%s%s%s",
        qemu, SLOT, extra ? "," : "", extra ?: "",
        romfile ? ",romfile=" : "", romfile ?: "");

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/pic", 0, BASE);
    return qts;
}

static QTestState *start(const char *extra, const char *romfile)
{
    return start_with("", extra, romfile);
}

static uint32_t cfg_read(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, CFG(SLOT) + off);
}

static void cfg_write(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, CFG(SLOT) + off, v);
}

/* Decode the card: BAR 0 and 2 in memory space, command bits on. */
static void enable(QTestState *qts)
{
    cfg_write(qts, PCI_BASE_ADDRESS_0, BAR0_PCI);
    cfg_write(qts, PCI_BASE_ADDRESS_2, BAR2_PCI);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
}

static uint32_t reg_read(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, PCI_MEMORY(BAR2_PCI + off));
}

static void reg_write(QTestState *qts, unsigned off, uint32_t v)
{
    qtest_writel(qts, PCI_MEMORY(BAR2_PCI + off), v);
}

static void test_identity(void)
{
    QTestState *qts = start(NULL, NULL);

    /* FireGL X1 is 1002:4e47, class 0x0300 (the page's identity table). */
    g_assert_cmphex(cfg_read(qts, PCI_VENDOR_ID), ==, 0x4e471002);
    g_assert_cmphex(cfg_read(qts, PCI_CLASS_REVISION) >> 8, ==, 0x030000);
    g_assert_cmphex((cfg_read(qts, PCI_INTERRUPT_LINE) >> 8) & 0xff, ==, 1);
    qtest_quit(qts);

    qts = start("product=x2", NULL);
    g_assert_cmphex(cfg_read(qts, PCI_VENDOR_ID), ==, 0x4e4b1002);
    qtest_quit(qts);
}

static void test_bar_sizes(void)
{
    QTestState *qts = start(NULL, NULL);

    /*
     * BAR 0: 128 MiB of prefetchable memory; BAR 1: 256 bytes of I/O;
     * BAR 2: 64 KiB.
     */
    cfg_write(qts, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_0), ==, 0xf8000008);
    cfg_write(qts, PCI_BASE_ADDRESS_1, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_1), ==, 0xffffff01);
    cfg_write(qts, PCI_BASE_ADDRESS_2, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_2), ==, 0xffff0000);
    qtest_quit(qts);

    /* The X2's frame buffer is 256 MiB; vram-mib overrides either. */
    qts = start("product=x2", NULL);
    cfg_write(qts, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_0), ==, 0xf0000008);
    qtest_quit(qts);
    qts = start("vram-mib=16", NULL);
    cfg_write(qts, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_0), ==, 0xff000008);
    qtest_quit(qts);
}

static void test_register_window(void)
{
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    /* CP_ME_CNTL resets to 0x40000000 (R3xx guide). */
    g_assert_cmphex(reg_read(qts, R_CP_ME_CNTL), ==, 0x40000000);
    /* A scratch register stores what is written. */
    reg_write(qts, R_SCRATCH_REG0, 0x12345678);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0x12345678);
    reg_write(qts, R_RB3D_CMASK, 0xf);
    g_assert_cmphex(reg_read(qts, R_RB3D_CMASK), ==, 0xf);
    /* An offset the definitions do not name reads zero. */
    g_assert_cmphex(reg_read(qts, 0xfffc), ==, 0);
    qtest_quit(qts);
}

static void test_io_ports(void)
{
    QTestState *qts = start(NULL, NULL);
    uint64_t io = SHORT_WINDOW(0);

    enable(qts);
    /* BAR 1 in I/O space, reached through the first short window. */
    cfg_write(qts, PCI_BASE_ADDRESS_1, (IO_PCI << 20) | 1);
    cfg_write(qts, PCI_COMMAND,
              PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), IO_PCI);
    /* The index port selects a register and the data port reaches it. */
    qtest_writel(qts, io + 0, R_SCRATCH_REG0 + 4);
    qtest_writel(qts, io + 4, 0xdeadbeef);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0 + 4), ==, 0xdeadbeef);
    g_assert_cmphex(qtest_readl(qts, io + 0), ==, R_SCRATCH_REG0 + 4);
    g_assert_cmphex(qtest_readl(qts, io + 4), ==, 0xdeadbeef);
    qtest_quit(qts);
}

static void test_frame_buffer(void)
{
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 0x1000), 0xcafef00d);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 0x7fffffc), 0x0badc0de);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x1000)), ==,
                    0xcafef00d);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x7fffffc)), ==,
                    0x0badc0de);
    qtest_quit(qts);
}

static void test_interrupt(void)
{
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) & PCI_STATUS_INTX, ==, 0);
    reg_write(qts, R_GEN_INT_CNTL, INT_SW);
    /* The software interrupt: bit 26 fires, bit 25 shows (Linux r300_reg.h). */
    reg_write(qts, R_GEN_INT_STATUS, INT_SW_FIRE);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(reg_read(qts, R_GEN_INT_STATUS) & INT_SW, ==, INT_SW);
    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) & PCI_STATUS_INTX, ==,
                    PCI_STATUS_INTX);
    /* Masking the source drops the line; the status bit stays. */
    reg_write(qts, R_GEN_INT_CNTL, 0);
    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) & PCI_STATUS_INTX, ==, 0);
    g_assert_cmphex(reg_read(qts, R_GEN_INT_STATUS) & INT_SW, ==, INT_SW);
    reg_write(qts, R_GEN_INT_CNTL, INT_SW);
    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) & PCI_STATUS_INTX, ==,
                    PCI_STATUS_INTX);
    /* Write one to clear. */
    reg_write(qts, R_GEN_INT_STATUS, INT_SW);
    g_assert_cmphex(reg_read(qts, R_GEN_INT_STATUS) & INT_SW, ==, 0);
    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) & PCI_STATUS_INTX, ==, 0);
    qtest_quit(qts);
}

static void test_rom(void)
{
    char *rom = rom_file();
    QTestState *qts = start(NULL, rom);

    /* The ROM BAR's size is the next power of two over the file. */
    cfg_write(qts, PCI_ROM_ADDRESS, 0xfffff800);
    g_assert_cmphex(cfg_read(qts, PCI_ROM_ADDRESS), ==, 0xffff0000);
    cfg_write(qts, PCI_ROM_ADDRESS, ROM_PCI | PCI_ROM_ADDRESS_ENABLE);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY);
    g_assert_cmphex(qtest_readb(qts, PCI_MEMORY(ROM_PCI)), ==, 0x55);
    g_assert_cmphex(qtest_readb(qts, PCI_MEMORY(ROM_PCI + 1)), ==, 0xaa);
    qtest_quit(qts);
    unlink(rom);
    g_free(rom);
}

static void test_reset(void)
{
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    reg_write(qts, R_SCRATCH_REG0, 0x12345678);
    reg_write(qts, R_RB3D_CMASK, 0xf);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    qtest_clock_step(qts, 1000000);
    /* Reset returns the configuration space too: decode again. */
    enable(qts);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0);
    g_assert_cmphex(reg_read(qts, R_RB3D_CMASK), ==, 0);
    g_assert_cmphex(reg_read(qts, R_CP_ME_CNTL), ==, 0x40000000);
    qtest_quit(qts);
}

/*
 * The card fetches its ring through the PIC's direct DMA window. IRIX writes
 * Device bit 19 clear (word values): the PIC reverses each 32-bit word on the
 * way, so the big-endian dwords the CPU stored arrive as the little-endian
 * dwords the card reads. With the bit set the bytes pass unchanged and the
 * same ring is garbage.
 */
static uint32_t ring_scratch(uint64_t device_bits)
{
    QTestState *qts = start(NULL, NULL);
    uint32_t v;

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    qtest_writeq(qts, HEAD(0) + 0x80, 0);           /* direct map: widget 0 */
    qtest_writeq(qts, DEVICE_REG(SLOT), device_bits);
    /* One type-0 packet: SCRATCH_REG0 = 0xcafe0001, then a filler. */
    qtest_writel(qts, TARGET + 0x1000, R_SCRATCH_REG0 >> 2);
    qtest_writel(qts, TARGET + 0x1004, 0xcafe0001);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002000);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);        /* bus-master mode */
    reg_write(qts, R_CP_RB_WPTR, 2);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    v = reg_read(qts, R_SCRATCH_REG0);
    if (!device_bits) {
        /* The read pointer is written back, as the card's own dword. */
        g_assert_cmphex(qtest_readl(qts, TARGET + 0x2000), ==, 2);
    }
    qtest_quit(qts);
    return v;
}

static void test_ring_dma_swap(void)
{
    g_assert_cmphex(ring_scratch(0), ==, 0xcafe0001);
    g_assert_cmphex(ring_scratch(DMA_BIT19), !=, 0xcafe0001);
}

static void test_secondary(void)
{
    QTestState *qts = qtest_initf("-M none -cpu R10000 -S "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ati-r300,bus=pic-head-0.0,addr=1.0,multifunction=on "
        "-device ati-r300-secondary,bus=pic-head-0.0,addr=1.1");

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/pic", 0, BASE);
    /* Function 1 is 1002:4e67, class 0x0380 (display, other), INTA. */
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x100 + PCI_VENDOR_ID), ==,
                    0x4e671002);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x100 + PCI_CLASS_REVISION) >> 8,
                    ==, 0x038000);
    g_assert_cmphex((qtest_readl(qts, CFG(1) + 0x100 + PCI_INTERRUPT_LINE) >> 8)
                    & 0xff, ==, 1);
    qtest_quit(qts);
}

/*
 * More queued packets than one pull takes (4096): the pump's bottom half has
 * to run the rest, which no register write does for itself.
 */
static void test_run_loop(void)
{
    enum { PACKETS = 4100 };
    QTestState *qts = start(NULL, NULL);
    uint32_t *ring = g_new(uint32_t, 2 * PACKETS);

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    qtest_writeq(qts, HEAD(0) + 0x80, 0);
    for (unsigned i = 0; i < PACKETS; i++) {
        /* Each packet writes SCRATCH_REG0; the bridge swaps each word. */
        ring[2 * i] = cpu_to_be32(R_SCRATCH_REG0 >> 2);
        ring[2 * i + 1] = cpu_to_be32(0x1000 + i);
    }
    qtest_memwrite(qts, TARGET + 0x1000, ring, 8 * PACKETS);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 13 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x8000f000);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);
    reg_write(qts, R_CP_RB_WPTR, 2 * PACKETS);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0x1000 + PACKETS - 1);
    qtest_quit(qts);
    g_free(ring);
}

/* Head 0 shows what the CRTC registers point at in the frame buffer. */
static uint32_t head_pixel(QTestState *qts, const char *id, unsigned head)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-screen-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "screen.ppm", NULL);
    g_autofree char *header = g_strdup_printf("P6\n64 32\n255\n");
    g_autofree char *data = NULL;
    gsize size;
    const uint8_t *p;
    uint32_t rgb;

    qtest_qmp_assert_success(qts, "{'execute': 'screendump', 'arguments': "
        "{'filename': %s, 'device': %s, 'head': %u}}", path, id, head);
    g_assert_true(g_file_get_contents(path, &data, &size, NULL));
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    p = (const uint8_t *)data + strlen(header);
    rgb = p[0] << 16 | p[1] << 8 | p[2];
    g_unlink(path);
    g_rmdir(dir);
    return rgb;
}

static void set_mode(QTestState *qts, unsigned head)
{
    /* CRTC_GEN_CNTL (enable, ARGB8888), H and V total/disp, pitch, offset. */
    static const unsigned base[2][2] = { { 0x50, 0x200 }, { 0x3f8, 0x300 } };
    unsigned gen = base[head][0], crtc = base[head][1];

    reg_write(qts, gen, 1u << 25 | 6u << 8);
    reg_write(qts, crtc, (64 / 8 - 1) << 16);
    reg_write(qts, crtc + 0x8, (32 - 1) << 16);
    reg_write(qts, crtc + 0x24, 0);
    reg_write(qts, crtc + 0x2c, 64 / 8);
    reg_write(qts, crtc + 0x28, 0);
}

static void test_consoles(void)
{
    QTestState *qts = start("id=gpu", NULL);

    enable(qts);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00123456);
    /* Head 1 reads the same frame buffer from its own CRTC. */
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 64 * 4), 0x00abcdef);
    set_mode(qts, 0);
    set_mode(qts, 1);
    reg_write(qts, 0x324, 64 * 4);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(head_pixel(qts, "gpu", 0), ==, 0x123456);
    g_assert_cmphex(head_pixel(qts, "gpu", 1), ==, 0xabcdef);
    qtest_quit(qts);
}

/* A migrated card keeps its registers, its frame buffer and its decode. */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-migrate-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("", NULL);
    QTestState *to = start_with("-incoming defer", "", NULL);

    enable(from);
    reg_write(from, R_SCRATCH_REG0, 0x12345678);
    reg_write(from, R_RB3D_CMASK, 0xf);
    qtest_writel(from, PCI_MEMORY(BAR0_PCI + 0x1000), 0xcafef00d);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(cfg_read(to, PCI_BASE_ADDRESS_2), ==, BAR2_PCI);
    g_assert_cmphex(reg_read(to, R_SCRATCH_REG0), ==, 0x12345678);
    g_assert_cmphex(reg_read(to, R_RB3D_CMASK), ==, 0xf);
    g_assert_cmphex(qtest_readl(to, PCI_MEMORY(BAR0_PCI + 0x1000)), ==,
                    0xcafef00d);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ati-r300/identity", test_identity);
    qtest_add_func("ati-r300/bar-sizes", test_bar_sizes);
    qtest_add_func("ati-r300/register-window", test_register_window);
    qtest_add_func("ati-r300/io-ports", test_io_ports);
    qtest_add_func("ati-r300/frame-buffer", test_frame_buffer);
    qtest_add_func("ati-r300/interrupt", test_interrupt);
    qtest_add_func("ati-r300/rom", test_rom);
    qtest_add_func("ati-r300/reset", test_reset);
    qtest_add_func("ati-r300/ring-dma-swap", test_ring_dma_swap);
    qtest_add_func("ati-r300/secondary-function", test_secondary);
    qtest_add_func("ati-r300/run-loop", test_run_loop);
    qtest_add_func("ati-r300/consoles", test_consoles);
    qtest_add_func("ati-r300/migration", test_migration);
    return g_test_run();
}
