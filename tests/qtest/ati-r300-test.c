/*
 * ATI R300, R350 and R420 PCI function (ati-r300) behind an SGI PIC head: what
 * only the SGI attach shows. The card's identity and I/O window through the
 * PIC, its ring DMA through the PIC's byte swap, function 1, and the init
 * and mode set the IP35 PROM's option ROM runs. The card's own contract is in
 * ati-r300-pci-test.c.
 *
 * Expected values come from the page docs/system/mips/sgi/hardware/ati-r300.rst
 * and the AMD register guides it cites, not from the device.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/sockets.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "hw/pci/pci_regs.h"
#include "ati-r300-common.h"
#include "sgi-launch.h"
#include "prereq.h"
#include "gpu-prereq.h"
#ifndef _WIN32
#include "display-shm-viewer.h"
#include "sgi-migrate.h"
#endif

#define BASE            0x100000000000ULL
#define HEAD(n)         (BASE + (n) * 0x800000ULL)
#define CFG(slot)       (HEAD(0) + 0x20000 + (slot) * 0x1000)
#define PCI_MEMORY(a)   (HEAD(0) + 0x40000000ULL + (a))
#define SHORT_WINDOW(w) (HEAD(0) + (w == 0 ? 0x200000 : 0x400000))
#define SHORT_DEVICE(w) (HEAD(0) + 0x200 + (w) * 8)
#define SLOT            1
#define R_MM_INDEX      0x0
#define R_MM_DATA       0x4

/* Where the test puts the BARs. */
#define BAR0_PCI        0x08000000u     /* 128 MiB, aligned to its size */
#define BAR2_PCI        0x01000000u
#define F1_BAR0_PCI     0x10000000u     /* function 1's 128 MiB BAR */
#define F1_BAR1_PCI     0x18000000u     /* and its 64 KiB BAR */
#define IO_PCI          0x40u           /* a 1 MiB short window base, in MiB */

#define TARGET           0x20000000ULL /* the fabric's RAM, as the CPU sees it */
#define DEVICE_REG(slot) (HEAD(0) + 0x200 + 8 * ((slot) - 1))
#define DMA_BIT19        (1u << 19)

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
    uint32_t ring[2] = { cpu_to_be32(R_SCRATCH_REG0 >> 2),
                         cpu_to_be32(0xcafe0001) };
    uint32_t v, rptr;

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    qtest_writeq(qts, HEAD(0) + 0x80, 0);           /* direct map: widget 0 */
    qtest_writeq(qts, DEVICE_REG(SLOT), device_bits);
    /* One type-0 packet: SCRATCH_REG0 = 0xcafe0001, as big-endian dwords. */
    qtest_memwrite(qts, TARGET + 0x1000, ring, sizeof(ring));
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002000);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);        /* bus-master mode */
    reg_write(qts, R_CP_RB_WPTR, 2);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    v = reg_read(qts, R_SCRATCH_REG0);
    if (!device_bits) {
        /* The read pointer is written back, as the card's own dword. */
        qtest_memread(qts, TARGET + 0x2000, &rptr, sizeof(rptr));
        g_assert_cmphex(be32_to_cpu(rptr), ==, 2);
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

    /* An R350's secondary is 4e6b: every listed pair differs by 0x20. */
    qts = qtest_initf("-M none -cpu R10000 -S "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ati-r300,bus=pic-head-0.0,addr=1.0,multifunction=on,"
        "product=x2 "
        "-device ati-r300-secondary,bus=pic-head-0.0,addr=1.1,product=x2");
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/pic", 0, BASE);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x100 + PCI_VENDOR_ID), ==,
                    0x4e6b1002);
    qtest_quit(qts);

    /* secondary-function=on makes function 0 bring its own function 1. */
    qts = qtest_initf("-M none -cpu R10000 -S "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ati-r300,bus=pic-head-0.0,addr=1.0,product=x2,"
        "secondary-function=on");
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/pic", 0, BASE);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x100 + PCI_VENDOR_ID), ==,
                    0x4e6b1002);
    g_assert_cmphex((qtest_readl(qts, CFG(1) + PCI_CACHE_LINE_SIZE) >> 16) &
                    0xff, ==, 0x80);
    qtest_quit(qts);
}

/* The size a BAR reports, from the bits an all-ones write leaves. */
static uint64_t bar_size(QTestState *qts, uint64_t cfg, unsigned reg)
{
    uint32_t v;

    qtest_writel(qts, cfg + reg, 0xffffffff);
    v = qtest_readl(qts, cfg + reg);
    return (uint32_t)(~(v & (v & 1 ? ~3u : ~0xfu)) + 1);
}

/*
 * The R420 (FireGL X3-256) as a Prism lists it: 1002:4a4d rev 0x80 and a
 * function 1, 1002:4a6d class 0380, with two BARs; the engine has four pipes.
 */
static void test_r420(void)
{
    QTestState *qts = start("product=x3,vram-mib=128,secondary-function=on",
                            NULL);
    uint64_t fn1 = CFG(SLOT) + 0x100;

    g_assert_cmphex(cfg_read(qts, PCI_VENDOR_ID), ==, 0x4a4d1002);
    g_assert_cmphex(cfg_read(qts, PCI_CLASS_REVISION), ==, 0x03000080);
    g_assert_cmphex(qtest_readl(qts, fn1 + PCI_VENDOR_ID), ==, 0x4a6d1002);
    g_assert_cmphex(qtest_readl(qts, fn1 + PCI_CLASS_REVISION), ==,
                    0x03800080);
    /*
     * The frame buffer as a Prism's slot sizes it, the register window and
     * the I/O ports.
     */
    g_assert_cmphex(bar_size(qts, CFG(SLOT), PCI_BASE_ADDRESS_0), ==,
                    128 * 1024 * 1024);
    g_assert_cmphex(bar_size(qts, CFG(SLOT), PCI_BASE_ADDRESS_2), ==, 0x10000);
    g_assert_cmphex(bar_size(qts, CFG(SLOT), PCI_BASE_ADDRESS_1), ==, 0x100);
    g_assert_cmphex(bar_size(qts, fn1, PCI_BASE_ADDRESS_0), ==,
                    128 * 1024 * 1024);
    g_assert_cmphex(bar_size(qts, fn1, PCI_BASE_ADDRESS_1), ==, 0x10000);
    g_assert_cmphex(bar_size(qts, fn1, PCI_BASE_ADDRESS_2), ==, 0);
    /* Function 1's BARs read zero and drop a store. */
    qtest_writel(qts, fn1 + PCI_BASE_ADDRESS_0, F1_BAR0_PCI);
    qtest_writel(qts, fn1 + PCI_BASE_ADDRESS_1, F1_BAR1_PCI);
    qtest_writel(qts, fn1 + PCI_COMMAND, PCI_COMMAND_MEMORY);
    qtest_writel(qts, PCI_MEMORY(F1_BAR0_PCI), 0x12345678);
    qtest_writel(qts, PCI_MEMORY(F1_BAR1_PCI), 0x12345678);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(F1_BAR0_PCI)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(F1_BAR1_PCI)), ==, 0);
    /* The rest of the header and the PM capability, as a Prism's lspci. */
    for (unsigned fn = 0; fn < 2; fn++) {
        uint64_t cfg = CFG(SLOT) + fn * 0x100;

        g_assert_cmphex(qtest_readl(qts, cfg + PCI_SUBSYSTEM_VENDOR_ID), ==,
                        fn ? 0x4a4c1002 : 0x4a4d1002);
        g_assert_cmphex(qtest_readl(qts, cfg + 0x4c), ==,
                        fn ? 0 : 0x4a4d1002);
        g_assert_cmphex(qtest_readl(qts, cfg + PCI_COMMAND) >> 16, ==, 0x2b0);
        g_assert_cmphex(qtest_readl(qts, cfg + PCI_CAPABILITY_LIST) & 0xff,
                        ==, 0x50);
        g_assert_cmphex(qtest_readl(qts, cfg + 0x50), ==, 0x06020001);
        g_assert_cmphex(qtest_readl(qts, cfg + 0x54), ==, 0);
        /* Minimum grant 8; function 0's pin is A and function 1 has none. */
        g_assert_cmphex(qtest_readl(qts, cfg + PCI_INTERRUPT_LINE) >> 8, ==,
                        fn ? 0x000800 : 0x000801);
    }
    /* GB_PIPE_SELECT reads four pipes; the R350 has no such register. */
    enable(qts);
    g_assert_cmphex(reg_read(qts, 0x402c), ==, 0x3fe4);
    qtest_quit(qts);

    qts = start("product=x2,secondary-function=on", NULL);
    g_assert_cmphex(cfg_read(qts, PCI_CLASS_REVISION), ==, 0x03000000);
    g_assert_cmphex(bar_size(qts, CFG(SLOT) + 0x100, PCI_BASE_ADDRESS_0), ==,
                    0);
    enable(qts);
    g_assert_cmphex(reg_read(qts, 0x402c), ==, 0);
    qtest_quit(qts);
}

/* The AGP capability the Prism PROM gates on, only where the card asks. */
static void test_agp(void)
{
    /* MM_INDEX and MM_DATA are decoded only with a monitor. */
    QTestState *qts = start("agp=on,monitor=vga", NULL);
    unsigned cap = cfg_read(qts, PCI_CAPABILITY_LIST) & 0xff;

    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) >> 16, &, PCI_STATUS_CAP_LIST);
    g_assert_cmphex(cap, ==, 0x58);
    g_assert_cmphex(cfg_read(qts, cap) & 0xffff, ==, PCI_CAP_ID_AGP);
    /* Version 3.0, then 8x (bit 1) and AGP 3.0 mode (bit 3) in the status. */
    g_assert_cmphex((cfg_read(qts, cap) >> 16) & 0xff, ==, 0x30);
    g_assert_cmphex(cfg_read(qts, cap + PCI_AGP_STATUS), ==, 0xff00021b);
    enable(qts);
    g_assert_cmphex(reg_read(qts, 0xf5c), ==, 0xff00021b);
    reg_write(qts, 0xf5c, 0);
    g_assert_cmphex(reg_read(qts, 0xf5c), ==, 0xff00021b);
    reg_write(qts, R_MM_INDEX, 0xf5c);
    g_assert_cmphex(reg_read(qts, R_MM_DATA), ==, 0xff00021b);
    /* The 64-bit addressing bit (5) does not stay, as on a Prism's card. */
    cfg_write(qts, cap + PCI_AGP_COMMAND, 0x7d006322);
    g_assert_cmphex(cfg_read(qts, cap + PCI_AGP_COMMAND), ==, 0x7d006302);
    cfg_write(qts, cap + PCI_AGP_STATUS, 0);
    g_assert_cmphex(cfg_read(qts, cap + PCI_AGP_STATUS), ==, 0xff00021b);
    /* A reset clears what the guest set in the command register. */
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read(qts, cap + PCI_AGP_COMMAND), ==, 0);
    g_assert_cmphex(cfg_read(qts, cap + PCI_AGP_STATUS) & 0xa, ==, 0xa);
    qtest_quit(qts);

    qts = start(NULL, NULL);
    g_assert_cmpuint(cfg_read(qts, PCI_CAPABILITY_LIST) & 0xff, ==, 0);
    qtest_quit(qts);
}

/* x-gpu=on is refused until the GPU pipeline is complete; x-gpu=off starts. */
static void test_gpu_refused(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000", "-S",
        "-display", "none", "-qmp", "stdio",
        "-device", "sgi-xio-test-target,id=fabric,size=65536",
        "-device", "sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0]",
        "-device", "ati-r300,bus=pic-head-0.0,addr=1,x-gpu=on", NULL
    };
    QTestState *qts;

    assert_qtest_launch_rejected(args, "the GPU pipeline is not complete; "
                                 "use x-gpu=off");
    qts = start("x-gpu=off", NULL);
    qtest_quit(qts);
}

/* A guest can read a user's ROM file through the expansion ROM BAR. */
static void test_romfile(void)
{
    static const uint8_t head[] = {
        0x55, 0xaa, 0x80, [0x18] = 0x20, [0x20] = 'P', 'C', 'I', 'R',
        0x02, 0x10, 0x4d, 0x4a, [0x2a] = 0x18, [0x30] = 0x80, [0x35] = 0x80,
    };
    g_autofree char *dir = g_dir_make_tmp("ati-r300-romfile-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "rom.bin", NULL);
    g_autofree uint8_t *rom = g_malloc0(64 * KiB);
    const uint32_t at = 0x18000000;
    QTestState *qts;

    memcpy(rom, head, sizeof(head));
    stl_le_p(rom + 64 * KiB - 4, 0x1234abcd);
    g_assert_true(g_file_set_contents(path, (char *)rom, 64 * KiB, NULL));
    qts = start(NULL, NULL);
    g_assert_cmphex(bar_size(qts, CFG(SLOT), PCI_ROM_ADDRESS), ==, 0);
    qtest_quit(qts);
    qts = start("product=x3,vram-mib=128", path);
    enable(qts);
    g_assert_cmphex(bar_size(qts, CFG(SLOT), PCI_ROM_ADDRESS), !=, 0);
    cfg_write(qts, PCI_ROM_ADDRESS, at | PCI_ROM_ADDRESS_ENABLE);
    g_assert_cmphex(qtest_readw(qts, PCI_MEMORY(at)), ==, 0xaa55);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(at + 0x20)), ==, 0x52494350);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(at + 64 * KiB - 4)), ==,
                    0x1234abcd);
    qtest_quit(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/* The GPU back end opens on an adapter; board memory is on the device. */
static void test_gpu_start(void)
{
    QTestState *qts;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = start("x-gpu=on,x-test-gpu=on", NULL);
    qtest_quit(qts);
}

/* A kernel that does not build refuses the device, and says which one. */
static void test_gpu_kernel_refused(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000", "-S",
        "-display", "none", "-qmp", "stdio",
        "-device", "sgi-xio-test-target,id=fabric,size=65536",
        "-device", "sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0]",
        "-device", "ati-r300,bus=pic-head-0.0,addr=1,x-gpu=on,x-test-gpu=on",
        NULL
    };

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    g_setenv("ATI_R300_TEST_BAD_KERNEL", "1", true);
    assert_qtest_launch_rejected(args, "x-gpu: a GPU kernel does not build on "
                                 "this adapter: draw kernel: ");
    g_unsetenv("ATI_R300_TEST_BAD_KERNEL");
}

/* A GPU that cannot be had refuses realize, with the cause named. */
static void test_gpu_realize_refused(void)
{
    static const struct {
        const char *env, *message;
    } cases[] = {
        { "off", "x-gpu: the GPU back end is disabled (SGI_GPU=off)" },
        { "bogus", "ati-r300: the engine could not be built: SGI_GPU=bogus: " },
    };
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000", "-S",
        "-display", "none", "-qmp", "stdio",
        "-device", "sgi-xio-test-target,id=fabric,size=65536",
        "-device", "sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0]",
        "-device", "ati-r300,bus=pic-head-0.0,addr=1,x-gpu=on,x-test-gpu=on",
        NULL
    };
    g_autofree char *env = g_strdup(g_getenv("SGI_GPU"));

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        g_setenv("SGI_GPU", cases[i].env, true);
        assert_qtest_launch_rejected(args, cases[i].message);
    }
    if (env) {
        g_setenv("SGI_GPU", env, true);
    } else {
        g_unsetenv("SGI_GPU");
    }
}

/* GPU mode has no 2D engine: a launch stops the machine, never a CPU blit. */
static void test_gpu_2d_faults(void)
{
    QTestState *qts;
    QDict *reply;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = start("x-gpu=on,x-test-gpu=on", NULL);
    enable(qts);
    /* A stopped machine stays in prelaunch, so start it first. */
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    reg_write(qts, 0x16e8, 0x1fff1fff);         /* DEFAULT_SC_BOTTOM_RIGHT */
    reg_write(qts, 0x146c, 0x10f036d2);             /* GUI_MASTER_CNTL: fill */
    reg_write(qts, 0x142c, (256 / 64) << 22 | 0x400);  /* DST_PITCH_OFFSET */
    reg_write(qts, 0x143c, 1 << 16 | 1);            /* DST_HEIGHT_WIDTH */
    qtest_qmp_eventwait(qts, "STOP");
    reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(reply, "return"), "status"),
                    ==, "internal-error");
    qobject_unref(reply);
    qtest_quit(qts);
}

/* 2D surfaces 256 bytes wide at card addresses, which are VRAM offsets here. */
#define SRC_2D          0x100000u
#define DST_2D          0x200000u
#define PO_2D(at)       ((256 / 64) << 22 | (at) >> 10)

/* A source holding its own dword indices, and a ROP S copy set up. */
static QTestState *start_2d_copy(void)
{
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    for (unsigned i = 0; i < 128; i++) {
        qtest_writel(qts, PCI_MEMORY(BAR0_PCI + SRC_2D + 4 * i), i);
    }
    reg_write(qts, 0x16e8, 0x1fff1fff);         /* DEFAULT_SC_BOTTOM_RIGHT */
    reg_write(qts, 0x16cc, ~0u);                    /* DP_WRITE_MASK */
    reg_write(qts, 0x146c, 0x12cc36f3);             /* GUI_MASTER_CNTL: copy */
    return qts;
}

static void wait_2d(QTestState *qts)
{
    while (reg_read(qts, 0xe40) & 1u << 31) {       /* RBBM_STATUS */
        g_usleep(1000);
    }
}

/* Copy 4 by 2 pixels: a micro-tiled source holds them as dwords 0 to 7. */
static void check_2d_micro_copy(QTestState *qts)
{
    reg_write(qts, 0x1434, 0);                      /* SRC_Y_X */
    reg_write(qts, 0x1438, 0);                      /* DST_Y_X */
    reg_write(qts, 0x143c, 2 << 16 | 4);            /* DST_HEIGHT_WIDTH */
    wait_2d(qts);
    for (unsigned y = 0; y < 2; y++) {
        for (unsigned x = 0; x < 4; x++) {
            uint64_t at = BAR0_PCI + DST_2D + 256 * y + 4 * x;

            g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(at)), ==, 4 * y + x);
        }
    }
}

/* DP_CNTL bits 4:3 tile a split source; the destination's later word wins. */
static void test_2d_dp_cntl_tiles_source(void)
{
    QTestState *qts = start_2d_copy();

    reg_write(qts, 0x16c0, 3 | 2 << 3);             /* DP_CNTL: micro tiled */
    reg_write(qts, 0x15ac, SRC_2D);                 /* SRC_OFFSET */
    reg_write(qts, 0x15b0, 256);                    /* SRC_PITCH */
    reg_write(qts, 0x142c, PO_2D(DST_2D));          /* DST_PITCH_OFFSET */
    check_2d_micro_copy(qts);
    qtest_quit(qts);
}

/* A side the control word leaves to the default takes it at that write. */
static void test_2d_default_at_gmc_write(void)
{
    QTestState *qts = start_2d_copy();

    reg_write(qts, 0x16c0, 3);                      /* DP_CNTL */
    reg_write(qts, 0x1428, PO_2D(SRC_2D));
    reg_write(qts, 0x16e0, PO_2D(DST_2D));          /* DEFAULT_OFFSET */
    reg_write(qts, 0x146c, 0x12cc36f1);             /* the destination's */
    reg_write(qts, 0x16e0, PO_2D(0x300000u));
    reg_write(qts, 0x1434, 5);                      /* SRC_Y_X */
    reg_write(qts, 0x1438, 0);                      /* DST_Y_X */
    reg_write(qts, 0x143c, 1 << 16 | 1);            /* DST_HEIGHT_WIDTH */
    wait_2d(qts);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + DST_2D)), ==, 5);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x300000)), ==, 0);
    qtest_quit(qts);
}

/* A pitch-offset word's bit 31 reads the source micro tiled. */
static void test_2d_micro_tiled_source(void)
{
    QTestState *qts = start_2d_copy();

    reg_write(qts, 0x16c0, 3);                      /* DP_CNTL */
    reg_write(qts, 0x1428, 2u << 30 | PO_2D(SRC_2D));
    reg_write(qts, 0x142c, PO_2D(DST_2D));
    check_2d_micro_copy(qts);
    qtest_quit(qts);
}

/* 0x1700 has no known role: a write is kept and logged. */
static void test_2d_reg_1700(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-1700-XXXXXX", NULL);
    g_autofree char *logfile = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *args = g_strdup_printf("-D %s", logfile);
    g_autofree char *log = NULL;
    QTestState *qts = start_with(args, NULL, NULL);

    enable(qts);
    reg_write(qts, 0x1700, 3);
    g_assert_cmphex(reg_read(qts, 0x1700), ==, 3);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(logfile, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "0x1700, whose role is unknown"));
    unlink(logfile);
    rmdir(dir);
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

/* A running head's blank bit and line counter move with device time. */
static void test_head_timing(void)
{
    static const unsigned head[2][3] = {
        { 0x50, 0x208, 0x5c }, { 0x3f8, 0x308, 0x3fc },
    };
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    for (unsigned h = 0; h < 2; h++) {
        unsigned blank = 0, shown = 0, last = 0, wraps = 0;

        reg_write(qts, head[h][1], 79u << 16 | 99);
        qtest_clock_step(qts, 1000 * 1000);
        g_assert_cmphex(reg_read(qts, head[h][2]), ==, 0);
        reg_write(qts, head[h][0], 1u << 25);
        for (unsigned i = 0; i < 40; i++) {
            unsigned line;

            qtest_clock_step(qts, 1000 * 1000);
            line = reg_read(qts, h ? 0x310 : 0x210) >> 16;
            g_assert_cmpuint(line, <, 100);
            wraps += line < last;
            last = line;
            if (reg_read(qts, head[h][2]) & 1) {
                blank++;
            } else {
                shown++;
            }
        }
        g_assert_cmpuint(blank, >, 0);
        g_assert_cmpuint(shown, >, blank);
        g_assert_cmpuint(wraps, >=, 2);
    }
    qtest_quit(qts);
}

#define R_CRTC_GEN_CNTL 0x50

/* A head timing register read through MM_DATA sees device time now. */
static void test_indexed_head_timing(void)
{
    QTestState *qts = start("monitor=vga", NULL);
    uint32_t frames;

    enable(qts);
    reg_write(qts, 0x208, 79u << 16 | 99);
    reg_write(qts, R_CRTC_GEN_CNTL, 1u << 25);
    reg_write(qts, R_MM_INDEX, 0x214);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    frames = reg_read(qts, R_MM_DATA);
    g_assert_cmpuint(frames, >, 0);
    g_assert_cmpuint(reg_read(qts, 0x214), ==, frames);
    qtest_quit(qts);
}

/* Surface registers lay a macro-tiled surface out linearly for BAR 0 stores. */
static void test_aperture_surface(void)
{
    QTestState *qts = start(NULL, NULL);

    enable(qts);
    /* Surface 0: the first 64 KiB, macro tiled, 256-byte rows. */
    reg_write(qts, 0xb04, 0);
    reg_write(qts, 0xb08, 0xffff);
    reg_write(qts, 0xb0c, 1 << 16 | 32);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 256), 0x11111111);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 512), 0x22222222);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 0x10100), 0x33333333);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 256)), ==,
                    0x11111111);
    /*
     * With translation off the memory shows where they landed: row 1 of a
     * tile is 0x40 in, row 2 is 0x100 in; past the bound nothing moves.
     */
    reg_write(qts, 0xb00, 1 << 8);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x40)), ==,
                    0x11111111);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x100)), ==,
                    0x22222222);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 512)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x10100)), ==,
                    0x33333333);
    /* A surface smaller than a page: the rest of its page stays linear. */
    reg_write(qts, 0xb00, 0);
    reg_write(qts, 0xb08, 0xff);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 0x200), 0x44444444);
    reg_write(qts, 0xb00, 1 << 8);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 0x200)), ==,
                    0x44444444);
    qtest_quit(qts);
}

/* vga-posted: colour text mode at reset, with the CRTC and 0xb8000 live. */
static void test_vga_posted(void)
{
    uint64_t io = SHORT_WINDOW(0);
    QTestState *qts = start("vga-posted=on", NULL);

    enable(qts);
    cfg_write(qts, PCI_BASE_ADDRESS_1, ROM_P | 1);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER |
              PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    /* The cursor location registers answer at 0x3d4/0x3d5 ... */
    vga_idx(qts, io, 0x3d4, 0x0e, 0x12);
    vga_out(qts, io, 0x3d4, 0x0e);
    g_assert_cmphex(qtest_readb(qts, io + 0x3d5), ==, 0x12);
    /* ... and a character cell written at 0xb8000 reads back. */
    qtest_writew(qts, PCI_MEMORY(0xb8000), 0x0741);
    g_assert_cmphex(qtest_readw(qts, PCI_MEMORY(0xb8000)), ==, 0x0741);
    qtest_quit(qts);

    /* Left alone, the core resets with the colour ports and the map off. */
    qts = start(NULL, NULL);
    enable(qts);
    cfg_write(qts, PCI_BASE_ADDRESS_1, ROM_P | 1);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER |
              PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    vga_idx(qts, io, 0x3d4, 0x0e, 0x12);
    vga_out(qts, io, 0x3d4, 0x0e);
    g_assert_cmphex(qtest_readb(qts, io + 0x3d5), !=, 0x12);
    qtest_quit(qts);
}

#define R_CRTC_GEN_CNTL 0x50

/* Head 0's screendump has this size, first pixel and last pixel. */
static void assert_screen(QTestState *qts, const char *path, int w, int h,
                          uint32_t first, uint32_t last)
{
    g_autofree char *head = g_strdup_printf("P6\n%d %d\n255\n", w, h);
    g_autofree char *ppm = NULL;
    const uint8_t *px;
    gsize len;

    qtest_qmp_assert_success(qts,
        "{'execute':'screendump','arguments':{'filename':%s,"
        "'device':'card','head':0}}", path);
    g_assert_true(g_file_get_contents(path, &ppm, &len, NULL));
    g_assert_true(g_str_has_prefix(ppm, head));
    px = (const uint8_t *)ppm + strlen(head);
    g_assert_cmpuint(len, ==, strlen(head) + w * h * 3);
    g_assert_cmphex(px[0] << 16 | px[1] << 8 | px[2], ==, first);
    px += (w * h - 1) * 3;
    g_assert_cmphex(px[0] << 16 | px[1] << 8 | px[2], ==, last);
}

/* An extended 640 by 480 mode showing BAR 0, whose first pixel is 0x112233. */
static void set_extended_mode(QTestState *qts)
{
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00112233);
    reg_write(qts, 0x22c, 0x50 << 16 | 0x50);       /* CRTC_PITCH */
    reg_write(qts, 0x200, (640 / 8 - 1) << 16);
    reg_write(qts, 0x208, (480 - 1) << 16);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8);
}

/* With CRTC_EXT_DISP_EN clear head 0 shows VGA text; with it set, BAR 0. */
static void test_vga_text_screen(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-text-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    uint64_t io = SHORT_WINDOW(0);
    QTestState *qts = start("id=card,vga-posted=on", NULL);

    enable(qts);
    cfg_write(qts, PCI_BASE_ADDRESS_1, ROM_P | 1);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER |
              PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    /* A full block, grey on blue, in the first cell; the cursor off it. */
    qtest_writew(qts, PCI_MEMORY(0xb8000), 0x17db);
    vga_idx(qts, io, 0x3d4, 0x0a, 0x20);
    assert_screen(qts, path, 720, 400, 0xa8a8a8, 0x000000);
    qtest_writew(qts, PCI_MEMORY(0xb8000), 0x1720);
    assert_screen(qts, path, 720, 400, 0x0000a8, 0x000000);

    set_extended_mode(qts);
    assert_screen(qts, path, 640, 480, 0x112233, 0x000000);

    /* And back, and out again. */
    reg_write(qts, R_CRTC_GEN_CNTL, 0);
    assert_screen(qts, path, 720, 400, 0x0000a8, 0x000000);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8);
    assert_screen(qts, path, 640, 480, 0x112233, 0x000000);

    /* A reset blanks the text. */
    qtest_system_reset(qts);
    assert_screen(qts, path, 720, 400, 0x000000, 0x000000);
    qtest_quit(qts);

    /* A core never set up shows black, not the last extended picture. */
    qts = start("id=card", NULL);
    enable(qts);
    set_extended_mode(qts);
    assert_screen(qts, path, 640, 480, 0x112233, 0x000000);
    reg_write(qts, R_CRTC_GEN_CNTL, 0);
    assert_screen(qts, path, 640, 480, 0x000000, 0x000000);
    g_unlink(path);
    g_rmdir(dir);
    qtest_quit(qts);
}

/*
 * monitor=vga: the DDC pad's pin levels (Y, bits 9:8) follow what the host
 * drives, and a card without one reads back what was stored.
 */
#define R_GPIO_VGA_DDC  0x60
#define GPIO_SDA_Y      (1u << 8)
#define GPIO_SCL_Y      (1u << 9)
#define GPIO_SCL_EN     (1u << 17)

static void test_monitor_pad(void)
{
    QTestState *qts = start("monitor=vga", NULL);

    enable(qts);
    g_assert_cmphex(reg_read(qts, R_GPIO_VGA_DDC), ==,
                    GPIO_SDA_Y | GPIO_SCL_Y);
    reg_write(qts, R_GPIO_VGA_DDC, GPIO_SCL_EN);
    g_assert_cmphex(reg_read(qts, R_GPIO_VGA_DDC) & (GPIO_SDA_Y | GPIO_SCL_Y),
                    ==, GPIO_SDA_Y);
    reg_write(qts, R_GPIO_VGA_DDC, 0);
    g_assert_cmphex(reg_read(qts, R_GPIO_VGA_DDC) & GPIO_SCL_Y, ==,
                    GPIO_SCL_Y);
    qtest_quit(qts);

    qts = start(NULL, NULL);
    enable(qts);
    reg_write(qts, R_GPIO_VGA_DDC, 0);
    g_assert_cmphex(reg_read(qts, R_GPIO_VGA_DDC), ==, 0);
    qtest_quit(qts);
}

/*
 * monitor=vga: the primary DAC's comparator, and BAR 2's own MM_INDEX and
 * MM_DATA, which a card without a monitor leaves undefined.
 */
static void test_monitor_registers(void)
{
    QTestState *qts = start("monitor=vga", NULL);

    enable(qts);
    reg_write(qts, R_DAC_CNTL, 1 << 15 | 1 << 3);
    g_assert_cmphex(reg_read(qts, R_DAC_CNTL), ==, 1 << 15 | 1 << 7 | 1 << 3);
    reg_write(qts, R_DAC_CNTL, 1 << 15);
    g_assert_cmphex(reg_read(qts, R_DAC_CNTL), ==, 1 << 15);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25);
    reg_write(qts, R_MM_INDEX, R_CRTC_GEN_CNTL);
    g_assert_cmphex(reg_read(qts, R_MM_DATA), ==, 1 << 25);
    reg_write(qts, R_MM_DATA, 0);
    g_assert_cmphex(reg_read(qts, R_CRTC_GEN_CNTL), ==, 0);
    qtest_quit(qts);

    qts = start(NULL, NULL);
    enable(qts);
    reg_write(qts, R_MM_INDEX, R_CRTC_GEN_CNTL);
    g_assert_cmphex(reg_read(qts, R_MM_INDEX), ==, 0);
    qtest_quit(qts);
}

static uint64_t card_prop(QTestState *qts, const char *prop)
{
    QDict *resp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
        "{'path': '/machine/peripheral/card', 'property': %s}}", prop);
    uint64_t v = qdict_get_int(resp, "return");

    qobject_unref(resp);
    return v;
}

/*
 * The registers Linux's radeon writes for 1024 by 768 at 32 bits: head 0 shows
 * BAR 0. CRTC_PITCH is in units of 8 pixels, written into both halves.
 */
static void test_scanout_of_a_linux_mode(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("ati-r300-dump-XXXXXX", &error);
    g_autofree char *path = NULL;
    g_autofree char *ppm = NULL;
    gsize len = 0;
    QTestState *qts = start("id=card,monitor=vga,x-test-collect-gate=on",
                            NULL);
    const size_t row = 4096, last = 767 * row + 1023 * 4;
    const uint8_t *px;

    g_assert_no_error(error);
    enable(qts);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00112233);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 5 * row + 8), 0x00778899);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + last), 0x00445566);
    reg_write(qts, 0x23c, 0);                       /* DISPLAY_BASE_ADDR */
    reg_write(qts, 0x224, 0);                       /* CRTC_OFFSET */
    reg_write(qts, 0x22c, 0x80 << 16 | 0x80);       /* CRTC_PITCH */
    reg_write(qts, 0x200, (1344 / 8 - 1) | (1024 / 8 - 1) << 16);
    reg_write(qts, 0x208, (806 - 1) | (768 - 1) << 16);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8);
    path = g_build_filename(dir, "dump.ppm", NULL);
    qtest_qmp_assert_success(qts,
        "{'execute':'screendump','arguments':{'filename':%s,"
        "'device':'card','head':0}}", path);
    g_assert_true(g_file_get_contents(path, &ppm, &len, NULL));
    g_assert_true(g_str_has_prefix(ppm, "P6\n1024 768\n255\n"));
    px = (const uint8_t *)ppm + strlen("P6\n1024 768\n255\n");
    g_assert_cmpuint(len, ==, (px - (const uint8_t *)ppm) + 1024 * 768 * 3);
    g_assert_cmphex(px[0] << 16 | px[1] << 8 | px[2], ==, 0x112233);
    px += (5 * 1024 + 2) * 3;
    g_assert_cmphex(px[0] << 16 | px[1] << 8 | px[2], ==, 0x778899);
    px = (const uint8_t *)ppm + strlen("P6\n1024 768\n255\n") +
         (767 * 1024 + 1023) * 3;
    g_assert_cmphex(px[0] << 16 | px[1] << 8 | px[2], ==, 0x445566);
    /* The refresh scheduled a collect; the main loop has run it by now. */
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), >=, 1);
    g_unlink(path);
    g_rmdir(dir);
    qtest_quit(qts);
}

/* With no display refresh, a mode neither loads the palette nor collects. */
static void test_first_mode_is_not_a_refresh(void)
{
    uint64_t io = SHORT_WINDOW(0);
    QTestState *qts = start("id=card,x-test-collect-gate=on", NULL);

    enable(qts);
    cfg_write(qts, PCI_BASE_ADDRESS_1, ROM_P | 1);
    cfg_write(qts, PCI_COMMAND,
              PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    reg_write(qts, 0x58, 1 << 13);                  /* DAC_VGA_ADR_EN */
    vga_out(qts, io, 0x3c8, 0);
    for (unsigned c = 0; c < 3; c++) {
        vga_out(qts, io, 0x3c9, 0x3f);
    }
    reg_write(qts, 0xb0, 0);                        /* PALETTE_INDEX */
    reg_write(qts, 0xb4, 0x00112233);
    reg_write(qts, 0x22c, 0x80 << 16 | 0x80);
    reg_write(qts, 0x200, (1344 / 8 - 1) | (1024 / 8 - 1) << 16);
    reg_write(qts, 0x208, (806 - 1) | (768 - 1) << 16);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8);
    qtest_clock_step(qts, 50 * 1000 * 1000);
    reg_write(qts, 0xb0, 0);
    g_assert_cmphex(reg_read(qts, 0xb4), ==, 0x00112233);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 0);
    qtest_quit(qts);
}

/* A red triangle at depth 0.5 in a 64 by 32 buffer, depth at 0x40000. */
static const uint32_t order_draw[] = {
    0x00000880, 0x00000000, 0x00138882, 0x00100201, 0x00d10001, 0x00d10002,
    0x01248002, 0x00200201, 0x00d10001, 0x00d10022, 0x01248002, 0x00400201,
    0x00d10001, 0x00d10042, 0x01248002, 0x00800201, 0x00d10001, 0x00d10062,
    0x01248002, 0x00f02203, 0x00d10021, 0x01248002, 0x01248002, 0x000008a1,
    0x00000000, 0x000008b4, 0x00401000, 0x00000880, 0x00000200, 0x000f8882,
    0x3f800000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x3f800000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x3f800000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x3f800000, 0x00070854, 0x21032002,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00070878, 0xf688f688, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000824, 0x00000003,
    0x00000825, 0x00000000, 0x0000082c, 0x0000043f, 0x00050826, 0x42000000,
    0x42000000, 0xc1800000, 0x41800000, 0x3f000000, 0x3f000000, 0x000010c0,
    0x00000080, 0x000010c1, 0x00000000, 0x000010c4, 0x00000000, 0x000010cc,
    0x00004000, 0x0000109e, 0x0000000a, 0x000010ae, 0x00000000, 0x000010f4,
    0x0000ffff, 0x00021180, 0x00000000, 0x00000008, 0x00000000, 0x00031184,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000011b0, 0x1c000000,
    0x000011f0, 0x01000000, 0x00001230, 0x00050a80, 0x00001270, 0x00040889,
    0x000011a9, 0x00001b00, 0x00001383, 0x0000000f, 0x0000138a, 0x00000000,
    0x0000138e, 0x00c00040, 0x000013c0, 0x00000002, 0x000013c1, 0x00000001,
    0x000013c4, 0x00000002, 0x000013c8, 0x00040000, 0x000013c9, 0x00000040,
    0xc0032f00, 0x00000002, 0x04040303, 0x80003000, 0x80003100, 0xc0003400,
    0x00030024,
};

#define ORDER_IB        0x80002000u
#define ORDER_VERTS     0x80003000u
#define ORDER_DEPTH     0x40000u
#define ORDER_PIXEL     (4 * (2 * 64 + 3))     /* the one pixel a store frees */
#define R_CP_RB_RPTR    0x710
#define R_DAC_CRC_BG    0xd18
#define R_SCRATCH_UMSK  0x770
#define R_SCRATCH_ADDR  0x774
#define R_CP_IB_BASE    0x738
#define R_MM_INDEX      0x0
#define R_MM_DATA       0x4

/* Dwords as the CPU stores them: the PIC reverses them for the card. */
static void put_dwords(QTestState *qts, uint64_t addr, const uint32_t *w,
                       size_t n)
{
    for (size_t i = 0; i < n; i++) {
        qtest_writel(qts, addr + 4 * i, w[i]);
    }
}

/*
 * PM4: draw a triangle sampling the macro-tiled 64 by 8 ARGB texture at 0x80000
 * into 64 by 32 at 0; macro_verts holds its positions, colours and texcoords.
 */
static const uint32_t macro_draw[] = {
    0x000110f8, 0x00b405a0, 0x00b7e5df, 0x00000880, 0x00000000, 0x000b8882,
    0x00f00203, 0x00d10001, 0x01248002, 0x01248002, 0x00f02203, 0x00d10021,
    0x01248002, 0x01248002, 0x00f04203, 0x00d10041, 0x01248002, 0x01248002,
    0x000008a1, 0x00000000, 0x000008b4, 0x00200800, 0x00070854, 0x21032002,
    0x00002203, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00070878, 0xf688f688, 0x0000f688, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000824, 0x00000003,
    0x00000825, 0x00000000, 0x0000082c, 0x0000043f, 0x00050826, 0x42000000,
    0x42000000, 0xc1800000, 0x41800000, 0x3f000000, 0x3f000000, 0x000010c0,
    0x00000080, 0x000010c1, 0x00000000, 0x000010c4, 0x00000000, 0x000010cc,
    0x00004000, 0x0000109e, 0x0000000a, 0x000010ae, 0x00000000, 0x000010f4,
    0x0000ffff, 0x00021180, 0x00000000, 0x00000008, 0x00000000, 0x00031184,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000011b0, 0x1c000080,
    0x000011f0, 0x01000080, 0x00001230, 0x00050200, 0x00001270, 0x00040509,
    0x000011a9, 0x00001b00, 0x00001383, 0x0000000f, 0x0000138a, 0x00000000,
    0x0000138e, 0x00c00040, 0x000013c0, 0x00000000, 0x00000825, 0x00000004,
    0x000010c4, 0x01610000, 0x000010cc, 0x00004048, 0x00021180, 0x00000008,
    0x00000008, 0x00000000, 0x00001188, 0x00008081, 0x00001041, 0x00000001,
    0x00001100, 0x00000a12, 0x00001120, 0x8000383f, 0x00001130, 0x0000a60c,
    0x00001140, 0x0000003f, 0x00001150, 0x00080004, 0xc0052f00, 0x00000003,
    0x04040303, 0x80003000, 0x80003040, 0x00000404, 0x80003080, 0xc0003400,
    0x00030024,
};

static const uint32_t macro_verts[] = {
    0xbf800000, 0x3f800000, 0, 0x40400000, 0x3f800000, 0,
    0xbf800000, 0xc0400000, 0, 0x3f800000, 0x3f800000, 0x3f800000,
    0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
    0x3f800000, 0x3f800000, 0x3f800000, 0, 0, 0,
    0x3f800000, 0x40000000, 0, 0, 0x3f800000, 0,
    0x40000000, 0, 0x3f800000,
};

/* The plain R300 reads that level linearly; the R350 reads it macro tiled. */
static void test_macro_switch(void)
{
    static const struct { const char *product; uint32_t texel; } chips[] = {
        { "product=x1", 0xff000040 }, { "product=x2,vram-mib=128", 0xff000010 },
    };
    const uint32_t ring[] = { 1 << 16 | R_CP_IB_BASE >> 2, 0x80002000,
                              ARRAY_SIZE(macro_draw) };

    for (unsigned c = 0; c < ARRAY_SIZE(chips); c++) {
        QTestState *qts = start(chips[c].product, NULL);
        int tries;

        qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
        enable(qts);
        qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
        qtest_writeq(qts, HEAD(0) + 0x80, 0);       /* direct map: widget 0 */
        qtest_writeq(qts, DEVICE_REG(SLOT), 0);     /* the PIC swaps dwords */
        put_dwords(qts, TARGET + 0x1000, ring, ARRAY_SIZE(ring));
        put_dwords(qts, TARGET + 0x2000, macro_draw, ARRAY_SIZE(macro_draw));
        put_dwords(qts, TARGET + 0x3000, macro_verts, 9);
        put_dwords(qts, TARGET + 0x3040, macro_verts + 9, 12);
        put_dwords(qts, TARGET + 0x3080, macro_verts + 21, 12);
        for (unsigned i = 0; i < 64 * 8; i++) {
            qtest_writel(qts, PCI_MEMORY(BAR0_PCI + 0x80000 + 4 * i),
                         0xff000000 | i);
        }
        reg_write(qts, R_CP_RB_BASE, 0x80001000);
        reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
        reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002f00);
        reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);    /* bus-master mode */
        reg_write(qts, R_CP_RB_WPTR, ARRAY_SIZE(ring));
        for (tries = 0; tries < 100 &&
             reg_read(qts, R_CP_RB_RPTR) != ARRAY_SIZE(ring); tries++) {
            qtest_clock_step(qts, 1000 * 1000);
        }
        /* Window row 4 samples texel row 1. */
        g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + 4 * 4 * 64)),
                        ==, chips[c].texel);
        qtest_quit(qts);
    }
}

/*
 * Nothing is consumed until the delayed collect has run, and the collect finds
 * only the guest's page. A second doorbell checks the draw added none.
 */
static void store_doorbell_draw_order(bool through_mm_data, bool again)
{
    static const uint32_t verts[] = {
        0xbf800000, 0xbf800000, 0, 0x40400000, 0xbf800000, 0, 0xbf800000,
        0x40400000, 0,
        0x3f800000, 0, 0, 0x3f800000, 0x3f800000, 0, 0, 0x3f800000,
        0x3f800000, 0, 0, 0x3f800000,
    };
    const uint32_t ring[] = { 1 << 16 | R_CP_IB_BASE >> 2, ORDER_IB,
                              ARRAY_SIZE(order_draw) };
    QTestState *qts = start("id=card,monitor=vga,x-test-collect-gate=on,"
                            "x-test-collect-delay-ns=1000000", NULL);
    int tries;

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    /* Virtual-time timers run only while the machine does. */
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_writeq(qts, HEAD(0) + 0x80, 0);           /* direct map: widget 0 */
    qtest_writeq(qts, DEVICE_REG(SLOT), 0);         /* the PIC swaps dwords */
    put_dwords(qts, TARGET + 0x1000, ring, ARRAY_SIZE(ring));
    put_dwords(qts, TARGET + (ORDER_IB & 0xffff), order_draw,
               ARRAY_SIZE(order_draw));
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff), verts, 9);
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff) + 0x100, verts + 9, 12);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002f00);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);        /* bus-master mode */

    /* The store: the far depth that lets one pixel of the draw pass. */
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI + ORDER_DEPTH + ORDER_PIXEL),
                 0xffffff00);
    if (through_mm_data) {
        reg_write(qts, R_MM_INDEX, R_CP_RB_WPTR);
        reg_write(qts, R_MM_DATA, ARRAY_SIZE(ring));
    } else {
        reg_write(qts, R_CP_RB_WPTR, ARRAY_SIZE(ring));
    }

    /* The pump runs meanwhile; the held engine consumes nothing. */
    for (tries = 0; tries < 20; tries++) {
        g_assert_cmpuint(reg_read(qts, R_CP_RB_RPTR), ==, 0);
    }
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + ORDER_PIXEL)), ==,
                    0);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 0);

    qtest_clock_step(qts, 2 * 1000 * 1000);
    for (tries = 0; tries < 100 &&
         reg_read(qts, R_CP_RB_RPTR) != ARRAY_SIZE(ring); tries++) {
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + ORDER_PIXEL)), ==,
                    0xffff0000);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(BAR0_PCI + ORDER_PIXEL + 4)),
                    ==, 0);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 1);
    g_assert_cmpuint(card_prop(qts, "x-test-collect-dirty-pages"), ==, 1);
    if (again) {
        reg_write(qts, R_CP_RB_WPTR, ARRAY_SIZE(ring));
        for (tries = 0; tries < 100 &&
             card_prop(qts, "x-test-collects") < 2; tries++) {
            qtest_clock_step(qts, 1000 * 1000);
        }
        g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 2);
        g_assert_cmpuint(card_prop(qts, "x-test-collect-dirty-pages"), ==, 1);
    }
    qtest_quit(qts);
}

/* Under the GPU, CPU accesses of drawn memory see the draw and keep stores. */
static void test_gpu_drawn_reads(void)
{
    static const uint32_t verts[] = {   /* window (4.5, 4.5) and (10.5, 4.5) */
        0xbf5c0000, 0x3f380000, 0, 0xbf2c0000, 0x3f380000, 0, 0xbf2c0000,
        0x3f380000, 0,
        0x3f800000, 0, 0, 0x3f800000, 0x3f800000, 0, 0, 0x3f800000,
        0x3f800000, 0, 0, 0x3f800000,
    };
    const uint32_t ib = R_CP_IB_BASE >> 2 | 1 << 16;
    const uint32_t ring[] = { ib, ORDER_IB, ARRAY_SIZE(order_draw) + 2,
                              ib, ORDER_IB, ARRAY_SIZE(order_draw) + 2 };
    /* order_draw as points 3 pixels square: GA_POINT_SIZE, then prim 1. */
    const uint32_t points[] = { 0x00001087, 0x00120012, 0xc0032f00,
                                0x00000002, 0x04040303, 0x80003000,
                                0x80003100, 0xc0003400, 0x00030021 };
    const size_t head = ARRAY_SIZE(order_draw) - 7;
    const uint64_t first = BAR0_PCI + 4 * (4 * 64 + 4);
    const uint64_t second = BAR0_PCI + 4 * (4 * 64 + 10);
    const uint64_t beside = BAR0_PCI + 4 * (4 * 64 + 40);
    QTestState *qts;
    int tries;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = start("x-gpu=on,x-test-gpu=on", NULL);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_writeq(qts, HEAD(0) + 0x80, 0);           /* direct map: widget 0 */
    qtest_writeq(qts, DEVICE_REG(SLOT), 0);         /* the PIC swaps dwords */
    put_dwords(qts, TARGET + 0x1000, ring, ARRAY_SIZE(ring));
    put_dwords(qts, TARGET + (ORDER_IB & 0xffff), order_draw, head);
    put_dwords(qts, TARGET + (ORDER_IB & 0xffff) + 4 * head, points,
               ARRAY_SIZE(points));
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff), verts, 9);
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff) + 0x100, verts + 9, 12);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002f00);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);        /* bus-master mode */

    /* Depth is 0 and the test is "less": only a pixel given far depth draws. */
    qtest_writel(qts, PCI_MEMORY(first + ORDER_DEPTH), 0xffffff00);
    reg_write(qts, R_CP_RB_WPTR, 3);
    for (tries = 0; tries < 1000 && reg_read(qts, R_CP_RB_RPTR) != 3; tries++) {
        qtest_clock_step(qts, 1000 * 1000);
    }
    /* A halfword into a drawn page is the first CPU access since the draw. */
    qtest_writew(qts, PCI_MEMORY(beside), 0x5a5a);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(first)), ==, 0xffff0000);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(first - 4)), ==, 0);

    qtest_writel(qts, PCI_MEMORY(second + ORDER_DEPTH), 0xffffff00);
    reg_write(qts, R_CP_RB_WPTR, 6);
    for (tries = 0; tries < 1000 && reg_read(qts, R_CP_RB_RPTR) != 6; tries++) {
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(second)), ==, 0xffff0000);
    g_assert_cmphex(qtest_readl(qts, PCI_MEMORY(first)), ==, 0xffff0000);
    g_assert_cmphex(qtest_readw(qts, PCI_MEMORY(beside)), ==, 0x5a5a);
    qtest_quit(qts);
}

static void test_store_doorbell_draw_order(void)
{
    store_doorbell_draw_order(false, false);
    store_doorbell_draw_order(true, false);
}

static void test_draw_adds_no_pages_to_the_next_collect(void)
{
    store_doorbell_draw_order(false, true);
}

/* Head 0 at 1024x768, 32 bits a pixel, from the start of board memory. */
static void xga_mode(QTestState *qts)
{
    reg_write(qts, 0x22c, 0x80 << 16 | 0x80);       /* CRTC_PITCH */
    reg_write(qts, 0x200, (1344 / 8 - 1) | (1024 / 8 - 1) << 16);
    reg_write(qts, 0x208, (806 - 1) | (768 - 1) << 16);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8);
}

/* The hash of the picture the tap is handed at the next retrace. */
static uint64_t next_tap_frame(QTestState *qts)
{
    uint64_t frames = card_prop(qts, "x-test-tap-frames");

    for (int i = 0; i < 100 &&
         card_prop(qts, "x-test-tap-frames") == frames; i++) {
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmpuint(card_prop(qts, "x-test-tap-frames"), ==, frames + 1);
    return card_prop(qts, "x-test-tap-hash");
}

/* A tap is handed a store one retrace later than the first after it. */
static void test_gpu_tap_is_a_retrace_behind(void)
{
    QTestState *qts;
    uint64_t before = 0;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = start("id=card,monitor=vga,x-gpu=on,x-test-gpu=on", NULL);
    enable(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* A 65 MHz dot clock, without which the head has no retrace. */
    reg_write(qts, 0x8, 3 << 8 | 0x80 | 3);
    reg_write(qts, 0xc, 27 << 18);
    reg_write(qts, 0x8, 3 << 8 | 0x80 | 7);
    reg_write(qts, 0xc, 2 << 16 | 260);
    xga_mode(qts);
    qtest_clock_step(qts, 50 * 1000 * 1000);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': 'card', 'property': 'x-test-tap', 'value': true}}");
    for (int i = 0; i < 3; i++) {
        before = next_tap_frame(qts);
    }
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00ffffff);
    g_assert_cmphex(next_tap_frame(qts), ==, before);
    g_assert_cmphex(next_tap_frame(qts), !=, before);
    qtest_quit(qts);
}

/* A signature register asks for no collect: it sees a store after one. */
static void test_gpu_dac_crc_waits_for_a_collect(void)
{
    QTestState *qts;
    uint32_t before;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = start("id=card,monitor=vga,x-gpu=on,x-test-gpu=on", NULL);
    enable(qts);
    xga_mode(qts);
    reg_write(qts, R_DAC_CNTL, 3 << 19);
    g_assert_cmphex(mode_pixel(qts, "card", 0, 1024, 768), ==, 0);
    before = reg_read(qts, R_DAC_CRC_BG);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00ffffff);
    g_assert_cmphex(reg_read(qts, R_DAC_CRC_BG), ==, before);
    g_assert_cmphex(mode_pixel(qts, "card", 0, 1024, 768), ==, 0x00ffffff);
    g_assert_cmphex(reg_read(qts, R_DAC_CRC_BG), !=, before);
    qtest_quit(qts);
}

/* A screendump collects first: it shows every store made before it. */
static void test_gpu_screendump_collects(void)
{
    static const uint32_t pixels[] = { 0x00112233, 0x00445566, 0x00778899 };
    QTestState *qts;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = start("id=card,monitor=vga,x-gpu=on,x-test-gpu=on", NULL);
    enable(qts);
    xga_mode(qts);
    for (unsigned i = 0; i < ARRAY_SIZE(pixels); i++) {
        qtest_writel(qts, PCI_MEMORY(BAR0_PCI), pixels[i]);
        g_assert_cmphex(mode_pixel(qts, "card", 0, 1024, 768), ==, pixels[i]);
        g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, i + 1);
    }
    qtest_quit(qts);
}

/*
 * A card at its doorbell, whose indirect buffer writes SCRATCH_REG0 before
 * or after a draw that traps its target. The write-back is at TARGET + 0x2e00.
 */
static QTestState *ring_fence_and_draw(const char *args, const char *device,
                                       bool ahead)
{
    static const uint32_t verts[] = {
        0xbf800000, 0xbf800000, 0, 0x40400000, 0xbf800000, 0, 0xbf800000,
        0x40400000, 0,
        0x3f800000, 0, 0, 0x3f800000, 0x3f800000, 0, 0, 0x3f800000,
        0x3f800000, 0, 0, 0x3f800000,
    };
    const uint32_t ring[] = { 1 << 16 | R_CP_IB_BASE >> 2, ORDER_IB,
                              ARRAY_SIZE(order_draw) + 2 };
    const uint32_t scratch[] = { R_SCRATCH_REG0 >> 2, 0xcafe0001 };
    QTestState *qts;

    qts = start_with(args, device, NULL);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_writeq(qts, HEAD(0) + 0x80, 0);           /* direct map: widget 0 */
    qtest_writeq(qts, DEVICE_REG(SLOT), 0);         /* the PIC swaps dwords */
    put_dwords(qts, TARGET + 0x1000, ring, ARRAY_SIZE(ring));
    put_dwords(qts, TARGET + (ORDER_IB & 0xffff) +
               (ahead ? 4 * ARRAY_SIZE(scratch) : 0),
               order_draw, ARRAY_SIZE(order_draw));
    put_dwords(qts, TARGET + (ORDER_IB & 0xffff) +
               (ahead ? 0 : 4 * ARRAY_SIZE(order_draw)),
               scratch, ARRAY_SIZE(scratch));
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff), verts, 9);
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff) + 0x100, verts + 9, 12);
    reg_write(qts, R_SCRATCH_ADDR, 0x80002e00);
    reg_write(qts, R_SCRATCH_UMSK, 1);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002f00);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);        /* bus-master mode */
    reg_write(qts, R_CP_RB_WPTR, ARRAY_SIZE(ring));
    return qts;
}

/*
 * A draw traps its target; a fence behind it waits for the collect, which
 * waits for every vCPU to have flushed its TLB.
 */
static void test_gpu_fence_waits_for_flush(void)
{
    const uint64_t back = TARGET + 0x2e00;
    QTestState *qts;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = ring_fence_and_draw("", "id=card,x-gpu=on,x-test-gpu=on,"
                              "x-test-collect-delay-ns=1000000", false);

    /* The doorbell's collect; the draw then traps its target. */
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 1);
    g_assert_cmphex(qtest_readl(qts, back), ==, 0);
    /* A register write parses nothing on, nor does a rebase of the ring. */
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002f00);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, back), ==, 0);
    /* The trap's collect. */
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 2);
    /* The fence is behind the draw, so it lands when the draw's batch retires. */
    for (int ms = 0; ms < 30000 && !qtest_readl(qts, back); ms++) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, back), ==, 0xcafe0001);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0xcafe0001);
    qtest_quit(qts);
}

/* A fence ahead of the draw reads the same in register and memory at once. */
static void test_gpu_fence_ahead_of_a_trap(void)
{
    const uint64_t back = TARGET + 0x2e00;
    QTestState *qts;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    qts = ring_fence_and_draw("", "id=card,x-gpu=on,x-test-gpu=on,"
                              "x-test-collect-delay-ns=1000000", true);
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 1);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0xcafe0001);
    g_assert_cmphex(qtest_readl(qts, back), ==, 0xcafe0001);
    qtest_quit(qts);
}

#ifndef _WIN32
static bool set_capability(QTestState *qts, const char *name)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'migrate-set-capabilities',"
                           " 'arguments': {'capabilities': [{'capability': %s,"
                           " 'state': true}]}}", name);
    bool ok = !qdict_haskey(rsp, "error");

    if (!ok) {
        g_test_message("%s: %s", name,
                       qdict_get_str(qdict_get_qdict(rsp, "error"), "desc"));
    }
    qobject_unref(rsp);
    return ok;
}

/* Ask over a second monitor until a screendump is waiting for its collect. */
static void wait_for_waiting_update(int fd)
{
    static const char cmd[] =
        "qom-get /machine/peripheral/card x-test-update-waits\n";

    for (int i = 0; i < 1000; i++) {
        g_autoptr(GString) out = g_string_new(NULL);

        g_assert_cmpint(write(fd, cmd, strlen(cmd)), ==, strlen(cmd));
        while (!strstr(out->str, "true\r\n") &&
               !strstr(out->str, "false\r\n")) {
            char buf[256];
            ssize_t n = read(fd, buf, sizeof(buf));

            g_assert_cmpint(n, >, 0);
            g_string_append_len(out, buf, n);
        }
        if (strstr(out->str, "true\r\n")) {
            return;
        }
        g_usleep(10 * 1000);
    }
    g_error("no screendump is waiting");
}

/* The same when a screendump's compose is what runs the draw. */
static void fence_under_a_screendump(bool ahead)
{
    g_autofree char *dir = NULL, *file = NULL, *sock = NULL, *arg = NULL;
    const uint64_t back = TARGET + 0x2e00;
    QTestState *qts;
    QDict *rsp;
    int fd;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    dir = g_dir_make_tmp("ati-r300-compose-XXXXXX", NULL);
    file = g_build_filename(dir, "d.ppm", NULL);
    sock = g_build_filename(dir, "mon.sock", NULL);
    arg = g_strdup_printf("-monitor unix:%s,server=on,wait=off", sock);
    qts = ring_fence_and_draw(arg, "id=card,monitor=vga,x-gpu=on,"
                              "x-test-gpu=on,"
                              "x-test-collect-delay-ns=1000000", ahead);
    xga_mode(qts);
    fd = unix_connect(sock, &error_abort);
    qtest_qmp_send(qts, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s, 'device': 'card'}}", file);
    wait_for_waiting_update(fd);
    qtest_clock_step(qts, 1000 * 1000);
    rsp = qtest_qmp_receive(qts);
    while (qdict_haskey(rsp, "event")) {
        qobject_unref(rsp);
        rsp = qtest_qmp_receive(qts);
    }
    g_assert_true(qdict_haskey(rsp, "return"));
    qobject_unref(rsp);
    g_assert_cmpuint(card_prop(qts, "x-test-collects"), ==, 1);
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, ahead ? 0xcafe0001 : 0);
    g_assert_cmphex(qtest_readl(qts, back), ==, ahead ? 0xcafe0001 : 0);
    /* The trap's collect, then the pump's bottom half: neither is instant. */
    for (int i = 0; i < 1000 && reg_read(qts, R_SCRATCH_REG0) != 0xcafe0001;
         i++) {
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmphex(reg_read(qts, R_SCRATCH_REG0), ==, 0xcafe0001);
    g_assert_cmphex(qtest_readl(qts, back), ==, 0xcafe0001);
    close(fd);
    qtest_quit(qts);
    unlink(file);
    unlink(sock);
    rmdir(dir);
}
static void test_gpu_fence_ahead_under_a_screendump(void)
{
    fence_under_a_screendump(true);
}

/* The compose's first call sizes the head; its second must not parse on. */
static void test_gpu_fence_behind_under_a_screendump(void)
{
    fence_under_a_screendump(false);
}

/* A reset drops the collect a screendump waits for; it must still end. */
static void test_gpu_reset_under_a_screendump(void)
{
    g_autofree char *dir = NULL, *file = NULL, *sock = NULL, *arg = NULL;
    QTestState *qts;
    QDict *rsp;
    int fd;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    dir = g_dir_make_tmp("ati-r300-reset-XXXXXX", NULL);
    file = g_build_filename(dir, "d.ppm", NULL);
    sock = g_build_filename(dir, "mon.sock", NULL);
    arg = g_strdup_printf("-monitor unix:%s,server=on,wait=off", sock);
    /* The machine is stopped, so the delayed collect never comes due. */
    qts = start_with(arg, "id=card,monitor=vga,x-gpu=on,x-test-gpu=on,"
                     "x-test-collect-delay-ns=1000000000", NULL);
    enable(qts);
    xga_mode(qts);
    fd = unix_connect(sock, &error_abort);
    qtest_qmp_send(qts, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s, 'device': 'card'}}", file);
    /* QMP is busy with the dump, so the reset comes from a second monitor. */
    wait_for_waiting_update(fd);
    g_assert_cmpint(write(fd, "system_reset\n", 13), ==, 13);
    rsp = qtest_qmp_receive(qts);
    while (qdict_haskey(rsp, "event")) {
        qobject_unref(rsp);
        rsp = qtest_qmp_receive(qts);
    }
    g_assert_true(qdict_haskey(rsp, "return"));
    qobject_unref(rsp);
    close(fd);
    qtest_quit(qts);
    unlink(file);
    unlink(sock);
    rmdir(dir);
}

/* A plain migration into the card loads; a postcopy is refused at its start. */
static void test_gpu_incoming_postcopy_refused(void)
{
    g_autofree char *dir = NULL, *sock = NULL, *uri = NULL;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    dir = g_dir_make_tmp("ati-r300-incoming-XXXXXX", NULL);
    sock = g_build_filename(dir, "migrate.sock", NULL);
    uri = g_strdup_printf("unix:%s", sock);

    for (int postcopy = 0; postcopy < 2; postcopy++) {
        QTestState *from = start(NULL, NULL);
        QTestState *to = start_with("-incoming defer", "x-gpu=on,x-test-gpu=on",
                                    NULL);

        if (postcopy && !set_capability(to, "postcopy-ram")) {
            qtest_prereq_missing("USERFAULTFD",
                                 "the destination refuses postcopy-ram");
            qtest_quit(to);
            qtest_quit(from);
            break;
        }
        g_assert_true(!postcopy || set_capability(from, "postcopy-ram"));
        qtest_qmp_assert_success(to, "{'execute': 'migrate-incoming', "
            "'arguments': {'uri': %s, 'exit-on-error': false}}", uri);
        qtest_qmp_assert_success(from, "{'execute': 'stop'}");
        qtest_qmp_assert_success(from, "{'execute': 'migrate', "
                                 "'arguments': {'uri': %s}}", uri);
        if (postcopy) {
            sgi_wait_migration_failed(to);
        } else {
            sgi_wait_migration(to, "completed");
        }
        qtest_quit(to);
        qtest_quit(from);
        unlink(sock);
    }
    rmdir(dir);
}

static char *migrate_error(QTestState *qts, const char *uri)
{
    QDict *rsp;
    const QDict *err;
    char *desc;

    rsp = qtest_qmp(qts, "{'execute': 'migrate', 'arguments': {'uri': %s}}",
                    uri);
    err = qdict_get_qdict(rsp, "error");
    if (err) {
        desc = g_strdup(qdict_get_str(err, "desc"));
    } else {
        qobject_unref(rsp);
        sgi_wait_migration(qts, "failed");
        rsp = qtest_qmp_assert_success_ref(qts,
                                           "{'execute': 'query-migrate'}");
        desc = g_strdup(qdict_get_str(rsp, "error-desc"));
    }
    qobject_unref(rsp);
    return desc;
}

/*
 * GPU mode refuses postcopy and background snapshot. A host without
 * userfaultfd write protection refuses the latter's capability itself.
 */
static void test_gpu_migration_refused(void)
{
    static const char *const caps[] = { "postcopy-ram", "background-snapshot" };

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(caps); i++) {
        QTestState *qts = start("x-gpu=on,x-test-gpu=on", NULL);

        if (set_capability(qts, caps[i])) {
            g_autofree char *desc = migrate_error(qts, "exec:cat > /dev/null");

            g_assert_nonnull(strstr(desc, "x-gpu=on refuses postcopy and "
                                    "background snapshot"));
        }
        qtest_quit(qts);
    }
}

/*
 * A depth buffer over its colour buffer faults when the batch retires: the
 * VM stops, nothing may save board memory, and a reset lifts both.
 */
static void test_gpu_draw_faults(void)
{
    static const uint32_t verts[] = {
        0xbf800000, 0xbf800000, 0, 0x40400000, 0xbf800000, 0, 0xbf800000,
        0x40400000, 0,
        0x3f800000, 0, 0, 0x3f800000, 0x3f800000, 0, 0, 0x3f800000,
        0x3f800000, 0, 0, 0x3f800000,
    };
    const uint32_t ring[] = { 1 << 16 | R_CP_IB_BASE >> 2, ORDER_IB,
                              ARRAY_SIZE(order_draw) };
    g_autofree uint32_t *draw = g_memdup2(order_draw, sizeof(order_draw));
    g_autofree char *desc = NULL;
    g_autofree char *dir = g_dir_make_tmp("ati-r300-fault-XXXXXX", NULL);
    g_autofree char *file = g_build_filename(dir, "migrate.bin", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", file);
    QTestState *qts;
    QDict *reply;

    if (!qtest_gpu_opens(NULL)) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        rmdir(dir);
        return;
    }
    /* ZB_DEPTHOFFSET, the value after its packet header, onto the colour. */
    for (unsigned i = 0; i + 1 < ARRAY_SIZE(order_draw); i++) {
        if (draw[i] == 0x000013c8) {
            draw[i + 1] = 0;
        }
    }
    qts = start("x-gpu=on,x-test-gpu=on", NULL);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/fabric", 0, TARGET);
    enable(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_writeq(qts, HEAD(0) + 0x80, 0);           /* direct map: widget 0 */
    qtest_writeq(qts, DEVICE_REG(SLOT), 0);         /* the PIC swaps dwords */
    put_dwords(qts, TARGET + 0x1000, ring, ARRAY_SIZE(ring));
    put_dwords(qts, TARGET + (ORDER_IB & 0xffff), draw,
               ARRAY_SIZE(order_draw));
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff), verts, 9);
    put_dwords(qts, TARGET + (ORDER_VERTS & 0xffff) + 0x100, verts + 9, 12);
    reg_write(qts, R_CP_RB_BASE, 0x80001000);
    reg_write(qts, R_CP_RB_CNTL, 7 | 0x3f << 8);
    reg_write(qts, R_CP_RB_RPTR_ADDR, 0x80002f00);
    reg_write(qts, R_CP_CSQ_CNTL, 8u << 28);        /* bus-master mode */
    reg_write(qts, R_CP_RB_WPTR, ARRAY_SIZE(ring));

    qtest_qmp_eventwait(qts, "STOP");
    reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(reply, "return"), "status"),
                    ==, "internal-error");
    qobject_unref(reply);

    desc = migrate_error(qts, uri);
    g_assert_nonnull(strstr(desc,
                            "the GPU faulted; board memory is incomplete"));

    qtest_system_reset(qts);
    qtest_qmp_assert_success(qts,
        "{'execute': 'migrate', 'arguments': {'uri': %s}}", uri);
    sgi_wait_migration(qts, "completed");
    qtest_quit(qts);
    unlink(file);
    rmdir(dir);
}
#endif

#ifndef _WIN32
#define CUR_LOCK        (1u << 31)
#define CRTC_CUR_EN     (1u << 16)

/* Where the producer's steering block says the guest drew its cursor. */
static void assert_cursor_reported(Viewer *v, unsigned head, int x, int y)
{
    const uint8_t *blk = v->state + v->steer_block_off + 32 * head;

    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, x);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, y);
}

/* Head 0 reaches this size and first pixel; the wait is bounded by count. */
static void assert_shm_screen(Viewer *v, unsigned w, unsigned h, uint32_t first)
{
    uint64_t seen = 0;
    uint32_t px = ~0;
    VFrame f;

    for (int i = 0; i < 1000; i++) {
        if (v->head[0].width != w || v->head[0].height != h) {
            v_pump(v, 10);
            continue;
        }
        v_request(v, 0, DSHM_REQ_FRAME, seen, 0, DSHM_REQ_SAMPLE_NOW);
        if (v_frame(v, &f, 10)) {
            seen = f.serial;
            px = v_px(v, &f, 0, 0);
            v_release(v, &f);
            if (px == first) {
                break;
            }
        }
    }
    g_assert_cmpuint(v->head[0].width, ==, w);
    g_assert_cmpuint(v->head[0].height, ==, h);
    g_assert_cmphex(px, ==, first);
}

/* The same switch seen by a display-shm viewer, with no other display. */
static void test_vga_text_on_display_shm(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-shm-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *extra = g_strdup_printf("-display none "
                                             "-device display-shm,path=%s",
                                             sock);
    uint64_t io = SHORT_WINDOW(0);
    QTestState *qts = start_with(extra, "vga-posted=on", NULL);
    Viewer *v;

    enable(qts);
    cfg_write(qts, PCI_BASE_ADDRESS_1, ROM_P | 1);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER |
              PCI_COMMAND_IO);
    qtest_writeq(qts, SHORT_DEVICE(0), 0);
    qtest_writew(qts, PCI_MEMORY(0xb8000), 0x17db);
    vga_idx(qts, io, 0x3d4, 0x0a, 0x20);
    v = v_open(sock, (VOpts) { .credit = 1 });
    assert_shm_screen(v, 720, 400, 0xa8a8a8);
    qtest_writew(qts, PCI_MEMORY(0xb8000), 0x1720);
    assert_shm_screen(v, 720, 400, 0x0000a8);

    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00112233);
    reg_write(qts, 0x22c, 0x50 << 16 | 0x50);       /* CRTC_PITCH */
    reg_write(qts, 0x200, (640 / 8 - 1) << 16);
    reg_write(qts, 0x208, (480 - 1) << 16);
    reg_write(qts, R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8);
    assert_shm_screen(v, 640, 480, 0x112233);

    reg_write(qts, R_CRTC_GEN_CNTL, 0);
    assert_shm_screen(v, 720, 400, 0x0000a8);
    v_close(v);
    qtest_quit(qts);
    g_unlink(sock);
    g_rmdir(dir);
}

/* Request head 0 with no forced sample and step frames until one arrives. */
static bool step_for_frame(QTestState *qts, Viewer *v, uint64_t seen, VFrame *f,
                           int frames)
{
    v_request(v, 0, DSHM_REQ_FRAME, seen, 0, 0);
    while (frames--) {
        qtest_clock_step(qts, 16666667);
        if (v_frame(v, f, 50)) {
            return true;
        }
    }
    return false;
}

/* A viewer alone follows a native mode, and hears nothing while it stands. */
static void test_native_mode_on_display_shm(void)
{
    static const uint32_t mode[][2] = {
        { 0x200, (1344 / 8 - 1) | (1024 / 8 - 1) << 16 },
        { 0x208, (806 - 1) | (768 - 1) << 16 },
        { 0x22c, 0x80 },
        { 0x8, 3 << 8 | 0x80 | 3 }, { 0xc, 27 << 18 },
        { 0x8, 3 << 8 | 0x80 | 7 }, { 0xc, 2 << 16 | 260 },
        { R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8 },
    };
    g_autofree char *dir = g_dir_make_tmp("ati-r300-live-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *extra = g_strdup_printf("-display none "
                                             "-device display-shm,path=%s",
                                             sock);
    QTestState *qts = start_with(extra, NULL, NULL);
    uint64_t seen;
    Viewer *v;
    VFrame f;

    /* The retrace runs on virtual time, which stands while stopped. */
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    enable(qts);
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00112233);
    for (unsigned i = 0; i < ARRAY_SIZE(mode); i++) {
        reg_write(qts, mode[i][0], mode[i][1]);
    }
    v = v_open(sock, (VOpts) { .credit = 1 });
    for (int i = 0; i < 1000 && v->head[0].width != 1024; i++) {
        v_pump(v, 10);
    }
    g_assert_true(step_for_frame(qts, v, 0, &f, 20));
    g_assert_cmphex(v_px(v, &f, 0, 0), ==, 0x112233);
    seen = f.serial;
    v_release(v, &f);

    g_assert_false(step_for_frame(qts, v, seen, &f, 5));

    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00445566);
    g_assert_true(step_for_frame(qts, v, seen, &f, 20));
    g_assert_cmphex(v_px(v, &f, 0, 0), ==, 0x445566);
    seen = f.serial;
    v_release(v, &f);

    /* Long still, so it is no longer looked at on every retrace. */
    g_assert_false(step_for_frame(qts, v, seen, &f, 25));
    qtest_writel(qts, PCI_MEMORY(BAR0_PCI), 0x00778899);
    g_assert_false(step_for_frame(qts, v, seen, &f, 2));
    g_assert_true(step_for_frame(qts, v, seen, &f, 20));
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
    g_unlink(sock);
    g_rmdir(dir);
}

/*
 * The guest's hardware cursor is where each head steers a viewer's pointer
 * to: the image's corner, less the part of it that is past the screen's top
 * left, while the head's cursor enable bit is set. The test head is head 0
 * and the card's two heads follow it.
 */
static void test_cursor_is_reported(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-cursor-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    QTestState *qts = qtest_initf("-M none -cpu R10000 -S -display none "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ati-r300,bus=pic-head-0.0,addr=%d "
        "-device display-shm,path=%s,x-test=on", SLOT, sock);
    Viewer *v;
    const uint8_t *blk;

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/pic", 0, BASE);
    enable(qts);
    /* The second head exists once the guest has used CRTC2. */
    reg_write(qts, 0x3f8, 1 << 25);
    v = v_open(sock, (VOpts) { .credit = 1, .test = true, .steer = true,
                               .features = DSHM_FEAT_INPUT });
    /* CRTC2's head may be announced late. The wait is bounded by pump count. */
    for (int i = 0; i < 1000 && !v->head[2].present; i++) {
        v_pump(v, 10);
    }
    for (unsigned h = 1; h <= 2; h++) {
        g_assert_true(v->head[h].present);
        g_assert_cmpuint(v->head[h].pointer_mode, ==, DSHM_POINTER_STEERED);
    }
    blk = v->state + v->steer_block_off + 32;

    /* A position with the cursor off reports nothing. */
    reg_write(qts, 0x264, CUR_LOCK | 100u << 16 | 50);
    reg_write(qts, 0x268, CUR_LOCK);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    reg_write(qts, 0x50, CRTC_CUR_EN);
    assert_cursor_reported(v, 1, 100, 50);

    /* Past the top left: position 0 with the image's first 7 columns cut. */
    reg_write(qts, 0x268, CUR_LOCK | 7u << 16 | 3);
    reg_write(qts, 0x264, CUR_LOCK);
    assert_cursor_reported(v, 1, -7, -3);

    /* The second head has its own cursor registers and enable. */
    reg_write(qts, 0x364, CUR_LOCK | 640u << 16 | 480);
    reg_write(qts, 0x368, CUR_LOCK);
    reg_write(qts, 0x3f8, CRTC_CUR_EN);
    assert_cursor_reported(v, 2, 640, 480);
    assert_cursor_reported(v, 1, -7, -3);

    /* Clearing a head's enable tells the viewer there is no cursor there. */
    reg_write(qts, 0x50, 0);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    assert_cursor_reported(v, 2, 640, 480);
    v_close(v);
    qtest_quit(qts);
    unlink(sock);
    rmdir(dir);
}

/* A card loaded with CRTC2 on has its head, with no register write. */
static void test_second_head_migrates(void)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-migrate-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *file = g_build_filename(dir, "migrate.bin", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", file);
    g_autofree char *args = g_strdup_printf(
        "-device display-shm,path=%s -incoming %s", sock, uri);
    QTestState *from = start(NULL, NULL), *to;
    bool got = false;
    VFrame f;
    Viewer *v;

    enable(from);
    reg_write(from, 0x32c, 0x80);
    reg_write(from, 0x300, (1344 / 8 - 1) | (1024 / 8 - 1) << 16);
    reg_write(from, 0x308, (806 - 1) | (768 - 1) << 16);
    reg_write(from, 0x3f8, 1 << 25 | 1 << 24 | 6 << 8);
    qtest_qmp_assert_success(from, "{'execute': 'stop'}");
    sgi_migrate_stopped(from, uri);
    qtest_quit(from);

    to = start_with(args, NULL, NULL);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");
    v = v_open(sock, (VOpts) { .credit = 1 });
    for (int i = 0; i < 1000 && v->head[1].width != 1024; i++) {
        v_pump(v, 10);
    }
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[1].width, ==, 1024);
    v_request(v, 1, 1, 0, 0, 0);
    for (int i = 0; i < 50 && !(got = v_frame(v, &f, 100)); i++) {
        qtest_clock_step(to, 17 * 1000 * 1000);
    }
    g_assert_true(got);
    g_assert_cmpuint(f.head, ==, 1);
    v_close(v);
    qtest_quit(to);
    unlink(sock);
    unlink(file);
    rmdir(dir);
}

/* The board publishes the refresh the guest programs, not just the size. */
static void test_refresh_is_published(void)
{
    static const uint32_t mode[][2] = {
        { 0x200, (1344 / 8 - 1) | (1024 / 8 - 1) << 16 },
        { 0x208, (806 - 1) | (768 - 1) << 16 },
        { 0x22c, 0x80 },
        { 0x8, 3 << 8 | 0x80 | 3 }, { 0xc, 27 << 18 },
        { 0x8, 3 << 8 | 0x80 | 7 }, { 0xc, 2 << 16 | 260 },
        { R_CRTC_GEN_CNTL, 1 << 25 | 1 << 24 | 6 << 8 },
    };
    g_autofree char *dir = g_dir_make_tmp("ati-r300-refresh-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    QTestState *qts = qtest_initf("-M none -cpu R10000 -S -display none "
        "-device sgi-xio-test-target,id=fabric,size=65536 "
        "-device sgi-pic,id=pic,test-fixture=on,"
        "target-0=/machine/peripheral/fabric/fabric.ram[0] "
        "-device ati-r300,bus=pic-head-0.0,addr=%d,id=card "
        "-device display-shm,path=%s,x-test=on", SLOT, sock);
    Viewer *v;

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/pic", 0, BASE);
    enable(qts);
    v = v_open(sock, (VOpts) { .credit = 1, .test = true });
    for (unsigned i = 0; i < ARRAY_SIZE(mode); i++) {
        reg_write(qts, mode[i][0], mode[i][1]);
    }
    qtest_qmp_assert_success(qts,
        "{'execute':'screendump','arguments':{'filename':%s,"
        "'device':'card','head':0}}", path);
    v_stats(v);
    /* 65 MHz over 1344 by 806 clocks, in mHz. */
    g_assert_cmpuint(v->head[1].width, ==, 1024);
    g_assert_cmpuint(v->head[1].mhz, ==, 60003);
    v_close(v);
    qtest_quit(qts);
    unlink(path);
    unlink(sock);
    rmdir(dir);
}
#endif

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
#ifdef CONFIG_LINUX
    /* Lavapipe or SGI_GPU=software promises an adapter: fail, do not skip. */
    qtest_gpu_software_default();
    if (!g_strcmp0(g_getenv("SGI_GPU"), "software")) {
        g_setenv("QEMU_TEST_REQUIRE_GPU", "1", false);
    }
#endif
    qtest_add_func("ati-r300/identity", test_identity);
    qtest_add_func("ati-r300/io-ports", test_io_ports);
    qtest_add_func("ati-r300/ring-dma-swap", test_ring_dma_swap);
    qtest_add_func("ati-r300/secondary-function", test_secondary);
    qtest_add_func("ati-r300/r420", test_r420);
    qtest_add_func("ati-r300/agp", test_agp);
    qtest_add_func("ati-r300/gpu-refused", test_gpu_refused);
    qtest_add_func("ati-r300/gpu-start", test_gpu_start);
    qtest_add_func("ati-r300/gpu-2d-faults", test_gpu_2d_faults);
#ifndef _WIN32
    qtest_add_func("ati-r300/gpu-draw-faults", test_gpu_draw_faults);
    qtest_add_func("ati-r300/gpu-migration-refused",
                   test_gpu_migration_refused);
    qtest_add_func("ati-r300/gpu-incoming-postcopy-refused",
                   test_gpu_incoming_postcopy_refused);
    qtest_add_func("ati-r300/gpu-reset-under-a-screendump",
                   test_gpu_reset_under_a_screendump);
    qtest_add_func("ati-r300/gpu-fence-ahead-under-a-screendump",
                   test_gpu_fence_ahead_under_a_screendump);
    qtest_add_func("ati-r300/gpu-fence-behind-under-a-screendump",
                   test_gpu_fence_behind_under_a_screendump);
#endif
    qtest_add_func("ati-r300/gpu-kernel-refused", test_gpu_kernel_refused);
    qtest_add_func("ati-r300/gpu-realize-refused", test_gpu_realize_refused);
    qtest_add_func("ati-r300/gpu-drawn-reads", test_gpu_drawn_reads);
    qtest_add_func("ati-r300/gpu-screendump-collects",
                   test_gpu_screendump_collects);
    qtest_add_func("ati-r300/gpu-fence-waits-for-flush",
                   test_gpu_fence_waits_for_flush);
    qtest_add_func("ati-r300/gpu-fence-ahead-of-a-trap",
                   test_gpu_fence_ahead_of_a_trap);
    qtest_add_func("ati-r300/gpu-tap-is-a-retrace-behind",
                   test_gpu_tap_is_a_retrace_behind);
    qtest_add_func("ati-r300/gpu-dac-crc-waits-for-a-collect",
                   test_gpu_dac_crc_waits_for_a_collect);
    qtest_add_func("ati-r300/2d-dp-cntl-tiling", test_2d_dp_cntl_tiles_source);
    qtest_add_func("ati-r300/2d-default-at-gmc-write",
                   test_2d_default_at_gmc_write);
    qtest_add_func("ati-r300/2d-micro-tiled-source",
                   test_2d_micro_tiled_source);
    qtest_add_func("ati-r300/2d-reg-1700", test_2d_reg_1700);
    qtest_add_func("ati-r300/vga-posted", test_vga_posted);
    qtest_add_func("ati-r300/vga-text-screen", test_vga_text_screen);
    qtest_add_func("ati-r300/romfile", test_romfile);
    qtest_add_func("ati-r300/rom-init-replay", test_rom_init_replay);
    qtest_add_func("ati-r300/head-timing", test_head_timing);
    qtest_add_func("ati-r300/indexed-head-timing", test_indexed_head_timing);
    qtest_add_func("ati-r300/aperture-surface", test_aperture_surface);
    qtest_add_func("ati-r300/macro-switch", test_macro_switch);
    qtest_add_func("ati-r300/monitor-pad", test_monitor_pad);
    qtest_add_func("ati-r300/monitor-registers", test_monitor_registers);
    qtest_add_func("ati-r300/scanout-linux-mode", test_scanout_of_a_linux_mode);
    qtest_add_func("ati-r300/first-mode-is-not-a-refresh",
                   test_first_mode_is_not_a_refresh);
#ifndef _WIN32
    qtest_add_func("ati-r300/refresh-published", test_refresh_is_published);
#endif
    qtest_add_func("ati-r300/store-doorbell-draw-order",
                   test_store_doorbell_draw_order);
    qtest_add_func("ati-r300/draw-adds-no-pages-to-the-next-collect",
                   test_draw_adds_no_pages_to_the_next_collect);
#ifndef _WIN32
    qtest_add_func("ati-r300/vga-text-on-display-shm",
                   test_vga_text_on_display_shm);
    qtest_add_func("ati-r300/native-mode-on-display-shm",
                   test_native_mode_on_display_shm);
    qtest_add_func("ati-r300/cursor-is-reported", test_cursor_is_reported);
    qtest_add_func("ati-r300/second-head-migrates",
                   test_second_head_migrates);
#endif
    return g_test_run();
}
