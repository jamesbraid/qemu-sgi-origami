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
#define R_DAC_CNTL       0x58
#define R_PALETTE_INDEX  0xb0
#define R_PALETTE_DATA   0xb4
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
    /* MC_STATUS reads idle, the bits the option ROM and drivers poll for. */
    g_assert_cmphex(reg_read(qts, 0x150), ==, 0x1f);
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

/* A head shows what its CRTC registers point at in the frame buffer. */
static uint32_t mode_pixel(QTestState *qts, const char *id, unsigned head,
                           unsigned w, unsigned h)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-screen-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "screen.ppm", NULL);
    g_autofree char *header = g_strdup_printf("P6\n%u %u\n255\n", w, h);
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

static uint32_t head_pixel(QTestState *qts, const char *id, unsigned head)
{
    return mode_pixel(qts, id, head, 64, 32);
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

/* The legacy VGA ports answer only while I/O is enabled; no VBE ports. */
static void test_vga_decode(void)
{
    QTestState *qts = start("id=gpu", NULL);
    uint64_t io = SHORT_WINDOW(0);
    uint8_t reset;

    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_IO);
    reset = qtest_readb(qts, io + 0x3c4);
    g_assert_cmphex(reset, !=, 0x03);
    cfg_write(qts, PCI_COMMAND, 0);
    qtest_writeb(qts, io + 0x3c4, 0x03);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_IO);
    g_assert_cmphex(qtest_readb(qts, io + 0x3c4), ==, reset);
    qtest_writeb(qts, io + 0x3c4, 0x03);
    g_assert_cmphex(qtest_readb(qts, io + 0x3c4), ==, 0x03);
    qtest_writew(qts, io + 0x1ce, 0);
    g_assert_cmphex(qtest_readw(qts, io + 0x1d0), !=, 0xb0c5);
    cfg_write(qts, PCI_COMMAND, 0);
    g_assert_cmphex(qtest_readb(qts, io + 0x3c4), !=, 0x03);
    qtest_quit(qts);
}

/* Pin the device's vmstate version; cargo pins the engine blob's. */
static void test_migration_version(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-vmsd-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "vmstate.json", NULL);
    g_autofree char *bin = g_strdup(qtest_qemu_binary(NULL));
    g_autofree char *json = NULL;
    char *argv[] = { bin, (char *)"-machine", (char *)"none",
                     (char *)"-dump-vmstate", path, NULL };
    const char *at;

    g_assert_true(g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL,
                               NULL, NULL));
    g_assert_true(g_file_get_contents(path, &json, NULL, NULL));
    at = strstr(json, "\"ati-r300\": {");
    g_assert_nonnull(at);
    at = strstr(at, "\"version_id\": ");
    g_assert_nonnull(at);
    g_assert_cmpint(g_ascii_strtoll(at + strlen("\"version_id\": "), NULL, 10),
                    ==, 2);
    g_unlink(path);
    g_rmdir(dir);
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


/* DAC_8BIT_EN: 8-bit VGA palette entries, else 6-bit shifted left by 2. */
static void test_vga_palette_width(void)
{
    QTestState *qts = start("id=gpu", NULL);
    uint64_t io = SHORT_WINDOW(0);

    enable(qts);
    set_mode(qts, 0);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    cfg_write(qts, PCI_COMMAND,
              PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
    qtest_writeb(qts, io + 0x3c8, 255);
    qtest_writeb(qts, io + 0x3c9, 0x12);
    qtest_writeb(qts, io + 0x3c9, 0x34);
    qtest_writeb(qts, io + 0x3c9, 0x56);
    reg_write(qts, R_DAC_CNTL, 1u << 13);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    head_pixel(qts, "gpu", 0);
    g_assert_cmphex(reg_read(qts, R_PALETTE_DATA), ==, 0x48d058);
    reg_write(qts, R_DAC_CNTL, 1u << 13 | 1u << 8);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    head_pixel(qts, "gpu", 0);
    g_assert_cmphex(reg_read(qts, R_PALETTE_DATA), ==, 0x123456);
    qtest_quit(qts);
}

/* A chip palette the guest loaded survives migration and the next refresh. */
static void test_migration_keeps_the_chip_palette(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-palette-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from = start("id=gpu", NULL);
    QTestState *to = start_with("-incoming defer", "id=gpu", NULL);

    enable(from);
    set_mode(from, 0);
    reg_write(from, R_DAC_CNTL, 1u << 13);
    /* The first refresh copies the VGA palette in; the index stays put. */
    reg_write(from, R_PALETTE_INDEX, 7);
    qtest_clock_step(from, 100 * 1000 * 1000);
    head_pixel(from, "gpu", 0);
    g_assert_cmphex(reg_read(from, R_PALETTE_INDEX), ==, 7);
    reg_write(from, R_PALETTE_INDEX, 0);
    reg_write(from, R_PALETTE_DATA, 0x123456);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_clock_step(to, 100 * 1000 * 1000);
    head_pixel(to, "gpu", 0);
    g_assert_cmphex(reg_read(to, R_PALETTE_DATA), ==, 0x123456);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* The ROM's init and mode 0x107, replayed from the notes (6.5.22 tables). */
#define ROM_P           0x400u          /* where the IP35 PROM puts BAR 1 */

typedef struct RegOp {
    uint16_t reg;
    uint8_t kind;               /* OP_* */
    uint32_t v0, v1;            /* the value, or the AND and the OR */
} RegOp;

typedef struct PllOp {
    uint8_t index;
    uint8_t kind;
    uint8_t lane;
    uint32_t v0, v1;            /* the value, or the AND and the OR */
} PllOp;

enum { OP_W, OP_WD, OP_RM, OP_RMD, OP_WAIT, OP_PLL_W, OP_PLL_L };
#define WR(r, v)        { r, OP_W, v, 0 }
#define WRD(r, v)       { r, OP_WD, v, 0 }
#define RM(r, a, o)     { r, OP_RM, a, o }
#define RMD(r, a, o)    { r, OP_RMD, a, o }
#define WAIT            { 0, OP_WAIT }
#define PW(i, v)        { i, OP_PLL_W, 0, v, 0 }
#define PL(i, l, a, o)  { i, OP_PLL_L, l, a, o }

static const RegOp asic_init_1[] = {
    WRD(0x30, 0x5133a2a0),
    RMD(0x30, 0xffffffef, 0x0),
    WR(0xec, 0x444f),
    WRD(0x50, 0x4000000),
    RMD(0x50, 0xffffffff, 0x0),
    WRD(0x58, 0xff000002),
    WR(0x280, 0x0),
    WRD(0x7c, 0x0),
    WR(0x888, 0x0),
    RMD(0x58, 0xffffffff, 0x0),
    RM(0x168, 0x7fffffff, 0x0),
    RM(0x188, 0xffffffff, 0x923def),
    WR(0x178, 0x7020),
    WR(0x17c, 0xcb30cb3),
    WR(0x1f8, 0x124),
    WR(0x1fc, 0xcb30cb3),
    WR(0x1f8, 0x118),
    WR(0x1fc, 0x4f460d6),
    WR(0x1f8, 0x119),
    WR(0x1fc, 0x9999aaaa),
    WR(0x1f8, 0x11b),
    WR(0x1fc, 0x9999aaaa),
    WR(0x1f8, 0x11d),
    WR(0x1fc, 0x9999aaaa),
    WR(0x1f8, 0x11f),
    WR(0x1fc, 0x9999aaaa),
    WR(0x1f8, 0x121),
    WR(0x1fc, 0x9249),
    WR(0x1f8, 0x11a),
    WR(0x1fc, 0x141557ff),
    WR(0x1f8, 0x11c),
    WR(0x1fc, 0x141557ff),
    WR(0x1f8, 0x11e),
    WR(0x1fc, 0x141557ff),
    WR(0x1f8, 0x120),
    WR(0x1fc, 0x141557ff),
    WR(0x1f8, 0x126),
    WR(0x1fc, 0x40001303),
    WR(0x1f8, 0x12f),
    WR(0x1fc, 0x6db6db),
    WR(0x1f8, 0x0),
    RM(0xd00, 0xffffff, 0x5b000000),
    RM(0x1c0, 0xffffff, 0x6000000),
    WR(0xaa0, 0x60012375),
    WR(0x118, 0x8bbbb),
    RM(0x1c0, 0xffffff, 0x6000000),
};

static const RegOp asic_init_2[] = {
    WR(0x140, 0x2a),
    WR(0x184, 0x1e3c78f),
    WR(0x1f8, 0x122),
    WR(0x1fc, 0x554f),
    WR(0x14c, 0x27ff2000),
    WR(0x148, 0x1fff0000),
    WR(0x180, 0x3000000),
    WR(0x154, 0x20000000),
    WR(0x18c, 0x2f302f30),
    WR(0x1f8, 0x123),
    WR(0x1fc, 0x2f302f30),
    WR(0x144, 0x1a292b13),
    WR(0x188, 0x923def),
    RM(0x188, 0xfffeffff, 0x0),
    WR(0x158, 0x31420042),
    WR(0x910, 0x4),
    WR(0x3e8, 0xf4474),
    RM(0x10, 0xfffffffb, 0x4),
    RM(0xd64, 0xfffffbff, 0x0),
    WR(0x2a4, 0x10000040),
    WR(0x2a8, 0xb01d7),
    RM(0xd64, 0xffffffff, 0xa),
    RM(0x800, 0xffffffff, 0x40000000),
    RM(0xd10, 0xefffffff, 0x10000000),
    RM(0x4dc, 0xfffffeff, 0x100),
    RM(0x88c, 0xff00ffff, 0x780000),
    RM(0xd04, 0xfffff0f0, 0x808),
    WR(0x2f0, 0x20204f4f),
    WR(0x3f0, 0x20204f4f),
    RM(0x1a0, 0xffffffff, 0x1),
    RM(0x198, 0xffffffff, 0x1),
    RM(0x19c, 0xffffffff, 0x1),
};

static const RegOp mem_trim[] = {
    WR(0x1f8, 0x11a),
    WR(0x1fc, 0x151557ff),
    WR(0x1f8, 0x11c),
    WR(0x1fc, 0x151557ff),
    WR(0x1f8, 0x11e),
    WR(0x1fc, 0x151557ff),
    WR(0x1f8, 0x120),
    WR(0x1fc, 0x151557ff),
    WAIT,
    WR(0x1f8, 0x11a),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x11c),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x11e),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x120),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x11a),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x11c),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x11e),
    RM(0x1fc, 0xfcffffff, 0x0),
    WR(0x1f8, 0x120),
    RM(0x1fc, 0xfcffffff, 0x0),
};

static const PllOp pll_init[] = {
    PW(0x1, 0x8004),
    PW(0xd, 0x0),
    PW(0x35, 0x707),
    PW(0x12, 0xaa3f0000),
    PW(0x8, 0x0),
    PW(0x2d, 0x2040000),
    PW(0x1f, 0x3000),
    WAIT,
    PW(0x3, 0xc),
    PW(0xa, 0x1302904),
    PW(0x24, 0x1),
    PW(0x25, 0x0),
    PW(0xe, 0x4007c03),
    PW(0xc, 0x400bc33),
    PW(0x2, 0xa403),
    PW(0x10, 0xff),
    WAIT,
    PL(0xe, 0, 0xfd, 0x0),
    WAIT,
    WAIT,
    PL(0xe, 0, 0xfe, 0x0),
    WAIT,
    PW(0x12, 0xaa3f1212),
    WAIT,
    PL(0x10, 0, 0xfe, 0x0),
    WAIT,
    PL(0x10, 0, 0xfd, 0x0),
    WAIT,
    PL(0x10, 0, 0xfb, 0x0),
    WAIT,
    PL(0x10, 0, 0xf7, 0x0),
    WAIT,
    PL(0x10, 0, 0xef, 0x0),
    WAIT,
    PL(0x10, 0, 0xdf, 0x0),
    WAIT,
    PL(0x10, 0, 0xbf, 0x0),
    WAIT,
    PL(0x10, 0, 0x7f, 0x0),
    WAIT,
    WAIT,
    PL(0xc, 0, 0xfe, 0x0),
    WAIT,
    WAIT,
    PL(0xc, 0, 0xfd, 0x0),
    WAIT,
    PW(0x15, 0xe1000007),
    PW(0xd, 0x2),
    WAIT,
    PL(0x8, 0, 0x3c, 0x0),
    PL(0x2, 0, 0xff, 0x3),
    PW(0x4, 0x3005a),
    PW(0x5, 0x30065),
    PW(0x6, 0x30065),
    PW(0x7, 0x30065),
    PL(0x2, 0, 0xfd, 0x0),
    WAIT,
    WAIT,
    PL(0x2, 0, 0xfe, 0x0),
    WAIT,
    PL(0x8, 0, 0x3c, 0x3),
    WAIT,
    PL(0x2d, 2, 0xff, 0x4),
    PL(0x1, 0, 0xcf, 0x10),
};

static const PllOp pll_dynamic[] = {
    PW(0x14, 0xa0001100),
    PL(0x1, 1, 0xff, 0x80),
    PL(0x35, 1, 0xfc, 0x2),
    PL(0x35, 1, 0xff, 0x4),
    WAIT,
    PW(0x2d, 0xefc80),
    PW(0x8, 0x3),
    PL(0x1f, 0, 0xff, 0x1),
    WAIT,
};


/* Reach a register through the I/O BAR: directly below 0x100, else indexed. */
static uint32_t io_get(QTestState *qts, uint64_t io, unsigned reg, bool direct)
{
    if (direct && reg < 0x100) {
        return qtest_readl(qts, io + ROM_P + reg);
    }
    qtest_writel(qts, io + ROM_P, reg);
    return qtest_readl(qts, io + ROM_P + 4);
}

static void io_put(QTestState *qts, uint64_t io, unsigned reg, bool direct,
                   uint32_t v)
{
    if (direct && reg < 0x100) {
        qtest_writel(qts, io + ROM_P + reg, v);
        return;
    }
    qtest_writel(qts, io + ROM_P, reg);
    qtest_writel(qts, io + ROM_P + 4, v);
}

static void run_script(QTestState *qts, uint64_t io, const RegOp *ops,
                       size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const RegOp *op = &ops[i];
        bool direct = op->kind == OP_WD || op->kind == OP_RMD;

        switch (op->kind) {
        case OP_W:
        case OP_WD:
            io_put(qts, io, op->reg, direct, op->v0);
            break;
        case OP_RM:
        case OP_RMD:
            io_put(qts, io, op->reg, direct,
                   (io_get(qts, io, op->reg, direct) & op->v0) | op->v1);
            break;
        default:
            break;
        }
    }
}

/* The PLL goes through the index at P+8 (bit 7 enables a write) and P+0xc. */
static void run_pll(QTestState *qts, uint64_t io, const PllOp *ops, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const PllOp *op = &ops[i];
        uint8_t b;

        switch (op->kind) {
        case OP_PLL_W:
            qtest_writeb(qts, io + ROM_P + 8, op->index | 0x80);
            qtest_writel(qts, io + ROM_P + 0xc, op->v0);
            break;
        case OP_PLL_L:
            qtest_writeb(qts, io + ROM_P + 8, op->index);
            b = qtest_readb(qts, io + ROM_P + 0xc + op->lane);
            qtest_writeb(qts, io + ROM_P + 8, op->index | 0x80);
            qtest_writeb(qts, io + ROM_P + 0xc + op->lane,
                         (b & op->v0) | op->v1);
            break;
        default:
            break;
        }
    }
}

static uint32_t pll_get(QTestState *qts, uint64_t io, unsigned index)
{
    qtest_writeb(qts, io + ROM_P + 8, index);
    return qtest_readl(qts, io + ROM_P + 0xc);
}

/* A byte lane of a register below 0x100, in the direct window. */
static void lane_put(QTestState *qts, uint64_t io, unsigned reg, unsigned lane,
                     uint8_t v)
{
    qtest_writeb(qts, io + ROM_P + reg + lane, v);
}

static void vga_out(QTestState *qts, uint64_t io, unsigned port, uint8_t v)
{
    qtest_writeb(qts, io + port, v);
}

/* A VGA register behind an index port: sequencer, CRTC, graphics controller. */
static void vga_idx(QTestState *qts, uint64_t io, unsigned port, unsigned i,
                    uint8_t v)
{
    vga_out(qts, io, port, i);
    vga_out(qts, io, port + 1, v);
}

/* Text mode 3 (init step 7); the two controllers take the standard values. */
static void text_mode_3(QTestState *qts, uint64_t io)
{
    static const uint8_t crtc[] = {
        0x5f, 0x4f, 0x50, 0x82, 0x55, 0x81, 0xbf, 0x1f, 0x00, 0x4f, 0x0d,
        0x0e, 0x00, 0x00, 0x00, 0x00, 0x9c, 0x8e, 0x8f, 0x28, 0x1f, 0x96,
        0xb9, 0xa3, 0xff,
    };
    static const uint8_t gc[] = { 0, 0, 0, 0, 0, 0x10, 0x0e, 0, 0xff };

    vga_idx(qts, io, 0x3c4, 0, 1);
    vga_idx(qts, io, 0x3c4, 1, 0);
    vga_idx(qts, io, 0x3c4, 2, 3);
    vga_idx(qts, io, 0x3c4, 3, 0);
    vga_idx(qts, io, 0x3c4, 4, 2);
    vga_out(qts, io, 0x3c2, 0x67);
    vga_idx(qts, io, 0x3c4, 0, 3);
    vga_idx(qts, io, 0x3d4, 0x11, 0x30);
    for (unsigned i = 0; i < ARRAY_SIZE(crtc); i++) {
        vga_idx(qts, io, 0x3d4, i, crtc[i]);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(gc); i++) {
        vga_idx(qts, io, 0x3ce, i, gc[i]);
    }
    for (unsigned i = 0; i < 0x15; i++) {
        qtest_readb(qts, io + 0x3da);
        vga_out(qts, io, 0x3c0, i);
        vga_out(qts, io, 0x3c0, i < 16 ? i : 0);
    }
    qtest_readb(qts, io + 0x3da);
    vga_out(qts, io, 0x3c0, 0x20);
}

/* The VGA-port DAC palette, then the chip's own (entry 4: 0x2a, 0xa8). */
static void palette_entry(unsigned i, unsigned rgb[3])
{
    rgb[0] = i & 4 ? 0x2a : 0;
    rgb[1] = i & 2 ? 0x2a : 0;
    rgb[2] = i & 1 ? 0x2a : 0;
    if (i >= 16) {
        rgb[0] = rgb[1] = rgb[2] = i & 0x3f;
    }
}

static void load_palettes(QTestState *qts, uint64_t io)
{
    vga_out(qts, io, 0x3c6, 0xff);
    for (unsigned i = 0; i < 256; i++) {
        unsigned rgb[3];

        palette_entry(i, rgb);
        vga_out(qts, io, 0x3c8, i);
        for (unsigned c = 0; c < 3; c++) {
            vga_out(qts, io, 0x3c9, rgb[c]);
        }
    }
    qtest_writel(qts, io + ROM_P + 0xb0, 0);
    for (unsigned i = 0; i < 256; i++) {
        unsigned rgb[3];

        palette_entry(i, rgb);
        qtest_writel(qts, io + ROM_P + 0xb4,
                     (rgb[0] << 16 | rgb[1] << 8 | rgb[2]) << 2);
    }
}

static const PllOp pll_vga_mode[] = {
    PL(0x8, 0, 0x00, 0x00), PL(0x2, 0, 0x00, 0x01),
    PL(0x2, 1, 0x00, 0xbc), PW(0x7, 0x7078086),
    PL(0x4, 2, 0x00, 0x43), PW(0x3, 0x30800c),
    PL(0x2, 0, 0x00, 0x00), PL(0x8, 0, 0x00, 0x03),
};

static const PllOp pll_chip_mode[] = {
    PL(0x8, 0, 0x00, 0x00), PL(0x2, 0, 0x00, 0x01),
    PL(0x2, 1, 0x00, 0xbc), PW(0x7, 0x7048018),
    PL(0x4, 2, 0x00, 0x43), PW(0x3, 0x88002),
    PL(0x2, 0, 0x00, 0x00), PL(0x8, 0, 0x00, 0x03),
    PL(0x8, 1, 0x00, 0x00),
};

/* VBE 4f02, mode 0x107, as the notes list it (init step 6 of the service). */
static void vbe_set_mode_107(QTestState *qts, uint64_t io)
{
    static const struct { uint16_t reg; uint32_t v; } timing[] = {
        { 0x200, 0x9f00d2 }, { 0x250, 0x9f00d2 }, { 0x204, 0xe0528 },
        { 0x2c4, 0xe0528 }, { 0x208, 0x3ff042a }, { 0x254, 0x3ff042a },
        { 0x20c, 0x30400 }, { 0x2c8, 0x30400 }, { 0x234, 0 }, { 0x238, 0 },
        { 0x230, 0 }, { 0x224, 0 }, { 0x22c, 0xa0 }, { 0x280, 0 },
    };

    lane_put(qts, io, 0x58, 3, 0xff);
    lane_put(qts, io, 0x58, 1, 0);
    lane_put(qts, io, 0x54, 3, 0);
    io_put(qts, io, 0x228, false, 0);
    io_put(qts, io, 0xb00, false, 0x100);
    run_pll(qts, io, pll_vga_mode, ARRAY_SIZE(pll_vga_mode));
    io_put(qts, io, 0x2a8, false, 0xb01d7);
    io_put(qts, io, 0x2a8, false, 0xb01d7);
    io_put(qts, io, 0x2f4, false, 0x3434);
    text_mode_3(qts, io);
    /* The display memory is cleared through the two position registers. */
    for (unsigned w = 0; w <= 0x50; w += 2) {
        qtest_writew(qts, io + ROM_P + 0x38, w);
        qtest_writew(qts, io + ROM_P + 0x3c, w);
    }
    qtest_writew(qts, io + ROM_P + 0x38, 0);
    qtest_writew(qts, io + ROM_P + 0x3c, 0);
    lane_put(qts, io, 0x50, 3, 1);
    run_pll(qts, io, pll_chip_mode, ARRAY_SIZE(pll_chip_mode));
    io_put(qts, io, 0x2a8, false, 0xb01d7);
    io_put(qts, io, 0x2a8, false, 0xb01d7);
    for (unsigned i = 0; i < ARRAY_SIZE(timing); i++) {
        io_put(qts, io, timing[i].reg, false, timing[i].v);
    }
    qtest_writew(qts, io + ROM_P + 0x50, 0x0200);
    lane_put(qts, io, 0x54, 3, 0);
    lane_put(qts, io, 0x54, 1, 0x80);
    lane_put(qts, io, 0x50, 3, 3);
    lane_put(qts, io, 0x58, 3, 0xff);
    lane_put(qts, io, 0x58, 1, 0x20);
    load_palettes(qts, io);
    lane_put(qts, io, 0x10, 0, 0x80);
}

static unsigned count_lines(const char *log, const char *what)
{
    unsigned n = 0;

    for (const char *p = log; (p = strstr(p, what)); p += strlen(what)) {
        n++;
    }
    return n;
}

static void test_rom_init_replay(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-rom-XXXXXX", NULL);
    g_autofree char *logfile = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *args = g_strdup_printf("-D %s", logfile);
    g_autofree char *log = NULL;
    g_autofree char *shot = NULL;
    uint64_t io = SHORT_WINDOW(0);
    QTestState *qts = start_with(args, "id=gpu", NULL);
    uint32_t v;

    enable(qts);
    cfg_write(qts, PCI_BASE_ADDRESS_1, ROM_P | 1);
    cfg_write(qts, PCI_COMMAND,
              PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);

    /* Entry: the code segment, the device's address and its device ID. */
    qtest_writew(qts, io + ROM_P + 0x14, 0xc000);
    qtest_writew(qts, io + ROM_P + 0x16, 0x0800);
    qtest_writew(qts, io + ROM_P + 0x2e, 0x4e47);
    g_assert_cmphex(qtest_readl(qts, io + ROM_P + 0x14), ==, 0x0800c000);
    /* The scratch registers, ASIC init 1 and the VGA set-up. */
    for (unsigned r = 0x20; r <= 0x2c; r += 4) {
        io_put(qts, io, r, false, 0);
    }
    io_put(qts, io, 0x10, false, (io_get(qts, io, 0x10, false) & ~4u) | 4);
    run_script(qts, io, asic_init_1, ARRAY_SIZE(asic_init_1));
    vga_out(qts, io, 0x3c2, 5);
    qtest_readb(qts, io + 0x3da);
    qtest_readb(qts, io + 0x3ba);
    vga_out(qts, io, 0x3c0, 0);
    qtest_writew(qts, io + 0x3c4, 0x2001);
    /* Main set-up: the PLL, ASIC init 2 and the cache flush copy. */
    run_pll(qts, io, pll_init, ARRAY_SIZE(pll_init));
    run_script(qts, io, asic_init_2, ARRAY_SIZE(asic_init_2));
    io_put(qts, io, 0x1710, false, io_get(qts, io, 0x3428, false) | 1u << 17);
    /* The memory-mode sequence: init 4, then the mode registers by lane. */
    run_script(qts, io, mem_trim, ARRAY_SIZE(mem_trim));
    for (unsigned i = 0; i < 5; i++) {
        qtest_writel(qts, io + ROM_P, 0x158);
        qtest_writeb(qts, io + ROM_P + 4, 0x42);
        qtest_writeb(qts, io + ROM_P + 5, 0x10);
        qtest_readb(qts, io + ROM_P + 7);
        qtest_writeb(qts, io + ROM_P + 7, 0x80);
        qtest_readl(qts, io + ROM_P + 4);
        io_get(qts, io, 0x150, false);
    }
    /* Memory size, the second DAC test and the display-combination bytes. */
    lane_put(qts, io, 0x50, 3, 4);
    qtest_writel(qts, io + ROM_P, 0x140);
    qtest_writeb(qts, io + ROM_P + 4, 0x2a);
    qtest_writew(qts, io + ROM_P + 0xfa, 0x1000);
    lane_put(qts, io, 0x50, 3, 2);
    lane_put(qts, io, 0x54, 1, 0x80);
    io_put(qts, io, 0x280, false, 0x1b630 | 0xc0);
    io_put(qts, io, 0x280, false, 0);
    for (unsigned r = 0x198; r <= 0x1a0; r += 4) {
        io_put(qts, io, r, false, io_get(qts, io, r, false) | 1);
    }
    io_put(qts, io, 0x3f8, false, 0xc0);
    io_put(qts, io, 0x88c, false, 0x680200);
    io_put(qts, io, 0x88c, false, 0x680213);
    pll_get(qts, io, 0x14);
    run_pll(qts, io, pll_dynamic, ARRAY_SIZE(pll_dynamic));
    for (unsigned i = 0; i < 5; i++) {
        static const uint8_t flags[] = { 0, 4, 4, 0x10, 0 };

        lane_put(qts, io, 0x18, i, flags[i]);
    }
    io_put(qts, io, 0x1c0, false, 0x06000000);
    text_mode_3(qts, io);

    /* What the init left: values the scripts wrote, read back. */
    g_assert_cmphex(io_get(qts, io, 0x30, true), ==, 0x5133a2a0);
    g_assert_cmphex(io_get(qts, io, 0xaa0, false), ==, 0x60012375);
    g_assert_cmphex(io_get(qts, io, 0xd00, false) >> 24, ==, 0x5b);
    /* Index 0x124 wrote memory-controller register 0x24; a read finds it. */
    for (unsigned index = 0x24; index <= 0x124; index += 0x100) {
        io_put(qts, io, 0x1f8, false, index);
        g_assert_cmphex(io_get(qts, io, 0x1fc, false), ==, 0xcb30cb3);
    }
    g_assert_cmphex(pll_get(qts, io, 0x2d), ==, 0xefc80);
    g_assert_cmphex(pll_get(qts, io, 0x12), ==, 0xaa3f1212);
    /* The legacy aperture: text mode 3 puts the character cells at 0xb8000. */
    qtest_writew(qts, PCI_MEMORY(0xb8000), 0x0741);
    g_assert_cmphex(qtest_readw(qts, PCI_MEMORY(0xb8000)), ==, 0x0741);

    /* VBE 4f02 for mode 0x107, then the PROM draws through BAR 0. */
    vbe_set_mode_107(qts, io);
    /* The DAC palette the mode set loaded reads back through the VGA ports. */
    vga_out(qts, io, 0x3c7, 4);
    for (unsigned c = 0; c < 3; c++) {
        g_assert_cmphex(qtest_readb(qts, io + 0x3c9), ==, c ? 0 : 0x2a);
    }
    qtest_writeb(qts, PCI_MEMORY(BAR0_PCI), 4);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(mode_pixel(qts, "gpu", 0, 1280, 1024), ==, 0xa80000);
    /* With DAC_VGA_ADR_EN set, a colour loaded through the VGA ports shows. */
    vga_out(qts, io, 0x3c8, 4);
    vga_out(qts, io, 0x3c9, 0x3f);
    vga_out(qts, io, 0x3c9, 0x3f);
    vga_out(qts, io, 0x3c9, 0);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(mode_pixel(qts, "gpu", 0, 1280, 1024), ==, 0xfcfc00);
    v = reg_read(qts, 0x22c);
    g_assert_cmphex(v, ==, 0xa0);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    qtest_quit(qts);

    /* Every access was handled: the log holds only the unnamed registers. */
    g_assert_true(g_file_get_contents(logfile, &log, NULL, NULL));
    g_assert_cmpuint(count_lines(log, "no source names"), ==, 11);
    g_unlink(logfile);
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
    qtest_add_func("ati-r300/vga-decode", test_vga_decode);
    qtest_add_func("ati-r300/migration", test_migration);
    qtest_add_func("ati-r300/migration-version", test_migration_version);
    qtest_add_func("ati-r300/vga-palette-width", test_vga_palette_width);
    qtest_add_func("ati-r300/migration-palette",
                   test_migration_keeps_the_chip_palette);
    qtest_add_func("ati-r300/rom-init-replay", test_rom_init_replay);
    return g_test_run();
}
