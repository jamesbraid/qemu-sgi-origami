/*
 * ATI R300 and R350 PCI function (ati-r300) on a plain PC: the card's
 * contract with no SGI machine around it. Configuration space, BAR sizes,
 * the register window, the I/O index and data ports, the frame buffer, the
 * interrupt line, the option ROM, ring DMA, the legacy VGA ports, the heads
 * and migration. The engine's own behaviour is tested in rust/ati-r300; the
 * SGI attach is in ati-r300-test.c.
 *
 * Expected values come from the AMD register guides and Linux's r300_reg.h,
 * not from the device.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "libqos/pci-pc.h"
#include <sys/un.h>
#include <sys/wait.h>
#include "hw/pci/pci_regs.h"
#include "ati-r300-common.h"
#include "sgi-migrate.h"

#define SLOT            4

/* Where the test puts the BARs: the PCI hole, and an I/O range. */
#define BAR0_ADDR       0xe0000000u     /* 128 MiB, aligned to its size */
#define BAR2_ADDR       0xe8000000u
#define ROM_ADDR        0xe9000000u
#define BAR1_PORT       0xc000u
#define RING            0x1000000ULL    /* guest RAM */
#define ROM_SIZE        0x10000

/* The status word's bit 3, seen through the dword that holds the command. */
#define PCI_STATUS_INTX (1u << 19)
#define INT_SW          (1u << 25)
#define INT_SW_FIRE     (1u << 26)

typedef struct Card {
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev;
} Card;

static Card *card_open(QTestState *qts, int devfn)
{
    Card *c = g_new0(Card, 1);

    c->qts = qts;
    c->bus = qpci_new_pc(qts, NULL);
    c->dev = qpci_device_find(c->bus, devfn);
    g_assert_nonnull(c->dev);
    return c;
}

static Card *card_start_with(const char *qemu, const char *extra,
                             const char *romfile)
{
    return card_open(qtest_initf("-machine pc -nodefaults %s "
        "-device ati-r300,addr=%d%s%s%s%s", qemu, SLOT,
        extra ? "," : "", extra ?: "",
        romfile ? ",romfile=" : "", romfile ?: ""), QPCI_DEVFN(SLOT, 0));
}

static Card *card_start(const char *extra, const char *romfile)
{
    return card_start_with("", extra, romfile);
}

static void card_quit(Card *c)
{
    g_free(c->dev);
    qpci_free_pc(c->bus);
    qtest_quit(c->qts);
    g_free(c);
}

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

static uint32_t cfg_read(Card *c, unsigned off)
{
    return qpci_config_readl(c->dev, off);
}

static void cfg_write(Card *c, unsigned off, uint32_t v)
{
    qpci_config_writel(c->dev, off, v);
}

/* Decode the card: BAR 0 and 2 in memory space, command bits on. */
static void enable(Card *c)
{
    cfg_write(c, PCI_BASE_ADDRESS_0, BAR0_ADDR);
    cfg_write(c, PCI_BASE_ADDRESS_2, BAR2_ADDR);
    cfg_write(c, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
}

/* BAR 1 in I/O space too; the legacy VGA ports follow the same bit. */
static void enable_io(Card *c)
{
    enable(c);
    cfg_write(c, PCI_BASE_ADDRESS_1, BAR1_PORT | 1);
    cfg_write(c, PCI_COMMAND,
              PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
}

static uint32_t reg_read(Card *c, unsigned off)
{
    return qtest_readl(c->qts, BAR2_ADDR + off);
}

static void reg_write(Card *c, unsigned off, uint32_t v)
{
    qtest_writel(c->qts, BAR2_ADDR + off, v);
}

static void test_identity(void)
{
    Card *c = card_start(NULL, NULL);

    /* FireGL X1 is 1002:4e47, class 0x0300. */
    g_assert_cmphex(cfg_read(c, PCI_VENDOR_ID), ==, 0x4e471002);
    g_assert_cmphex(cfg_read(c, PCI_CLASS_REVISION) >> 8, ==, 0x030000);
    g_assert_cmphex((cfg_read(c, PCI_INTERRUPT_LINE) >> 8) & 0xff, ==, 1);
    card_quit(c);

    c = card_start("product=x2", NULL);
    g_assert_cmphex(cfg_read(c, PCI_VENDOR_ID), ==, 0x4e4b1002);
    card_quit(c);
}

static void test_bar_sizes(void)
{
    Card *c = card_start(NULL, NULL);

    /*
     * BAR 0: 128 MiB of prefetchable memory; BAR 1: 256 bytes of I/O;
     * BAR 2: 64 KiB.
     */
    cfg_write(c, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(c, PCI_BASE_ADDRESS_0), ==, 0xf8000008);
    cfg_write(c, PCI_BASE_ADDRESS_1, 0xffffffff);
    g_assert_cmphex(cfg_read(c, PCI_BASE_ADDRESS_1), ==, 0xffffff01);
    cfg_write(c, PCI_BASE_ADDRESS_2, 0xffffffff);
    g_assert_cmphex(cfg_read(c, PCI_BASE_ADDRESS_2), ==, 0xffff0000);
    card_quit(c);

    /* The X2's frame buffer is 256 MiB; vram-mib overrides either. */
    c = card_start("product=x2", NULL);
    cfg_write(c, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(c, PCI_BASE_ADDRESS_0), ==, 0xf0000008);
    card_quit(c);
    c = card_start("vram-mib=16", NULL);
    cfg_write(c, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(c, PCI_BASE_ADDRESS_0), ==, 0xff000008);
    card_quit(c);
}

static void test_register_window(void)
{
    Card *c = card_start(NULL, NULL);

    enable(c);
    /* CP_ME_CNTL resets to 0x40000000 (R3xx guide). */
    g_assert_cmphex(reg_read(c, R_CP_ME_CNTL), ==, 0x40000000);
    /* A scratch register stores what is written. */
    reg_write(c, R_SCRATCH_REG0, 0x12345678);
    g_assert_cmphex(reg_read(c, R_SCRATCH_REG0), ==, 0x12345678);
    reg_write(c, R_RB3D_CMASK, 0xf);
    g_assert_cmphex(reg_read(c, R_RB3D_CMASK), ==, 0xf);
    /* An offset the definitions do not name reads zero. */
    g_assert_cmphex(reg_read(c, 0xfffc), ==, 0);
    /* MC_STATUS reads idle, the bits the option ROM and drivers poll for. */
    g_assert_cmphex(reg_read(c, 0x150), ==, 0x1f);
    card_quit(c);
}

static void test_io_ports(void)
{
    Card *c = card_start(NULL, NULL);

    enable_io(c);
    /* The index port selects a register and the data port reaches it. */
    qtest_outl(c->qts, BAR1_PORT + 0, R_SCRATCH_REG0 + 4);
    qtest_outl(c->qts, BAR1_PORT + 4, 0xdeadbeef);
    g_assert_cmphex(reg_read(c, R_SCRATCH_REG0 + 4), ==, 0xdeadbeef);
    g_assert_cmphex(qtest_inl(c->qts, BAR1_PORT + 0), ==, R_SCRATCH_REG0 + 4);
    g_assert_cmphex(qtest_inl(c->qts, BAR1_PORT + 4), ==, 0xdeadbeef);
    card_quit(c);
}

static void test_frame_buffer(void)
{
    Card *c = card_start(NULL, NULL);

    enable(c);
    qtest_writel(c->qts, BAR0_ADDR + 0x1000, 0xcafef00d);
    qtest_writel(c->qts, BAR0_ADDR + 0x7fffffc, 0x0badc0de);
    g_assert_cmphex(qtest_readl(c->qts, BAR0_ADDR + 0x1000), ==, 0xcafef00d);
    g_assert_cmphex(qtest_readl(c->qts, BAR0_ADDR + 0x7fffffc), ==,
                    0x0badc0de);
    card_quit(c);
}

static void test_interrupt(void)
{
    Card *c = card_start(NULL, NULL);

    enable(c);
    g_assert_cmphex(cfg_read(c, PCI_COMMAND) & PCI_STATUS_INTX, ==, 0);
    reg_write(c, R_GEN_INT_CNTL, INT_SW);
    /* The software interrupt: bit 26 fires, bit 25 shows (Linux r300_reg.h). */
    reg_write(c, R_GEN_INT_STATUS, INT_SW_FIRE);
    qtest_clock_step(c->qts, 1000000);
    g_assert_cmphex(reg_read(c, R_GEN_INT_STATUS) & INT_SW, ==, INT_SW);
    g_assert_cmphex(cfg_read(c, PCI_COMMAND) & PCI_STATUS_INTX, ==,
                    PCI_STATUS_INTX);
    /* Masking the source drops the line; the status bit stays. */
    reg_write(c, R_GEN_INT_CNTL, 0);
    g_assert_cmphex(cfg_read(c, PCI_COMMAND) & PCI_STATUS_INTX, ==, 0);
    g_assert_cmphex(reg_read(c, R_GEN_INT_STATUS) & INT_SW, ==, INT_SW);
    reg_write(c, R_GEN_INT_CNTL, INT_SW);
    g_assert_cmphex(cfg_read(c, PCI_COMMAND) & PCI_STATUS_INTX, ==,
                    PCI_STATUS_INTX);
    /* Write one to clear. */
    reg_write(c, R_GEN_INT_STATUS, INT_SW);
    g_assert_cmphex(reg_read(c, R_GEN_INT_STATUS) & INT_SW, ==, 0);
    g_assert_cmphex(cfg_read(c, PCI_COMMAND) & PCI_STATUS_INTX, ==, 0);
    card_quit(c);
}

static void test_rom(void)
{
    char *rom = rom_file();
    Card *c = card_start(NULL, rom);

    /* The ROM BAR's size is the next power of two over the file. */
    cfg_write(c, PCI_ROM_ADDRESS, 0xfffff800);
    g_assert_cmphex(cfg_read(c, PCI_ROM_ADDRESS), ==, 0xffff0000);
    cfg_write(c, PCI_ROM_ADDRESS, ROM_ADDR | PCI_ROM_ADDRESS_ENABLE);
    cfg_write(c, PCI_COMMAND, PCI_COMMAND_MEMORY);
    g_assert_cmphex(qtest_readb(c->qts, ROM_ADDR), ==, 0x55);
    g_assert_cmphex(qtest_readb(c->qts, ROM_ADDR + 1), ==, 0xaa);
    card_quit(c);
    unlink(rom);
    g_free(rom);
}

static void test_reset(void)
{
    Card *c = card_start(NULL, NULL);

    enable(c);
    reg_write(c, R_SCRATCH_REG0, 0x12345678);
    reg_write(c, R_RB3D_CMASK, 0xf);
    qtest_qmp_assert_success(c->qts, "{'execute': 'system_reset'}");
    qtest_clock_step(c->qts, 1000000);
    /* Reset returns the configuration space too: decode again. */
    enable(c);
    g_assert_cmphex(reg_read(c, R_SCRATCH_REG0), ==, 0);
    g_assert_cmphex(reg_read(c, R_RB3D_CMASK), ==, 0);
    g_assert_cmphex(reg_read(c, R_CP_ME_CNTL), ==, 0x40000000);
    card_quit(c);
}

/* SCRATCH_REG0 after one packet that sets it to 0xcafe0001. */
static uint32_t ring_scratch(unsigned buf_swap, bool big_endian_words)
{
    Card *c = card_start(NULL, NULL);
    uint32_t pkt[2] = { R_SCRATCH_REG0 >> 2, 0xcafe0001 };
    uint32_t ring[2], rptr, v;

    for (unsigned i = 0; i < 2; i++) {
        ring[i] = big_endian_words ? cpu_to_be32(pkt[i]) : cpu_to_le32(pkt[i]);
    }
    qtest_memwrite(c->qts, RING, ring, sizeof(ring));
    enable(c);
    reg_write(c, R_CP_RB_BASE, RING);
    reg_write(c, R_CP_RB_CNTL, 7 | 0x3f << 8 | buf_swap << 16);
    reg_write(c, R_CP_RB_RPTR_ADDR, RING + 0x1000);
    reg_write(c, R_CP_CSQ_CNTL, 8u << 28);          /* bus-master mode */
    reg_write(c, R_CP_RB_WPTR, 2);
    qtest_clock_step(c->qts, 10 * 1000 * 1000);
    v = reg_read(c, R_SCRATCH_REG0);
    if (v == 0xcafe0001) {
        /* The read pointer is written back, as the card's own dword. */
        qtest_memread(c->qts, RING + 0x1000, &rptr, sizeof(rptr));
        g_assert_cmphex(le32_to_cpu(rptr), ==, 2);
    }
    card_quit(c);
    return v;
}

static void test_ring_dma(void)
{
    g_assert_cmphex(ring_scratch(0, false), ==, 0xcafe0001);
    g_assert_cmphex(ring_scratch(2, true), ==, 0xcafe0001);
    /* A swap the ring does not need turns the packet into garbage. */
    g_assert_cmphex(ring_scratch(2, false), !=, 0xcafe0001);
    g_assert_cmphex(ring_scratch(0, true), !=, 0xcafe0001);
}

static void test_secondary(void)
{
    QTestState *qts = qtest_init("-machine pc -nodefaults "
        "-device ati-r300,addr=4.0,multifunction=on "
        "-device ati-r300-secondary,addr=4.1");
    Card *c = card_open(qts, QPCI_DEVFN(SLOT, 1));

    /* Function 1 is 1002:4e67, class 0x0380 (display, other), INTA. */
    g_assert_cmphex(cfg_read(c, PCI_VENDOR_ID), ==, 0x4e671002);
    g_assert_cmphex(cfg_read(c, PCI_CLASS_REVISION) >> 8, ==, 0x038000);
    g_assert_cmphex((cfg_read(c, PCI_INTERRUPT_LINE) >> 8) & 0xff, ==, 1);
    card_quit(c);
}

/*
 * More queued packets than one pull takes (4096): the pump's bottom half has
 * to run the rest, which no register write does for itself.
 */
static void test_run_loop(void)
{
    enum { PACKETS = 4100 };
    Card *c = card_start(NULL, NULL);
    uint32_t *ring = g_new(uint32_t, 2 * PACKETS);

    enable(c);
    for (unsigned i = 0; i < PACKETS; i++) {
        /* Each packet writes SCRATCH_REG0. */
        ring[2 * i] = cpu_to_le32(R_SCRATCH_REG0 >> 2);
        ring[2 * i + 1] = cpu_to_le32(0x1000 + i);
    }
    qtest_memwrite(c->qts, RING, ring, 8 * PACKETS);
    reg_write(c, R_CP_RB_BASE, RING);
    reg_write(c, R_CP_RB_CNTL, 13 | 0x3f << 8);
    reg_write(c, R_CP_RB_RPTR_ADDR, RING + 0xe000);
    reg_write(c, R_CP_CSQ_CNTL, 8u << 28);
    reg_write(c, R_CP_RB_WPTR, 2 * PACKETS);
    qtest_clock_step(c->qts, 10 * 1000 * 1000);
    g_assert_cmphex(reg_read(c, R_SCRATCH_REG0), ==, 0x1000 + PACKETS - 1);
    card_quit(c);
    g_free(ring);
}

static uint32_t head_pixel(Card *c, const char *id, unsigned head)
{
    return mode_pixel(c->qts, id, head, 64, 32);
}

static void set_mode(Card *c, unsigned head)
{
    /* CRTC_GEN_CNTL (enable, extended, ARGB8888), then the CRTC's numbers. */
    static const unsigned base[2][2] = { { 0x50, 0x200 }, { 0x3f8, 0x300 } };
    unsigned gen = base[head][0], crtc = base[head][1];

    reg_write(c, gen, 1u << 25 | 1u << 24 | 6u << 8);
    reg_write(c, crtc, (64 / 8 - 1) << 16);
    reg_write(c, crtc + 0x8, (32 - 1) << 16);
    reg_write(c, crtc + 0x24, 0);
    reg_write(c, crtc + 0x2c, 64 / 8);
    reg_write(c, crtc + 0x28, 0);
}

static void test_consoles(void)
{
    Card *c = card_start("id=gpu", NULL);

    enable(c);
    qtest_writel(c->qts, BAR0_ADDR, 0x00123456);
    /* Head 1 reads the same frame buffer from its own CRTC. */
    qtest_writel(c->qts, BAR0_ADDR + 64 * 4, 0x00abcdef);
    set_mode(c, 0);
    set_mode(c, 1);
    reg_write(c, 0x324, 64 * 4);
    qtest_clock_step(c->qts, 100 * 1000 * 1000);
    g_assert_cmphex(head_pixel(c, "gpu", 0), ==, 0x123456);
    g_assert_cmphex(head_pixel(c, "gpu", 1), ==, 0xabcdef);
    card_quit(c);
}

/* The legacy VGA ports answer only while I/O is enabled; no VBE ports. */
static void test_vga_decode(void)
{
    Card *c = card_start("id=gpu", NULL);
    uint8_t reset;

    cfg_write(c, PCI_COMMAND, PCI_COMMAND_IO);
    reset = qtest_inb(c->qts, 0x3c4);
    g_assert_cmphex(reset, !=, 0x03);
    cfg_write(c, PCI_COMMAND, 0);
    qtest_outb(c->qts, 0x3c4, 0x03);
    cfg_write(c, PCI_COMMAND, PCI_COMMAND_IO);
    g_assert_cmphex(qtest_inb(c->qts, 0x3c4), ==, reset);
    qtest_outb(c->qts, 0x3c4, 0x03);
    g_assert_cmphex(qtest_inb(c->qts, 0x3c4), ==, 0x03);
    qtest_outw(c->qts, 0x1ce, 0);
    g_assert_cmphex(qtest_inw(c->qts, 0x1d0), !=, 0xb0c5);
    cfg_write(c, PCI_COMMAND, 0);
    g_assert_cmphex(qtest_inb(c->qts, 0x3c4), !=, 0x03);
    card_quit(c);
}

/* The legacy ports follow the card with I/O decode on; both on is untested. */
static void test_beside_a_vga_card(void)
{
    QTestState *qts = qtest_init("-machine pc -vga std "
                                 "-device ati-r300,addr=4,id=gpu");
    Card *c = card_open(qts, QPCI_DEVFN(SLOT, 0));
    QPCIDevice *vga = qpci_device_find(c->bus, QPCI_DEVFN(2, 0));

    g_assert_nonnull(vga);
    qpci_config_writew(vga, PCI_COMMAND, PCI_COMMAND_IO);
    qtest_outb(qts, 0x3c4, 0x03);
    g_assert_cmphex(qtest_inb(qts, 0x3c4), ==, 0x03);
    qpci_config_writew(vga, PCI_COMMAND, 0);
    cfg_write(c, PCI_COMMAND, PCI_COMMAND_IO);
    g_assert_cmphex(qtest_inb(qts, 0x3c4), !=, 0x03);
    qtest_outb(qts, 0x3c4, 0x03);
    g_assert_cmphex(qtest_inb(qts, 0x3c4), ==, 0x03);
    g_free(vga);
    card_quit(c);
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
    Card *from = card_start("", NULL);
    Card *to = card_start_with("-incoming defer", "", NULL);

    enable(from);
    reg_write(from, R_SCRATCH_REG0, 0x12345678);
    reg_write(from, R_RB3D_CMASK, 0xf);
    qtest_writel(from->qts, BAR0_ADDR + 0x1000, 0xcafef00d);
    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");
    g_assert_cmphex(cfg_read(to, PCI_BASE_ADDRESS_2), ==, BAR2_ADDR);
    g_assert_cmphex(reg_read(to, R_SCRATCH_REG0), ==, 0x12345678);
    g_assert_cmphex(reg_read(to, R_RB3D_CMASK), ==, 0xf);
    g_assert_cmphex(qtest_readl(to->qts, BAR0_ADDR + 0x1000), ==, 0xcafef00d);
    card_quit(from);
    card_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* Whether BAR 0 has a trapped page range: a surface is set. */
static bool fb_trapped(Card *c)
{
    g_autofree char *tree = qtest_hmp(c->qts, "info mtree -f");

    return strstr(tree, "ati-r300.fb-surface") != NULL;
}

/* Surface 0: the first 64 KiB, macro tiled, 256-byte rows. */
static void set_surface(Card *c)
{
    reg_write(c, 0xb04, 0);
    reg_write(c, 0xb08, 0xffff);
    reg_write(c, 0xb0c, 1 << 16 | 32);
}

/* Row 1 of a 256-byte-row macro-tiled surface is 0x40 into memory. */
static void check_tiled_store(Card *c)
{
    qtest_writel(c->qts, BAR0_ADDR + 256, 0x5a5a5a5a);
    reg_write(c, 0xb00, 1 << 8);
    g_assert_cmphex(qtest_readl(c->qts, BAR0_ADDR + 0x40), ==, 0x5a5a5a5a);
}

/*
 * The pages BAR 0 sends through the surface registers follow them: a write
 * to the registers, a reset, a surface the command processor sets, and a
 * migrated card all rebuild them.
 */
static void test_fb_surfaces_follow_the_registers(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-surface-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    /* One type-0 packet: three registers from SURFACE0_LOWER_BOUND. */
    const uint32_t pkt[4] = {
        (0xb04 >> 2) | 2u << 16, 0, 0xffff, 1 << 16 | 32
    };
    uint32_t ring[4];
    Card *c = card_start(NULL, NULL);
    Card *from, *to;

    enable(c);
    g_assert_false(fb_trapped(c));
    set_surface(c);
    g_assert_true(fb_trapped(c));
    qtest_qmp_assert_success(c->qts, "{'execute': 'system_reset'}");
    qtest_clock_step(c->qts, 1000000);
    /* The reset returned the configuration space too: decode again. */
    enable(c);
    g_assert_false(fb_trapped(c));
    card_quit(c);

    /* The command processor sets one, with no register write after. */
    c = card_start(NULL, NULL);
    for (unsigned i = 0; i < 4; i++) {
        ring[i] = cpu_to_le32(pkt[i]);
    }
    qtest_memwrite(c->qts, RING, ring, sizeof(ring));
    enable(c);
    reg_write(c, R_CP_RB_BASE, RING);
    reg_write(c, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(c, R_CP_RB_RPTR_ADDR, RING + 0x1000);
    reg_write(c, R_CP_CSQ_CNTL, 8u << 28);
    reg_write(c, R_CP_RB_WPTR, 4);
    qtest_clock_step(c->qts, 10 * 1000 * 1000);
    g_assert_true(fb_trapped(c));
    check_tiled_store(c);
    card_quit(c);

    from = card_start("", NULL);
    to = card_start_with("-incoming defer", "", NULL);
    enable(from);
    set_surface(from);
    qtest_writel(from->qts, BAR0_ADDR + 256, 0x5a5a5a5a);
    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");
    g_assert_true(fb_trapped(to));
    g_assert_cmphex(qtest_readl(to->qts, BAR0_ADDR + 256), ==, 0x5a5a5a5a);
    card_quit(from);
    card_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

/* Send lines to a raw qtest socket, and read one reply line each. */
static void raw_send(int fd, const char *lines)
{
    g_assert_cmpint(write(fd, lines, strlen(lines)), ==, strlen(lines));
}

static char *raw_reply(int fd)
{
    GString *line = g_string_new(NULL);
    char c;

    while (read(fd, &c, 1) == 1 && c != '\n') {
        g_string_append_c(line, c);
    }
    return g_string_free(line, false);
}

/*
 * A store made right after the surface registers, before the main loop runs
 * again, already goes through them: libqtest answers each command before it
 * sends the next, which lets the card's bottom half in, so this speaks the
 * qtest protocol on its own socket and sends the four commands at once.
 */
static void test_fb_store_straight_after_the_surface_registers(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-raw-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "qtest.sock", NULL);
    g_autofree char *bin = g_strdup(qtest_qemu_binary(NULL));
    g_autofree char *qtest =
        g_strdup_printf("unix:%s,server=on,wait=off", sock);
    char *argv[] = { bin, (char *)"-display", (char *)"none",
                     (char *)"-nodefaults", (char *)"-machine",
                     (char *)"pc", (char *)"-accel", (char *)"qtest",
                     (char *)"-qtest", qtest, (char *)"-device",
                     (char *)"ati-r300,addr=4", NULL };
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    g_autofree char *reply = NULL;
    GPid pid;
    int fd;

    g_assert_true(g_spawn_async(NULL, argv, NULL,
                                G_SPAWN_DO_NOT_REAP_CHILD |
                                G_SPAWN_STDOUT_TO_DEV_NULL |
                                G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid,
                                NULL));
    for (unsigned i = 0; i < 200 && access(sock, F_OK); i++) {
        g_usleep(50000);
    }
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpuint(strlen(sock), <, sizeof(addr.sun_path));
    strcpy(addr.sun_path, sock);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof(addr)), ==, 0);

    /* Decode BAR 0 and 2 of the card at slot 4. */
    raw_send(fd, "outl 0xcf8 0x80002010\noutl 0xcfc 0xe0000000\n"
                 "outl 0xcf8 0x80002018\noutl 0xcfc 0xe8000000\n"
                 "outl 0xcf8 0x80002004\noutl 0xcfc 0x6\n");
    for (unsigned i = 0; i < 6; i++) {
        g_free(raw_reply(fd));
    }
    raw_send(fd, "writel 0xe8000b04 0x0\nwritel 0xe8000b08 0xffff\n"
                 "writel 0xe8000b0c 0x10020\nwritel 0xe0000100 0x5a5a5a5a\n");
    for (unsigned i = 0; i < 4; i++) {
        g_free(raw_reply(fd));
    }
    /* Translation off shows where the store landed: row 1 is 0x40 in. */
    raw_send(fd, "writel 0xe8000b00 0x100\nreadl 0xe0000040\n");
    g_free(raw_reply(fd));
    reply = raw_reply(fd);

    close(fd);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    g_spawn_close_pid(pid);
    g_unlink(sock);
    g_rmdir(dir);
    g_assert_cmpstr(reply, ==, "OK 0x000000005a5a5a5a");
}

/* A tiled address past the board memory drops the access, and says so. */
static void test_fb_access_past_the_memory_is_logged(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-surface-XXXXXX", NULL);
    g_autofree char *log_path = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *args = g_strdup_printf("-d guest_errors -D %s", log_path);
    g_autofree char *log = NULL;
    Card *c = card_start_with(args, NULL, NULL);

    enable(c);
    /* All 128 MiB, 5120-byte rows: the last partial tile row lands past it. */
    reg_write(c, 0xb04, 0);
    reg_write(c, 0xb08, 0x7ffffff);
    reg_write(c, 0xb0c, 1 << 16 | 640);
    qtest_writel(c->qts, BAR0_ADDR + 0x7fff7fc, 1);
    g_assert_cmphex(qtest_readl(c->qts, BAR0_ADDR + 0x7fff7fc), ==, 0);
    card_quit(c);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "BAR 0 write of 4 bytes at 0x7fff7fc reached "
                                 "no board memory"));
    g_assert_nonnull(strstr(log, "BAR 0 read of 4 bytes at 0x7fff7fc reached "
                                 "no board memory"));
    g_unlink(log_path);
    g_rmdir(dir);
}

/* DAC_8BIT_EN: 8-bit VGA palette entries, else 6-bit shifted left by 2. */
static void test_vga_palette_width(void)
{
    Card *c = card_start("id=gpu", NULL);

    enable_io(c);
    set_mode(c, 0);
    qtest_outb(c->qts, 0x3c8, 255);
    qtest_outb(c->qts, 0x3c9, 0x12);
    qtest_outb(c->qts, 0x3c9, 0x34);
    qtest_outb(c->qts, 0x3c9, 0x56);
    reg_write(c, R_DAC_CNTL, 1u << 13);
    qtest_clock_step(c->qts, 100 * 1000 * 1000);
    head_pixel(c, "gpu", 0);
    g_assert_cmphex(reg_read(c, R_PALETTE_DATA), ==, 0x48d058);
    reg_write(c, R_DAC_CNTL, 1u << 13 | 1u << 8);
    qtest_clock_step(c->qts, 100 * 1000 * 1000);
    head_pixel(c, "gpu", 0);
    g_assert_cmphex(reg_read(c, R_PALETTE_DATA), ==, 0x123456);
    card_quit(c);
}

/* A chip palette the guest loaded survives migration and the next refresh. */
static void test_migration_keeps_the_chip_palette(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-palette-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    Card *from = card_start("id=gpu", NULL);
    Card *to = card_start_with("-incoming defer", "id=gpu", NULL);

    enable(from);
    set_mode(from, 0);
    reg_write(from, R_DAC_CNTL, 1u << 13);
    /* The first refresh copies the VGA palette in; the index stays put. */
    reg_write(from, R_PALETTE_INDEX, 7);
    qtest_clock_step(from->qts, 100 * 1000 * 1000);
    head_pixel(from, "gpu", 0);
    g_assert_cmphex(reg_read(from, R_PALETTE_INDEX), ==, 7);
    reg_write(from, R_PALETTE_INDEX, 0);
    reg_write(from, R_PALETTE_DATA, 0x123456);
    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");
    qtest_clock_step(to->qts, 100 * 1000 * 1000);
    head_pixel(to, "gpu", 0);
    g_assert_cmphex(reg_read(to, R_PALETTE_DATA), ==, 0x123456);
    card_quit(from);
    card_quit(to);
    g_unlink(sock);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    /* The meson list spans every target; this binary may lack the card. */
    if (!qtest_has_device("ati-r300")) {
        g_test_message("ati-r300 is not built into this binary");
        return g_test_run();
    }
    qtest_add_func("ati-r300-pci/identity", test_identity);
    qtest_add_func("ati-r300-pci/bar-sizes", test_bar_sizes);
    qtest_add_func("ati-r300-pci/register-window", test_register_window);
    qtest_add_func("ati-r300-pci/io-ports", test_io_ports);
    qtest_add_func("ati-r300-pci/frame-buffer", test_frame_buffer);
    qtest_add_func("ati-r300-pci/interrupt", test_interrupt);
    qtest_add_func("ati-r300-pci/rom", test_rom);
    qtest_add_func("ati-r300-pci/reset", test_reset);
    qtest_add_func("ati-r300-pci/ring-dma", test_ring_dma);
    qtest_add_func("ati-r300-pci/secondary-function", test_secondary);
    qtest_add_func("ati-r300-pci/run-loop", test_run_loop);
    qtest_add_func("ati-r300-pci/consoles", test_consoles);
    qtest_add_func("ati-r300-pci/vga-decode", test_vga_decode);
    qtest_add_func("ati-r300-pci/beside-a-vga-card", test_beside_a_vga_card);
    qtest_add_func("ati-r300-pci/migration", test_migration);
    qtest_add_func("ati-r300-pci/fb-surfaces-follow-the-registers",
                   test_fb_surfaces_follow_the_registers);
    qtest_add_func("ati-r300-pci/fb-store-after-the-surface-registers",
                   test_fb_store_straight_after_the_surface_registers);
    qtest_add_func("ati-r300-pci/fb-access-past-the-memory",
                   test_fb_access_past_the_memory_is_logged);
    qtest_add_func("ati-r300-pci/migration-version", test_migration_version);
    qtest_add_func("ati-r300-pci/vga-palette-width", test_vga_palette_width);
    qtest_add_func("ati-r300-pci/migration-palette",
                   test_migration_keeps_the_chip_palette);
    return g_test_run();
}
