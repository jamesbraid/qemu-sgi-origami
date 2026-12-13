/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Graphics-free Octane profile: synthetic RAM and CFI01 boot flash. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "hw/core/clock.h"
#include "libqtest.h"
#include "memtx.h"
#include "sgi-migrate.h"
#include "sgi-launch.h"
#include "sgi-wait.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"

#include <sys/socket.h>
#include <netinet/in.h>

#define HEART 0x0ff00000ULL
#define XBOW 0x10000000ULL
#define HEART_WIDGET 0x18000000ULL
#define BRIDGE 0x1f000000ULL
#define OCTANE_LONG_BRIDGE (15ULL << 36)
#define FLASH (BRIDGE + 0xc00000)
#define MPCONF 0x600ULL
#define FLASH_SELECT_SIZE 0x200000
#define FLASH_WRITE_EN (1u << 31)
#define RAM 0x20000000ULL
#define LOW_RAM_SIZE 0x4000
#define LOW_RAM_HALF 0x2000
#define LOW_RAM_TEST 0x600000ULL
#define HIGH_GUARD RAM
#define HIGH_RAM (RAM + 0x4000)
#define ATTR0 (1ULL << 40)
#define UNIT 0x02000000ULL
#define BANK0 0x80030000U
#define OCTANE2_BANK0 0x80070000U
#define WIDE 0x80070000U
#define CFG(slot) (BRIDGE + 0x020000 + (slot) * 0x1000)
#define BRIDGE_NIC (BRIDGE + 0x0b4)
#define IOC3 (BRIDGE + 0x600000)
#define IOC3_MICROLAN (IOC3 + 0x30)
#define IOC3_PIN_CONTROL_SET (IOC3 + 0x34)
#define IOC3_PIN_DATA (IOC3 + 0x3c)
#define IOC3_PIN_REG(n) (IOC3 + 0x40 + 4 * (n))
#define IOC3_ENET_MII_DATA_R (IOC3 + 0x14c)
#define IOC3_ENET_MII_CONTROL (IOC3 + 0x148)
#define IOC3_ENET_MAC_CONTROL (IOC3 + 0x0f0)
#define IOC3_ENET_INT_STATUS (IOC3 + 0x0f4)
#define IOC3_ENET_INT_ENABLE (IOC3 + 0x0f8)
#define IOC3_INT_STATUS (IOC3 + 0x1c)
#define IOC3_INT_ENABLE_SET (IOC3 + 0x20)
#define IOC3_KBC_KBD_RECEIVE (IOC3 + 0x0a0)
#define IOC3_ENET_RX_RING_LO (IOC3 + 0x104)
#define IOC3_ENET_RX_CONSUME (IOC3 + 0x10c)
#define IOC3_ENET_RX_PRODUCE (IOC3 + 0x110)
#define IOC3_ENET_RX_TIMER (IOC3 + 0x114)
#define IOC3_ENET_TX_RING_LO (IOC3 + 0x12c)
#define IOC3_ENET_TX_CONSUME (IOC3 + 0x130)
#define IOC3_ENET_TX_PRODUCE (IOC3 + 0x134)
#define IOC3_PAR_BUFFER_LO_A (IOC3 + 0x084)
#define IOC3_PAR_COUNT_A (IOC3 + 0x088)
#define IOC3_PAR_ECP_DATA (IOC3 + 0x20150)
#define IOC3_PAR_ECP_STATUS (IOC3 + 0x20151)
#define IOC3_PAR_ECP_FIFO (IOC3 + 0x20158)
#define IOC3_PAR_ECP_CONFIG_B (IOC3 + 0x20159)
#define IOC3_PAR_ECP_EXTENDED (IOC3 + 0x2015a)
#define IOC3_KBC_KBD_RECEIVE (IOC3 + 0x0a0)
#define IOC3_INT_KEYBOARD (1u << 22)
#define RTC_INDEX (IOC3 + 0xa0000)
#define RTC_DATA (IOC3 + 0xc0000)
#define UART_A (IOC3 + 0x20178)
#define UART_B (IOC3 + 0x20170)
#define IOC3_SERIAL_IRQ (1u << 6)
#define IOC3_INT_KEYBOARD (1u << 22)
#define IOC3_KBC_RX_VALID_2 (1u << 31)
#define RAD_BAR0 (BRIDGE + 0x700000)
#define RAD_PCI_BAR0 0x13000000u
#define RAD_PCI_ID 0x000510a9u
#define RAD_REVISION 0xc0u
#define RAD_PCI_STATUS 0x0480u
#define BRIDGE_REG(offset) (BRIDGE + (offset) + 4)
#define SUPERIO_PIN (1u << 4)
#define RAD_PIN (1u << 3)
#define SUPERIO_VECTOR (1u << 16)
#define SUPERIO_CAUSE 0x800u
#define ENET_PIN (1u << 2)
#define ENET_VECTOR (1u << 17)
#define ENET_INT_RX_TIMER (1u << 0)
#define ENET_INT_RX_THRESHOLD (1u << 1)
#define ENET_INT_TX_COMPLETE (1u << 22)
#define SCSI0_WINDOW (BRIDGE + 0x200000)
#define BRIDGE_SWAP_DIRECT (1u << 19)
/* Bridge reverses the two halfword lanes within each 32-bit PCI word. */
#define ISP_MAILBOX(n) (SCSI0_WINDOW + ((0x70 + 2 * (n)) ^ 2))
#define ISP_HOST_CMD (SCSI0_WINDOW + 0xc2)
#define ISP_MBOX_COMPLETE 0x4000
#define ISP_MBOX_HOST_ERROR 0x4002

static char *flash_path;

static QTestState *octane_start_image_args_mem(const char *image,
                                               const char *ram,
                                               const char *extra)
{
    g_autofree char *quoted = g_shell_quote(image);

    return qtest_initf(MEMTX_TEST_DEVICE
                       "-vga none -M octane -m %s -cpu R10000 -bios %s -S %s",
                       ram, quoted, extra);
}

static QTestState *octane_start_image_args(const char *image,
                                           const char *extra)
{
    return octane_start_image_args_mem(image, "128M", extra);
}

static QTestState *shared_octane_qts;
static QTestState *shared_octane2_qts;

static QTestState *octane_start_args_fresh_64(const char *extra)
{
    return octane_start_image_args_mem(flash_path, "64M", extra);
}

static QTestState *octane_start_args_fresh(const char *extra)
{
    return octane_start_image_args(flash_path, extra);
}

static QTestState *octane_start_fresh(void)
{
    return octane_start_args_fresh("");
}

static QTestState *octane_start_args(const char *extra)
{
    if (extra[0] == '\0') {
        if (!shared_octane_qts) {
            shared_octane_qts = octane_start_args_fresh("");
        } else {
            qtest_qmp_assert_success(shared_octane_qts, "{'execute':'stop'}");
            qtest_system_reset(shared_octane_qts);
        }
        return shared_octane_qts;
    }
    return octane_start_args_fresh_64(extra);
}

static QTestState *octane_start(void)
{
    return octane_start_args("");
}

static void octane_finish(QTestState *qts)
{
    if (qts != shared_octane_qts && qts != shared_octane2_qts) {
        qtest_quit(qts);
    }
}

static QTestState *octane_start_serial(int *sock)
{
    g_autofree char *quoted = g_shell_quote(flash_path);
    g_autofree char *args = g_strdup_printf(
        MEMTX_TEST_DEVICE "-vga none -M octane -m 64M -cpu R10000 "
        "-bios %s -S", quoted);

    return qtest_init_with_serial(args, sock);
}

/* Test-owned R12000 configuration, not measured Octane2 reset values. */
#define OCTANE2_CPU "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
    "reset-mode=0x1aa683"

static QTestState *octane2_start_args_mem(const char *ram, const char *extra)
{
    g_autofree char *quoted = g_shell_quote(flash_path);

    return qtest_initf(MEMTX_TEST_DEVICE "-vga none -M octane2 -m %s "
                       "-cpu " OCTANE2_CPU " -bios %s -S %s", ram, quoted,
                       extra);
}

static QTestState *octane2_start_args_fresh(const char *extra)
{
    return octane2_start_args_mem("256M", extra);
}

static QTestState *octane2_start_args(const char *extra)
{
    if (extra[0] == '\0') {
        if (!shared_octane2_qts) {
            shared_octane2_qts = octane2_start_args_fresh("");
        } else {
            qtest_qmp_assert_success(shared_octane2_qts, "{'execute':'stop'}");
            qtest_system_reset(shared_octane2_qts);
        }
        return shared_octane2_qts;
    }
    return octane2_start_args_mem("64M", extra);
}

static void octane_heart_identity_check(QTestState *qts, bool octane2)
{
    const uint32_t expected = octane2 ? 0x6c00106d : 0x4c00106d;
    uint64_t wide;
    uint32_t word;

    g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, expected);
    g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 4, &word), ==,
                     MEMTX_OK);
    g_assert_cmphex(word, ==, expected);
    g_assert_cmphex(word, ==, (uint32_t)wide);
    g_assert_cmphex(wide >> 32, ==, 0);
    g_assert_cmphex(word >> 28, ==, octane2 ? 6 : 4);
    g_assert_cmphex(word & 1, ==, 1);
    g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET + 8, &wide), ==,
                     MEMTX_OK);
    g_assert_cmphex(wide, ==, 0x60);
    g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 0xc, &word), ==,
                     MEMTX_OK);
    g_assert_cmphex(word, ==, 0x60);
}

static uint64_t octane_cpu_clock_period(QTestState *qts)
{
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine/cpu-refclk',"
        "'property':'qtest-clock-period'}}");

    return qdict_get_int(reply, "return");
}

static void test_cpu_clock(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    uint64_t expected = CLOCK_PERIOD_FROM_HZ(octane2 ? 360000000 :
                                              195000000);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    g_assert_cmpuint(octane_cpu_clock_period(qts), ==, expected);
    qtest_system_reset(qts);
    g_assert_cmpuint(octane_cpu_clock_period(qts), ==, expected);
    octane_finish(qts);
}

static void test_octane2_population(void)
{
    QTestState *qts = octane2_start_args("");
    uint32_t value;
    uint64_t missing;

    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, OCTANE2_BANK0);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 4), ==, 0x6c00106d);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x50000001);
    g_assert_cmpuint(memtx_readl(qts, BRIDGE + 4, &value), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, 0x1b000004, &value), !=, MEMTX_OK);
    g_assert_cmphex(qtest_readl(qts, CFG(0)), ==, 0x10201077);
    g_assert_cmphex(qtest_readl(qts, CFG(1)), ==, 0x10201077);
    g_assert_cmphex(qtest_readl(qts, CFG(2)), ==, 0x000310a9);
    g_assert_cmphex(qtest_readl(qts, CFG(3)), ==, RAD_PCI_ID);

    qtest_writeq(qts, HIGH_RAM, 0x0123456789abcdefULL);
    qtest_writeq(qts, RAM + 8 * UNIT - 8, 0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(qts, RAM + 8 * UNIT - 8), ==,
                    0xfedcba9876543210ULL);
    g_assert_cmpuint(memtx_readq(qts, RAM + 8 * UNIT, &missing), !=,
                     MEMTX_OK);
    qtest_writel(qts, HEART + 0x20, BANK0);
    g_assert_cmpuint(memtx_readq(qts, RAM + 4 * UNIT, &missing), !=,
                     MEMTX_OK);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, XBOW + 4), ==, 0x50000001);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, OCTANE2_BANK0);
    g_assert_cmphex(qtest_readq(qts, RAM + 8 * UNIT - 8), ==,
                    0xfedcba9876543210ULL);
    octane_finish(qts);
}

/*
 * x-heart-bank-wrap: base 0x1f0 decodes at 0 and HEART still answers over
 * the bank; off, nothing answers at 0x600000.
 */
static void test_heart_bank_wrap(gconstpointer data)
{
    bool wrap = GPOINTER_TO_INT(data);
    g_autofree char *quoted = g_shell_quote(flash_path);
    QTestState *qts = qtest_initf(MEMTX_TEST_DEVICE "-vga none -M octane%s "
        "-m 256M -cpu R10000 -bios %s -S", wrap ? ",x-heart-bank-wrap=on" : "",
        quoted);
    const uint32_t descriptor = OCTANE2_BANK0 | 0x1f0;
    uint32_t word;

    g_assert_cmpuint(memtx_readl(qts, LOW_RAM_TEST, &word), !=, MEMTX_OK);
    qtest_writel(qts, RAM + LOW_RAM_TEST, 0x01234567);
    qtest_writel(qts, HEART + 0x20, descriptor);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, descriptor);
    if (wrap) {
        g_assert_cmphex(qtest_readl(qts, LOW_RAM_TEST), ==, 0x01234567);
        qtest_writel(qts, LOW_RAM_TEST, 0x89abcdef);
        g_assert_cmphex(qtest_readl(qts, LOW_RAM_TEST), ==, 0x89abcdef);
        g_assert_cmpuint(memtx_readl(qts, RAM + LOW_RAM_TEST, &word), !=,
                         MEMTX_OK);
        /* HEART, not the bank, answers where the two overlap. */
        g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, descriptor);
    } else {
        g_assert_cmpuint(memtx_readl(qts, LOW_RAM_TEST, &word), !=, MEMTX_OK);
        g_assert_cmpuint(memtx_writel(qts, LOW_RAM_TEST, 1), !=, MEMTX_OK);
        g_assert_cmphex(qtest_readl(qts, (1ULL << 34) + LOW_RAM_TEST), ==,
                        0x01234567);
    }
    qtest_quit(qts);
}

/*
 * A bank wrapped to 0 replaces the 16 KiB alias of the bank at 0x20000000,
 * even when the alias belongs to a higher bank than the wrapped one.
 */
static void test_heart_bank_wrap_alias(void)
{
    g_autofree char *quoted = g_shell_quote(flash_path);
    QTestState *qts = qtest_initf(MEMTX_TEST_DEVICE "-vga none -M octane,"
        "x-heart-bank-wrap=on,bank0-size=134217728,bank1-size=134217728 "
        "-m 256M -cpu R10000 -bios %s -S", quoted);

    qtest_writel(qts, 0x100, 0x11111111);
    qtest_writel(qts, HEART + 0x20, BANK0 | 0x1f0);
    qtest_writel(qts, HEART + 0x24, BANK0);
    g_assert_cmphex(qtest_readl(qts, 0x100), ==, 0x11111111);
    qtest_writel(qts, HEART + 0x20, BANK0 | 4);
    g_assert_cmphex(qtest_readl(qts, 0x100), ==, 0);
    qtest_quit(qts);
}

/*
 * Revision 5 ("Crossbow 2.0") decodes the reset fences and the resource
 * lock the earlier revision leaves reserved (hw/misc/sgi-xbow.c). Existence
 * and the reset-to-0xff/reset-to-0 values are measured on the owner's
 * Octane2 (PROM Command Monitor reads, 2026-10-02); the fences' per-link
 * semantics and the lock's acquire/release behavior get their own coverage
 * in sn0-xbow-test.c against an isolated Crossbow.
 */
static void test_octane2_fences_and_lock(void)
{
    QTestState *qts = octane2_start_args("");
    uint32_t value;
    unsigned int link;

    g_assert_cmpuint(memtx_readl(qts, XBOW + 0x7c, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0xff);
    for (link = 0; link < 8; link++) {
        g_assert_cmpuint(memtx_readl(qts, XBOW + 0x84 + link * 8, &value),
                         ==, MEMTX_OK);
        g_assert_cmphex(value, ==, 0xff);
    }
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xc4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xcc, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);

    /* A fence write keeps only the low 8 bits; the rest are discarded. */
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0x7c, 0xaa55ff00), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0x7c, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);

    /* Clearing a link's own bit in its own fence and reading it back. */
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xbc, 0xf7), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xbc, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0xf7);

    /* A second acquire while locked is silently ignored. */
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xc4, 0x5a), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xc4, 0xa5), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xcc, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x5a);

    /* The release offset clears it unconditionally, discarding its data. */
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xcc, 0xff), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xc4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);

    /* A machine reset restores every fence to 0xff; the lock stays 0. */
    qtest_system_reset(qts);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0x7c, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0xff);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xbc, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0xff);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xc4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    octane_finish(qts);
}

static void test_memory_populations(void)
{
    struct OctaneMemoryCase {
        const char *machine;
        const char *options;
        unsigned size[4];
    };
    /*
     * The owner's guides' populations: Octane banks of 64 to 512 MiB in
     * any order, Octane2 banks of 64 MiB to 2 GiB largest first. -m alone
     * fills the fewest banks, largest first.
     */
    static const struct OctaneMemoryCase cases[] = {
        { "octane", "", { 128, 0, 0, 0 } },
        { "octane", ",bank0-size=67108864,bank1-size=67108864",
          { 64, 64, 0, 0 } },
        { "octane", "", { 512, 256, 0, 0 } },
        { "octane", "", { 512, 512, 512, 512 } },
        { "octane", ",bank0-size=67108864,bank1-size=536870912",
          { 64, 512, 0, 0 } },
        { "octane2", "", { 256, 0, 0, 0 } },
        { "octane2", ",bank0-size=134217728,bank1-size=134217728",
          { 128, 128, 0, 0 } },
        { "octane2", ",bank0-size=67108864,bank1-size=67108864,"
          "bank2-size=67108864,bank3-size=67108864",
          { 64, 64, 64, 64 } },
        { "octane2", "", { 1024, 512, 0, 0 } },
        { "octane2", "", { 2048, 1024, 0, 0 } },
        { "octane2", "", { 2048, 2048, 2048, 2048 } },
        { "octane2", ",bank0-size=1073741824,bank1-size=1073741824,"
          "bank2-size=268435456", { 1024, 1024, 256, 0 } },
    };
    g_autofree char *quoted = g_shell_quote(flash_path);

    for (unsigned n = 0; n < G_N_ELEMENTS(cases); n++) {
        const struct OctaneMemoryCase *test = &cases[n];
        const char *cpu = !strcmp(test->machine, "octane2") ?
            OCTANE2_CPU : "R10000";
        unsigned base = 0;
        unsigned total = test->size[0] + test->size[1] + test->size[2] +
                         test->size[3];

        /* Leave 2 GiB to 8 GiB populations to thorough mode. */
        if (total > 1536 && !g_test_slow()) {
            continue;
        }
        QTestState *qts = qtest_initf(MEMTX_TEST_DEVICE
                           "-M %s%s -m %uM -cpu %s -bios %s -S",
                                     test->machine, test->options, total,
                                     cpu, quoted);

        for (unsigned bank = 0; bank < 4; bank++) {
            unsigned size = test->size[bank];
            uint32_t descriptor = size ?
                0x80000000U | ((size / 32 - 1) << 16) | (base / 32) : 0;

            g_assert_cmphex(qtest_readl(qts, HEART + 0x20 + bank * 4), ==,
                            descriptor);
            if (size) {
                uint64_t first = 0x1020304050607080ULL + bank;
                uint64_t last = 0x8070605040302010ULL + bank;
                uint64_t start = base ? RAM + (uint64_t)base * MiB : HIGH_RAM;
                uint64_t end = RAM + (uint64_t)(base + size) * MiB - 8;

                qtest_writeq(qts, start, first);
                qtest_writeq(qts, end, last);
                base += size;
            }
        }
        base = 0;
        for (unsigned bank = 0; bank < 4; bank++) {
            if (test->size[bank]) {
                uint64_t start = base ? RAM + (uint64_t)base * MiB : HIGH_RAM;
                uint64_t end = RAM +
                    (uint64_t)(base + test->size[bank]) * MiB - 8;

                g_assert_cmphex(qtest_readq(qts, start), ==,
                                0x1020304050607080ULL + bank);
                g_assert_cmphex(qtest_readq(qts, end), ==,
                                0x8070605040302010ULL + bank);
                base += test->size[bank];
            }
        }
        g_assert_cmpuint(base, ==, total);
        {
            uint64_t missing;

            g_assert_cmpuint(memtx_readq(qts, RAM + (uint64_t)base * MiB,
                                            &missing), !=, MEMTX_OK);
        }
        base = 0;
        for (unsigned bank = 0; bank < 4; bank++) {
            uint64_t missing;
            uint64_t start = base ? RAM + (uint64_t)base * MiB : HIGH_RAM;

            qtest_writel(qts, HEART + 0x20 + bank * 4, 0);
            g_assert_cmphex(qtest_readl(qts, HEART + 0x20 + bank * 4), ==, 0);
            if (test->size[bank]) {
                g_assert_cmpuint(memtx_readq(qts, start, &missing), !=,
                                 MEMTX_OK);
            }
            base += test->size[bank];
        }
        qtest_system_reset(qts);
        for (unsigned bank = 0, offset = 0; bank < 4; bank++) {
            unsigned size = test->size[bank];
            uint32_t descriptor = size ?
                0x80000000U | ((size / 32 - 1) << 16) | (offset / 32) : 0;

            g_assert_cmphex(qtest_readl(qts, HEART + 0x20 + bank * 4), ==,
                            descriptor);
            if (size) {
                uint64_t start = offset ?
                    RAM + (uint64_t)offset * MiB : HIGH_RAM;
                uint64_t end = RAM + (uint64_t)(offset + size) * MiB - 8;

                g_assert_cmphex(qtest_readq(qts, start), ==,
                                0x1020304050607080ULL + bank);
                g_assert_cmphex(qtest_readq(qts, end), ==,
                                0x8070605040302010ULL + bank);
            }
            offset += size;
        }
        qtest_quit(qts);
    }
}

static void test_memory_population_rejections(void)
{
    static const struct {
        const char *machine;
        const char *ram;
        const char *error;
    } cases[] = {
        { "octane,bank0-size=67108864,bank2-size=67108864", "128M",
          "octane unsupported HEART bank population: banks take 64, 128, "
          "256 or 512 MiB and fill from bank 0 without a gap" },
        { "octane,bank0-size=134217728,bank1-size=67108864", "128M",
          "octane HEART banks hold 192 MiB, but the machine's memory "
          "(-m) is 128 MiB" },
        { "octane,bank0-size=1073741824", "1G",
          "octane unsupported HEART bank population" },
        { "octane", "4G",
          "octane cannot make 4096 MiB of RAM from one to four banks of 64, "
          "128, 256 or 512 MiB filled from bank 0" },
        { "octane2,bank0-size=134217728,bank1-size=67108864,"
          "bank2-size=67108864", "512M",
          "octane2 HEART banks hold 256 MiB, but the machine's memory "
          "(-m) is 512 MiB" },
        { "octane2,bank0-size=67108864,bank1-size=67108864,"
          "bank2-size=67108864,bank3-size=67108864", "128M",
          "octane2 HEART banks hold 256 MiB, but the machine's memory "
          "(-m) is 128 MiB" },
        { "octane2,bank0-size=536870912,bank1-size=1073741824", "1536M",
          "octane2 unsupported HEART bank population: banks take 64, 128, "
          "256, 512, 1024 or 2048 MiB and fill from bank 0 without a gap, "
          "largest first" },
        { "octane2", "100M",
          "octane2 cannot make 100 MiB of RAM" },
        { "octane2", "8256M",
          "octane2 cannot make 8256 MiB of RAM from one to four banks of 64, "
          "128, 256, 512, 1024 or 2048 MiB filled from bank 0, largest "
          "first" },
        { "octane2", "4800M",
          "octane2 cannot make 4800 MiB of RAM" },
    };

    for (unsigned n = 0; n < G_N_ELEMENTS(cases); n++) {
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M", cases[n].machine,
            "-m", cases[n].ram, "-display", "none", "-accel", "qtest", NULL
        };
        g_autofree char *error_output = NULL;
        int status;

        g_assert_true(sgi_spawn_refused((char **)args, 0, NULL, &error_output,
                                        &status, NULL));
        g_assert_false(g_spawn_check_exit_status(status, NULL));
        g_assert_nonnull(strstr(error_output, cases[n].error));
    }
}

static bool octane_onewire_slot(QTestState *qts, uint64_t master,
                                unsigned int pulse, unsigned int sample)
{
    uint32_t command = (pulse << 10) | (sample << 2);
    uint32_t result;

    if (master == HEART + 0xb8) {
        qtest_writeq(qts, master, command);
    } else {
        qtest_writel(qts, master, command);
    }
    if (master == HEART + 0xb8 || master == HEART + 0xbc) {
        qtest_clock_step(qts, (pulse + sample) * 1000);
    }
    result = master == HEART + 0xb8 ? qtest_readq(qts, master) :
        qtest_readl(qts, master);
    g_assert_cmphex(result & 2, ==, 2);
    return result & 1;
}

static void octane_onewire_write_byte(QTestState *qts, uint64_t master,
                                      uint8_t value)
{
    for (unsigned int bit = 0; bit < 8; bit++) {
        octane_onewire_slot(qts, master, value & (1u << bit) ? 6 : 80,
                            value & (1u << bit) ? 13 : 30);
    }
}

static uint8_t octane_onewire_read_byte(QTestState *qts, uint64_t master)
{
    uint8_t value = 0;

    for (unsigned int bit = 0; bit < 8; bit++) {
        value |= octane_onewire_slot(qts, master, 6, 13) << bit;
    }
    return value;
}


typedef struct OctaneBoardIdentity {
    uint64_t master;
    uint64_t rom;
    const char *barcode;
    const char *part;
    const char *revision;
    const char *name;
} OctaneBoardIdentity;

/*
 * Reviewed virtual identities; the ROM serials and barcodes are marked
 * synthetic ones, each barcode space-padded to its ten-character field.
 */
static const OctaneBoardIdentity octane_board_identities[2][4] = {
    {
        { HEART + 0xb8, 0x6851454d5555000bULL, "EMUU00    ",
          "030-0888-004", "B", "PM10" },
        { BRIDGE_NIC, 0x6451454d554e000bULL, "EMUN00    ",
          "030-0887-003", "F", "IP30" },
        { IOC3_MICROLAN, 0x5a51454d5546000bULL, "EMUF00    ",
          "030-0891-003", "A", "FP1" },
        { IOC3_MICROLAN, 0xf451454d5553000bULL, "EMUS00    ",
          "060-0028-003", "A", "PWR.SPPLY.SR" },
    }, {
        { HEART + 0xb8, 0x6851454d5555000bULL, "EMUU00    ",
          "030-1590-002", "B", "PM10360MHZ" },
        { BRIDGE_NIC, 0x6451454d554e000bULL, "EMUN00    ",
          "030-1467-001", "B", "IP30" },
        { IOC3_MICROLAN, 0x5a51454d5546000bULL, "EMUF00    ",
          "030-0891-003", "H", "FP1" },
        { IOC3_MICROLAN, 0xf451454d5553000bULL, "EMUS00    ",
          "060-0035-002", "A", "PWR.SPPLY.ER" },
    },
};

static uint8_t octane_crc8(const uint8_t *bytes, size_t size)
{
    uint8_t crc = 0;

    for (size_t i = 0; i < size; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (crc & 1 ? 0x8c : 0);
        }
    }
    return crc;
}

static uint16_t octane_crc16(const uint8_t *bytes, size_t size)
{
    uint16_t crc = 0;

    for (size_t i = 0; i < size; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (crc & 1 ? 0xa001 : 0);
        }
    }
    return crc;
}

static void octane_identity_map(QTestState *qts)
{
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, IOC3_PIN_CONTROL_SET, 1u << 21);
}

static unsigned octane_onewire_search(QTestState *qts, uint64_t master,
                                      uint64_t found[3])
{
    unsigned count = 0, last = 0;
    uint64_t previous = 0;

    do {
        uint64_t rom = 0;
        unsigned next = 0;
        uint8_t bytes[8];

        g_assert_false(octane_onewire_slot(qts, master, 520, 65));
        octane_onewire_write_byte(qts, master, 0xf0);
        for (unsigned i = 1; i <= 64; i++) {
            bool bit = octane_onewire_slot(qts, master, 6, 13);
            bool inverse = octane_onewire_slot(qts, master, 6, 13);
            bool direction;

            g_assert_false(bit && inverse);
            if (bit != inverse) {
                direction = bit;
            } else {
                direction = i < last ? (previous >> (i - 1)) & 1 : i == last;
                if (!direction) {
                    next = i;
                }
            }
            rom |= (uint64_t)direction << (i - 1);
            octane_onewire_slot(qts, master, direction ? 6 : 80,
                                direction ? 110 : 30);
        }
        g_assert_cmpuint(count, <, 3);
        found[count++] = rom;
        previous = rom;
        last = next;
        stq_le_p(bytes, rom);
        g_assert_cmphex(octane_crc8(bytes, sizeof(bytes)), ==, 0);
    } while (last);

    return count;
}

static void octane_onewire_address(QTestState *qts, uint64_t master,
                                   uint64_t rom, uint8_t cmd, uint16_t addr)
{
    g_assert_false(octane_onewire_slot(qts, master, 520, 65));
    octane_onewire_write_byte(qts, master, 0x55);
    for (unsigned i = 0; i < 8; i++) {
        octane_onewire_write_byte(qts, master, rom >> (8 * i));
    }
    octane_onewire_write_byte(qts, master, cmd);
    octane_onewire_write_byte(qts, master, addr);
    octane_onewire_write_byte(qts, master, addr >> 8);
}

static void octane_onewire_read(QTestState *qts, uint64_t master,
                                uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        bytes[i] = octane_onewire_read_byte(qts, master);
    }
}

static void octane_identity_check(const OctaneBoardIdentity *want,
                                  const uint8_t page[64])
{
    char part[13];
    char revision[5];
    char name[15];

    g_assert_cmphex(page[0], ==, 1);
    g_assert_cmpmem(page + 1, 10, want->barcode, 10);
    for (unsigned i = 11; i < 21; i++) {
        g_assert_cmphex(page[i], ==, ' ');
    }
    for (unsigned i = 32; i < 35; i++) {
        g_assert_cmphex(page[i], ==, ' ');
    }
    memcpy(part, page + 21, 9);
    memcpy(part + 9, page + 35, 3);
    part[12] = 0;
    memcpy(revision, page + 38, 4);
    revision[4] = 0;
    memcpy(name, page + 48, 14);
    name[14] = 0;
    g_assert_cmpstr(part, ==, want->part);
    g_assert_cmpstr(g_strchomp(revision), ==, want->revision);
    g_assert_cmpstr(g_strchomp(name), ==, want->name);
    for (unsigned i = 42; i < 48; i++) {
        g_assert_cmphex(page[i], ==, 0xff);
    }
    g_assert_cmphex(octane_crc16(page, 32), ==, 0xb001);
    g_assert_cmphex(octane_crc16(page + 32, 32), ==, 0xb001);
}

static void octane_identity_read(QTestState *qts,
                                 const OctaneBoardIdentity *want)
{
    uint8_t page[80];
    uint8_t status[13] = { 0xaa, 0x00, 0x01 };
    uint8_t extended[37];
    uint8_t tail[7] = { 0xf0, 0xfe, 0x07 };

    octane_onewire_address(qts, want->master, want->rom, 0xaa, 0x100);
    for (unsigned i = 0; i < 8; i++) {
        octane_onewire_read(qts, want->master, status + 3, 10);
        for (unsigned j = 3; j < 11; j++) {
            g_assert_cmphex(status[j], ==, 0xff);
        }
        g_assert_cmphex(octane_crc16(status + (i ? 3 : 0),
                                    i ? 10 : 13), ==, 0xb001);
    }

    octane_onewire_address(qts, want->master, want->rom, 0xf0, 0);
    octane_onewire_read(qts, want->master, page, sizeof(page));
    octane_identity_check(want, page);
    for (unsigned i = 64; i < sizeof(page); i++) {
        g_assert_cmphex(page[i], ==, 0xff);
    }

    /* The terminal F0 check is distinct from the two stored page checks. */
    octane_onewire_address(qts, want->master, want->rom, 0xf0, 0x7fe);
    octane_onewire_read(qts, want->master, tail + 3, 4);
    g_assert_cmphex(tail[3], ==, 0xff);
    g_assert_cmphex(tail[4], ==, 0xff);
    g_assert_cmphex(octane_crc16(tail, sizeof(tail)), ==, 0xb001);
    g_assert_cmphex(octane_onewire_read_byte(qts, want->master), ==, 0xff);

    octane_onewire_address(qts, want->master, want->rom, 0xa5, 0);
    for (unsigned i = 0; i < 2; i++) {
        uint8_t header[6] = { 0xa5, 0, 0 };

        octane_onewire_read(qts, want->master, header + 3, 3);
        g_assert_cmphex(header[3], ==, 0xff);
        g_assert_cmphex(octane_crc16(header + (i ? 3 : 0),
                                    i ? 3 : 6), ==, 0xb001);
        octane_onewire_read(qts, want->master, extended, 34);
        g_assert_cmpmem(extended, 32, page + 32 * i, 32);
        g_assert_cmphex(octane_crc16(extended, 34), ==, 0xb001);
    }
}

static void test_board_identities(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    const OctaneBoardIdentity *boards = octane_board_identities[octane2];
    QTestState *qts = octane2 ?
        octane2_start_args("-M octane2,mac=08:00:69:12:34:56 "
                           "-nic user,mac=08:00:69:12:34:56") :
        octane_start_args("-M octane,mac=08:00:69:12:34:56 "
                           "-nic user,mac=08:00:69:12:34:56");
    uint64_t found[3], ethernet = 0;
    uint8_t reply[3][64], broadcast[64];
    OctaneBoardIdentity low = boards[0];

    octane_identity_map(qts);
    for (unsigned bus = 0; bus < 3; bus++) {
        unsigned count = octane_onewire_search(qts, boards[bus].master, found);

        g_assert_cmpuint(count, ==, bus == 2 ? 3 : 1);
        for (unsigned i = 0; i < count; i++) {
            if (bus == 2 && (found[i] & 0xff) == 0x91) {
                ethernet = found[i];
                g_assert_cmphex((ethernet >> 8) & 0xffffffffffffULL, ==,
                                0x5e7454d55000ULL);
            } else {
                bool matched = false;

                for (unsigned j = bus; j < (bus == 2 ? 4 : bus + 1); j++) {
                    matched |= found[i] == boards[j].rom;
                }
                g_assert_true(matched);
            }
            for (unsigned j = 0; j < i; j++) {
                g_assert_cmphex(found[j], !=, found[i]);
            }
        }
    }
    g_assert_cmphex(ethernet, !=, 0);
    for (unsigned i = 0; i < 4; i++) {
        uint8_t silence[8];

        octane_identity_read(qts, &boards[i]);
        octane_onewire_address(qts, boards[i].master,
                               boards[i].rom ^ (1ULL << 63), 0xf0, 0);
        octane_onewire_read(qts, boards[i].master, silence, sizeof(silence));
        for (unsigned j = 0; j < sizeof(silence); j++) {
            g_assert_cmphex(silence[j], ==, 0xff);
        }
    }
    /* The low-word firmware path reaches the same HEART responder. */
    low.master = HEART + 0xbc;
    octane_identity_read(qts, &low);

    for (unsigned i = 0; i < 3; i++) {
        octane_onewire_address(qts, IOC3_MICROLAN,
                               i == 2 ? ethernet : boards[2 + i].rom, 0xf0, 0);
        octane_onewire_read(qts, IOC3_MICROLAN, reply[i], sizeof(reply[i]));
    }
    g_assert_cmpint(memcmp(reply[0], reply[1], sizeof(reply[0])), !=, 0);
    g_assert_false(octane_onewire_slot(qts, IOC3_MICROLAN, 520, 65));
    octane_onewire_write_byte(qts, IOC3_MICROLAN, 0xcc);
    octane_onewire_write_byte(qts, IOC3_MICROLAN, 0xf0);
    octane_onewire_write_byte(qts, IOC3_MICROLAN, 0);
    octane_onewire_write_byte(qts, IOC3_MICROLAN, 0);
    octane_onewire_read(qts, IOC3_MICROLAN, broadcast, sizeof(broadcast));
    for (unsigned i = 0; i < sizeof(broadcast); i++) {
        g_assert_cmphex(broadcast[i], ==,
                        reply[0][i] & reply[1][i] & reply[2][i]);
    }
    g_assert_cmpuint(octane_onewire_search(qts, IOC3_MICROLAN, found), ==, 3);
    octane_identity_read(qts, &boards[3]);
    qtest_system_reset(qts);
    octane_identity_map(qts);
    for (unsigned i = 0; i < 4; i++) {
        octane_identity_read(qts, &boards[i]);
    }
    octane_finish(qts);
}

/* With -smp 2 the processor record is the catalogue's two-processor module. */
static void test_dual_module_identity(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    OctaneBoardIdentity module = octane_board_identities[octane2][0];
    QTestState *qts = octane2 ? octane2_start_args("-smp 2") :
        octane_start_args("-smp 2");

    module.name = octane2 ? "PM20360MHZ" : "PM20";
    module.part = octane2 ? "030-1591-001" : "030-0890-003";
    module.revision = octane2 ? "B" : "D";
    octane_identity_map(qts);
    octane_identity_read(qts, &module);
    octane_finish(qts);
}

static void test_board_identity_migration(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    const OctaneBoardIdentity *boards = octane_board_identities[octane2];
    g_autoptr(GError) error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("octane-identity-migration-XXXXXX", &error);
    g_autofree char *socket =
        g_build_filename(directory, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = octane2 ? octane2_start_args_mem("64M", "") :
                                 octane_start_args_fresh_64("");
    QTestState *to = octane2 ? octane2_start_args_mem("64M", "-incoming defer") :
                               octane_start_args_fresh_64("-incoming defer");
    uint8_t records[3][64];

    g_assert_no_error(error);
    octane_heart_identity_check(from, octane2);
    octane_identity_map(from);
    for (unsigned i = 0; i < 3; i++) {
        octane_onewire_address(from, boards[i].master, boards[i].rom, 0xf0, 0);
        octane_onewire_read(from, boards[i].master, records[i], 17);
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    octane_heart_identity_check(to, octane2);
    for (unsigned i = 0; i < 3; i++) {
        octane_onewire_read(to, boards[i].master, records[i] + 17, 47);
        octane_identity_check(&boards[i], records[i]);
    }
    qtest_system_reset(to);
    octane_heart_identity_check(to, octane2);
    octane_identity_map(to);
    for (unsigned i = 0; i < 4; i++) {
        octane_identity_read(to, &boards[i]);
    }
    qtest_quit(to);
    qtest_quit(from);
    if (g_file_test(socket, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(socket), ==, 0);
    }
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

/*
 * The station address the IOC3 bus's Ethernet-address part holds, and
 * the part's own 48-bit serial.
 */
static uint64_t octane_station_address(QTestState *qts, uint8_t mac[6])
{
    uint8_t page[11];
    uint64_t found[3], ethernet = 0;

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, IOC3_PIN_CONTROL_SET, 1u << 21);
    g_assert_cmpuint(octane_onewire_search(qts, IOC3_MICROLAN, found), ==, 3);
    for (unsigned i = 0; i < 3; i++) {
        if ((found[i] & 0xff) == 0x91) {
            ethernet = found[i];
        }
    }
    g_assert_cmphex(ethernet, !=, 0);
    octane_onewire_address(qts, IOC3_MICROLAN, ethernet, 0xf0, 0);
    octane_onewire_read_byte(qts, IOC3_MICROLAN); /* Command/address CRC. */
    for (unsigned int i = 0; i < sizeof(page); i++) {
        page[i] = octane_onewire_read_byte(qts, IOC3_MICROLAN);
    }
    g_assert_cmphex(page[0], ==, 0x0a);
    for (unsigned int i = 0; i < 6; i++) {
        mac[i] = page[10 - i];
    }
    return (ethernet >> 8) & 0xffffffffffffULL;
}

static void octane_storage_rejected(const char *machine, const char *extra,
                                    const char *message);

/*
 * The mac property sets the station address, as on the SN1 machines. With
 * none it is derived from the machine's serial (sgi-board-identity.h):
 * 08:00:69, E and the kind, then the serial's high byte and its low nibble
 * over a zero sub-index. Serial 0, not configured, gives 08:00:69:e1:00:00.
 * A different -nic mac= is refused rather than silently overriding the
 * board's identity.
 */
static void test_octane_mac(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    static const uint8_t fallback[] = { 0x08, 0x00, 0x69, 0xe1, 0x00, 0x00 };
    static const uint8_t chosen[] = { 0x08, 0x00, 0x69, 0xaa, 0xbb, 0xcc };
    const char *machine = octane2 ? "octane2" : "octane";
    g_autofree char *conflict = g_strdup_printf(
        "-bios %s%s -nic user,mac=52:54:00:12:34:56", flash_path,
        octane2 ? " -m 256M" : "");
    g_autofree char *bios = g_strdup_printf("-bios %s", flash_path);
    g_autofree char *multicast = g_strdup_printf("%s,mac=09:00:69:00:00:01",
                                                 machine);
    uint8_t mac[6];
    QTestState *qts;

    qts = octane2 ? octane2_start_args("-nic user") :
                    octane_start_args("-nic user");
    /* The part's serial is the catalogue io-board's ioc3-serial. */
    g_assert_cmphex(octane_station_address(qts, mac), ==, 0x5e7454d55000ULL);
    g_assert_cmpmem(mac, 6, fallback, 6);
    octane_finish(qts);
    qts = octane2 ?
        octane2_start_args("-M octane2,mac=08:00:69:aa:bb:cc -nic user") :
        octane_start_args("-M octane,mac=08:00:69:aa:bb:cc -nic user");
    octane_station_address(qts, mac);
    g_assert_cmpmem(mac, 6, chosen, 6);
    octane_finish(qts);
    octane_storage_rejected(machine, conflict,
                            "IOC3 NIC MAC conflicts with board identity");
    octane_storage_rejected(multicast, bios,
                            "mac must be a nonzero unicast address");
}

static char *octane_qom_str(QTestState *qts, const char *property)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine',"
        "'property':%s}}", property);

    g_assert_true(qdict_haskey(response, "return"));
    return g_strdup(qdict_get_str(response, "return"));
}

static uint64_t octane_qom_uint(QTestState *qts, const char *property)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine',"
        "'property':%s}}", property);

    g_assert_true(qdict_haskey(response, "return"));
    return qdict_get_int(response, "return");
}

/*
 * IRIX builds the system id sysinfo -s and FLEXlm's lmhostid report from
 * the onboard station address: the last four bytes of 08:00:69:xx:xx:xx,
 * so 0x69xxxxxx. Measured in Octane and Octane2 guests; see the IP30
 * manual page. The machine's inputs set that address and the hostid and
 * hostids properties report the id from the address it holds, so the two
 * agree. emu-id 42 is 08:00:69:e1:02:a0 and 69e102a0, emu-id 43 differs, and
 * one emu-id always gives the same id.
 */
static uint32_t octane_system_id(const uint8_t mac[6])
{
    return ldl_be_p(mac + 2);
}

/* Starts @machine with @options and reads its address and ids. */
static void octane_identity(bool octane2, const char *options,
                            uint8_t mac[6], char **hostid, char **hostids)
{
    g_autofree char *extra = g_strdup_printf("-M %s%s%s -nic user",
        octane2 ? "octane2" : "octane", options[0] ? "," : "", options);
    QTestState *qts = octane2 ? octane2_start_args_mem("64M", extra) :
                                octane_start_args_fresh_64(extra);

    octane_station_address(qts, mac);
    *hostid = octane_qom_str(qts, "hostid");
    *hostids = octane_qom_str(qts, "hostids");
    octane_finish(qts);
}

static void test_octane_system_id(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    static const struct {
        const char *options;
        uint8_t mac[6];
        const char *id;
        bool quick;
    } cases[] = {
        { "", { 0x08, 0x00, 0x69, 0xe1, 0x00, 0x00 }, "69e10000", true },
        { "emu-id=0", { 0x08, 0x00, 0x69, 0xe1, 0x00, 0x00 }, "69e10000",
          false },
        { "emu-id=42", { 0x08, 0x00, 0x69, 0xe1, 0x02, 0xa0 }, "69e102a0",
          false },
        { "emu-id=43", { 0x08, 0x00, 0x69, 0xe1, 0x02, 0xb0 }, "69e102b0",
          false },
        { "emu-id=4095", { 0x08, 0x00, 0x69, 0xe1, 0xff, 0xf0 }, "69e1fff0",
          true },
        /* hostid wins over emu-id; the short form is the same as the long. */
        { "emu-id=42,hostid=69aabbcc", { 0x08, 0x00, 0x69, 0xaa, 0xbb, 0xcc },
          "69aabbcc", true },
        { "hostid=aabbcc", { 0x08, 0x00, 0x69, 0xaa, 0xbb, 0xcc },
          "69aabbcc", false },
        { "hostid=0BEA40", { 0x08, 0x00, 0x69, 0x0b, 0xea, 0x40 },
          "690bea40", true },
        /* serial folds to the id: F9N102J0 is 69e102a0. */
        { "serial=F9N102J0", { 0x08, 0x00, 0x69, 0xe1, 0x02, 0xa0 },
          "69e102a0", true },
        { "serial=F9N102J0,hostid=e102a0",
          { 0x08, 0x00, 0x69, 0xe1, 0x02, 0xa0 }, "69e102a0", false },
        /* mac sets the id, and agrees with hostid. */
        { "emu-id=42,mac=08:00:69:aa:bb:cc",
          { 0x08, 0x00, 0x69, 0xaa, 0xbb, 0xcc }, "69aabbcc", true },
        { "mac=08:00:69:aa:bb:cc,hostid=aabbcc",
          { 0x08, 0x00, 0x69, 0xaa, 0xbb, 0xcc }, "69aabbcc", false },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *hostid = NULL, *hostids = NULL;
        uint8_t mac[6];

        if (!cases[i].quick && !g_test_slow()) {
            continue;
        }
        octane_identity(octane2, cases[i].options, mac, &hostid, &hostids);
        g_test_message("%s", cases[i].options);
        g_assert_cmpmem(mac, 6, cases[i].mac, 6);
        g_assert_cmpstr(hostid, ==, cases[i].id);
        g_assert_cmpstr(hostids, ==, cases[i].id);
        g_assert_cmphex(octane_system_id(mac), ==,
                        g_ascii_strtoull(cases[i].id, NULL, 16));
    }
}

/*
 * Inputs that do not fit the address families are refused, with a message
 * naming what is wrong and a suggestion that is itself accepted. Nothing
 * changes once the machine is built, and hostids is read-only.
 */
static void test_octane_identity_refusals(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    const char *machine = octane2 ? "octane2" : "octane";
    g_autofree char *bios = g_strdup_printf("-bios %s", flash_path);
    static const struct {
        const char *options;
        const char *message;
    } refused[] = {
        { "emu-id=4096", "emu-id must be 0 to 4095, not 4096" },
        { "serial=M2100887",
          "serial folds to d2100887; this machine's host id comes from its "
          "station address, which always starts 69; use hostid=100887 or "
          "mac=08:00:69:10:08:87" },
        { "hostid=d2100887",
          "hostid=d2100887: this machine's host id is 69 plus 6 hex digits; "
          "use hostid=100887 or mac=08:00:69:10:08:87" },
        { "hostid=0bea4",
          "hostid must be 6 hex digits (the 69 is implied) or 8 starting "
          "69, not '0bea4'" },
        { "hostid=690bea400",
          "hostid must be 6 hex digits (the 69 is implied) or 8 starting "
          "69, not '690bea400'" },
        { "mac=52:54:00:12:34:56",
          "mac=52:54:00:12:34:56: this machine's station address must start "
          "08:00:69; use mac=08:00:69:12:34:56 or hostid=123456" },
        { "serial=AB:CD", "serial 'AB:CD' must be 1 to 10 printable "
          "characters, none of ':' or ';'" },
        { "serial=F9N102J0,hostid=69aabbcc",
          "serial F9N102J0 folds to 69e102a0 but hostid=69aabbcc gives "
          "69aabbcc;" },
        { "mac=08:00:69:e1:02:a0,hostid=aabbcc",
          "mac=08:00:69:e1:02:a0 gives host id 69e102a0 but hostid=aabbcc "
          "gives 69aabbcc; this machine's host id comes from its station "
          "address, so it would take 69e102a0 from mac; make them agree" },
        { "mac=08:00:69:e1:02:a0,serial=F9N102J1", "folds to 69e102a1" },
    };
    g_autoptr(QDict) response = NULL;
    QTestState *qts;

    for (size_t i = 0; i < G_N_ELEMENTS(refused); i++) {
        g_autofree char *bad = g_strdup_printf("%s,%s", machine,
                                               refused[i].options);

        octane_storage_rejected(bad, bios, refused[i].message);
    }
    /* The suggestions in the messages are accepted. */
    for (size_t i = 0; i < 2; i++) {
        g_autofree char *hostid = NULL, *hostids = NULL;
        uint8_t mac[6];

        octane_identity(octane2, i ? "mac=08:00:69:10:08:87" :
                                     "hostid=100887", mac, &hostid,
                        &hostids);
        g_assert_cmpstr(hostid, ==, "69100887");
    }

    qts = octane2 ? octane2_start_args("-M octane2,emu-id=7 -nic user") :
                    octane_start_args("-M octane,emu-id=7 -nic user");
    g_assert_cmpuint(octane_qom_uint(qts, "emu-id"), ==, 7);
    /* kind is a constant of the emulator, not a property. */
    response = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                         "{'path':'/machine','property':'kind'}}");
    g_assert_true(qdict_haskey(response, "error"));
    qobject_unref(response);
    response = qtest_qmp(qts, "{'execute':'qom-set','arguments':"
                         "{'path':'/machine','property':'emu-id',"
                         "'value':8}}");
    g_assert_true(qdict_haskey(response, "error"));
    qobject_unref(response);
    response = qtest_qmp(qts, "{'execute':'qom-set','arguments':"
                         "{'path':'/machine','property':'serial',"
                         "'value':'M2100887'}}");
    g_assert_true(qdict_haskey(response, "error"));
    qobject_unref(response);
    response = qtest_qmp(qts, "{'execute':'qom-set','arguments':"
                         "{'path':'/machine','property':'hostid',"
                         "'value':'69aabbcc'}}");
    g_assert_true(qdict_haskey(response, "error"));
    qobject_unref(response);
    response = qtest_qmp(qts, "{'execute':'qom-set','arguments':"
                         "{'path':'/machine','property':'hostids',"
                         "'value':'69aabbcc'}}");
    g_assert_true(qdict_haskey(response, "error"));
    g_assert_cmpuint(octane_qom_uint(qts, "emu-id"), ==, 7);
    octane_finish(qts);
}

/*
 * The system disk no longer seeds the address: two disks give the same one,
 * and mac= still wins.
 */
static void test_octane_mac_ignores_disk(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("octane-mac-XXXXXX", &error);
    g_autofree char *image = NULL;
    g_autofree char *extra = NULL;
    static const uint8_t expected[6] = { 0x08, 0x00, 0x69, 0xe1, 0x02, 0xa0 };
    uint8_t mac[6];
    QTestState *qts;

    g_assert_no_error(error);
    image = g_build_filename(directory, "disk.img", NULL);
    g_assert_true(g_file_set_contents(image, "\0", 1, NULL));
    g_assert_cmpint(truncate(image, 1 << 20), ==, 0);

    extra = g_strdup_printf("-M %s,emu-id=42 "
                            "-drive if=scsi,bus=0,unit=0,file=%s,format=raw "
                            "-nic user", octane2 ? "octane2" : "octane",
                            image);
    qts = octane2 ? octane2_start_args(extra) : octane_start_args(extra);
    octane_station_address(qts, mac);
    g_assert_cmpmem(mac, 6, expected, 6);
    octane_finish(qts);

    g_free(extra);
    extra = g_strdup_printf("-M %s,mac=08:00:69:aa:bb:cc "
                            "-drive if=scsi,bus=0,unit=0,file=%s,format=raw "
                            "-nic user", octane2 ? "octane2" : "octane",
                            image);
    qts = octane2 ? octane2_start_args(extra) : octane_start_args(extra);
    octane_station_address(qts, mac);
    g_assert_cmphex(mac[3], ==, 0xaa);
    octane_finish(qts);

    g_assert_cmpint(g_unlink(image), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void test_octane_ioc3_ethernet(bool octane2)
{
    static const uint8_t mac[] = { 0x08, 0x00, 0x69, 0x12, 0x34, 0x56 };
    QTestState *qts = octane2 ?
        octane2_start_args("-M octane2,mac=08:00:69:12:34:56 "
                           "-nic user,mac=08:00:69:12:34:56") :
        octane_start_args("-M octane,mac=08:00:69:12:34:56 "
                           "-nic user,mac=08:00:69:12:34:56");
    uint8_t page[11];
    uint64_t found[3], ethernet = 0;

    g_assert_cmphex(qtest_readl(qts, CFG(2)), ==, 0x000310a9);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_MII_DATA_R), ==, 0xffff);
    qtest_writel(qts, IOC3_ENET_MII_CONTROL, (1u << 5) | 0x400 | 2);
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_MII_DATA_R), ==, 0x0015);
    qtest_writel(qts, IOC3_ENET_MII_CONTROL, (1u << 5) | 0x400 | 3);
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_MII_DATA_R), ==, 0xf423);

    qtest_writel(qts, IOC3_PIN_CONTROL_SET, 1u << 21);
    g_assert_cmpuint(octane_onewire_search(qts, IOC3_MICROLAN, found), ==, 3);
    for (unsigned i = 0; i < 3; i++) {
        if ((found[i] & 0xff) == 0x91) {
            ethernet = found[i];
        }
    }
    g_assert_cmphex(ethernet, !=, 0);
    octane_onewire_address(qts, IOC3_MICROLAN, ethernet, 0xf0, 0);
    octane_onewire_read_byte(qts, IOC3_MICROLAN); /* Command/address CRC. */
    for (unsigned int i = 0; i < sizeof(page); i++) {
        page[i] = octane_onewire_read_byte(qts, IOC3_MICROLAN);
    }
    g_assert_cmphex(page[0], ==, 0x0a);
    for (unsigned int i = 0; i < sizeof(mac); i++) {
        g_assert_cmphex(page[10 - i], ==, mac[i]);
    }
    octane_finish(qts);
}

/*
 * The reference Octane2's PROM Command Monitor reads the onboard IOC3's
 * type 0 configuration space as 32 bytes repeated: dwords 0x20-0x3f repeat
 * 0x00-0x1f, so there is no subsystem register at 0x2c and the interrupt pin
 * byte at 0x3d is part of the repeat. The PROM's own programming (BAR0
 * 0x500000, latency timer 0x28, command 0x146) is replayed here. The dword at
 * 0x1c reads the BAR0 value on that machine, for a reason no public source
 * gives, so it is not asserted.
 */
static void test_octane2_ioc3_config_repeats(void)
{
    QTestState *qts = octane2_start_args("");
    unsigned int off;

    qtest_writel(qts, CFG(2) + 0x10, 0x500000);
    qtest_writel(qts, CFG(2) + 0x0c, 0x2800);
    qtest_writel(qts, CFG(2) + 0x04, 0x146);

    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x00), ==, 0x000310a9);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x04), ==, 0x02800146);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x08), ==, 0xff000001);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x0c), ==, 0x00002800);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x10), ==, 0x00500000);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x14), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x18), ==, 0);

    for (off = 0x20; off < 0x40; off += 4) {
        g_assert_cmphex(qtest_readl(qts, CFG(2) + off), ==,
                        qtest_readl(qts, CFG(2) + (off & 0x1f)));
    }
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x2c), ==, 0x00002800);
    g_assert_cmphex(qtest_readb(qts, CFG(2) + 0x3d), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x3c) & 0xffff, ==, 0);
    octane_finish(qts);
}

/*
 * The first five dwords of the register block at BAR0 are the configuration
 * header, which the same Command Monitor reads back as 0x310a9, 0x2800146,
 * 0xff000001, 0x2800 and 0x500000. Pin control clear reads the control word,
 * as the Command Monitor reads 0x2000f3 at both 0x34 and 0x38.
 */
static void test_octane2_ioc3_register_header(void)
{
    QTestState *qts = octane2_start_args("");
    unsigned int off;

    qtest_writel(qts, CFG(2) + 0x10, 0x500000);
    qtest_writel(qts, CFG(2) + 0x0c, 0x2800);
    qtest_writel(qts, CFG(2) + 0x04, 0x146);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x10011005);

    for (off = 0; off <= 0x10; off += 4) {
        g_assert_cmphex(qtest_readl(qts, IOC3 + off), ==,
                        qtest_readl(qts, CFG(2) + off));
    }
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x04), ==, 0x02800146);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x10), ==, 0x00500000);

    qtest_writel(qts, IOC3_PIN_CONTROL_SET, 0x2000f3);
    g_assert_cmphex(qtest_readl(qts, IOC3_PIN_CONTROL_SET), ==, 0x2000f3);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x38), ==, 0x2000f3);
    octane_finish(qts);
}

/*
 * An Octane2 reads general-purpose inputs 2 and 3 high in both the pin data
 * register (0x12d includes bits 2 and 3) and the pin registers (gppr2 and
 * gppr3 are 1). The classic Octane's inputs are unmeasured and assumed to
 * match; no input identifies the product.
 */
static void test_ioc3_board_inputs(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    qtest_writel(qts, CFG(2) + 0x10, 0x500000);
    qtest_writel(qts, CFG(2) + 0x04, 0x146);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x10011005);

    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x48), ==, 1);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x3c) & (1u << 2), ==, 1u << 2);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x4c), ==, 1);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x3c) & (1u << 3), ==, 1u << 3);
    octane_finish(qts);
}

static void test_octane_ethernet(void)
{
    test_octane_ioc3_ethernet(false);
}

static void test_ioc3_parallel(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, IOC3_PAR_BUFFER_LO_A, 0x11112000);
    g_assert_cmphex(qtest_readl(qts, IOC3_PAR_BUFFER_LO_A), ==, 0x11112000);
    qtest_writel(qts, IOC3_PAR_COUNT_A, 0x5a5a);
    g_assert_cmphex(qtest_readl(qts, IOC3_PAR_COUNT_A) & 0xffff, ==, 0x5a5a);
    qtest_writeb(qts, IOC3_PAR_ECP_DATA, 0x5a);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_DATA), ==, 0x5a);
    octane_finish(qts);
}

/* -parallel reaches the IOC3's populated parallel port. */
static void test_ioc3_parallel_chardev(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    const char *extra = "-chardev null,id=printer -parallel chardev:printer";
    QTestState *qts = octane2 ? octane2_start_args(extra) :
                                octane_start_args(extra);
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': "
        "{'path': '/machine/ioc3/parallel', 'property': 'chardev'}}");

    g_assert_cmpstr(qdict_get_str(reply, "return"), ==, "printer");
    octane_finish(qts);
}

/*
 * The port's status lines follow what is behind its backend. With no
 * -parallel the machine gives the port a null backend, and a null backend
 * or none reads as a bare connector, every input high: 0x78. A real
 * backend reads as a ready printer: Busy low, nAck, Select and nFault
 * high, no paper error, 0xd8.
 */
#define PAR_STATUS_EMPTY 0x78
#define PAR_STATUS_PERIPHERAL 0xd8

static void ioc3_map(QTestState *qts)
{
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
}

static void test_ioc3_parallel_status_empty(gconstpointer data)
{
    static const char *const extras[] = {
        "", "-parallel null", "-parallel none",
    };
    bool octane2 = GPOINTER_TO_INT(data);

    for (unsigned i = 0; i < G_N_ELEMENTS(extras); i++) {
        QTestState *qts = octane2 ? octane2_start_args(extras[i]) :
                                    octane_start_args(extras[i]);

        ioc3_map(qts);
        g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_STATUS), ==,
                        PAR_STATUS_EMPTY);
        octane_finish(qts);
    }
}

static void test_ioc3_parallel_status_peripheral(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    const char *extra = "-chardev file,id=printer,path=/dev/null "
                        "-parallel chardev:printer";
    QTestState *qts = octane2 ? octane2_start_args(extra) :
                                octane_start_args(extra);

    ioc3_map(qts);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_STATUS), ==,
                    PAR_STATUS_PERIPHERAL);
    octane_finish(qts);
}

/*
 * With every serial line named, the default parallel port is the only
 * thing that could open a text console. A screendump by device name walks
 * every console and aborts on one with no device, so each console must be
 * a graphic one.
 */
static void test_no_text_console(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    const char *extra = "-serial null -serial null -serial null "
                        "-serial null";
    QTestState *qts = octane2 ? octane2_start_args(extra) :
                                octane_start_args(extra);
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute': 'qom-list', 'arguments': {'path': '/backend'}}");
    QList *list = qdict_get_qlist(reply, "return");
    QListEntry *entry;

    QLIST_FOREACH_ENTRY(list, entry) {
        const char *name = qdict_get_str(qobject_to(QDict, entry->value),
                                         "name");
        g_autofree char *path = NULL;
        g_autoptr(QDict) props = NULL;
        QList *plist;
        QListEntry *entry2;
        bool graphic = false;

        if (!g_str_has_prefix(name, "console[")) {
            continue;
        }
        path = g_strdup_printf("/backend/%s", name);
        props = qtest_qmp(qts, "{'execute': 'qom-list', 'arguments': "
                          "{'path': %s}}", path);
        plist = qdict_get_qlist(props, "return");
        QLIST_FOREACH_ENTRY(plist, entry2) {
            if (g_str_equal(qdict_get_str(qobject_to(QDict, entry2->value),
                                          "name"), "device")) {
                graphic = true;
            }
        }
        g_assert_true(graphic);
    }
    octane_finish(qts);
}

/* Serial lines 2 and 3 are the IOC3 ports' transcript records. */
static void test_ioc3_record_lines(void)
{
    QTestState *qts = octane_start_args(
        "-chardev null,id=a -chardev null,id=b -chardev null,id=ra "
        "-chardev null,id=rb -serial chardev:a -serial chardev:b "
        "-serial chardev:ra -serial chardev:rb");
    g_autoptr(QDict) record_a = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': "
        "{'path': '/machine/ioc3', 'property': 'record-a'}}");
    g_autoptr(QDict) record_b = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': "
        "{'path': '/machine/ioc3', 'property': 'record-b'}}");

    g_assert_cmpstr(qdict_get_str(record_a, "return"), ==, "ra");
    g_assert_cmpstr(qdict_get_str(record_b, "return"), ==, "rb");
    octane_finish(qts);
}

static void test_ioc3_keyboard(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    QDict *resp;

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    g_assert_cmphex(qtest_readl(qts, IOC3_KBC_KBD_RECEIVE), ==, 0);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    resp = qtest_qmp(qts,
        "{ 'execute': 'input-send-event', 'arguments': "
        "{ 'events': [ { 'type': 'key', 'data': "
        "{ 'down': true, 'key': { 'type': 'qcode', 'data': 'a' } } } "
        "] } }");
    if (!qdict_haskey(resp, "return")) {
        g_autoptr(GString) text = qobject_to_json(QOBJECT(resp));

        g_error("input-send-event failed: %s", text->str);
    }
    qobject_unref(resp);

    g_assert_cmphex(qtest_readl(qts, IOC3_KBC_KBD_RECEIVE), ==,
                    (1u << 31) | (0x1c << 16));
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x1c) & IOC3_INT_KEYBOARD, ==,
                    IOC3_INT_KEYBOARD);
    qtest_writel(qts, IOC3 + 0x1c, IOC3_INT_KEYBOARD);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x1c) & IOC3_INT_KEYBOARD, ==, 0);
    octane_finish(qts);
}

static void test_ioc3_parallel_fifo(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);

    /* TI test mode bypasses the cable handshake. */
    qtest_writeb(qts, IOC3_PAR_ECP_EXTENDED, 0xc4);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_EXTENDED), ==, 0xc5);
    for (unsigned i = 0; i < 16; i++) {
        qtest_writeb(qts, IOC3_PAR_ECP_FIFO, 0x30 + i);
        g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_EXTENDED), ==,
                       i == 15 ? 0xc6 : 0xc4);
    }
    for (unsigned i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_FIFO), ==, 0x30 + i);
        g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_EXTENDED), ==,
                       i == 15 ? 0xc5 : 0xc4);
    }

    qtest_writeb(qts, IOC3_PAR_ECP_EXTENDED, 0xf4);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_FIFO), ==, 0x1f);
    /* CNFGB's IRQ sample remains outside the modeled wiring contract. */
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_CONFIG_B) & ~0x40, ==, 0x0b);
    qtest_writeb(qts, IOC3_PAR_ECP_FIFO, 0x55);
    qtest_writeb(qts, IOC3_PAR_ECP_CONFIG_B, 0xff);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_CONFIG_B) & ~0x40, ==, 0x0b);

    qtest_writeb(qts, IOC3_PAR_ECP_EXTENDED, 0x04);
    qtest_writeb(qts, IOC3_PAR_ECP_EXTENDED, 0xc4);
    qtest_writeb(qts, IOC3_PAR_ECP_FIFO, 0xa5);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_EXTENDED), ==, 0xc4);
    qtest_system_reset(qts);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writeb(qts, IOC3_PAR_ECP_EXTENDED, 0xc4);
    g_assert_cmphex(qtest_readb(qts, IOC3_PAR_ECP_EXTENDED), ==, 0xc5);
    octane_finish(qts);
}

static void test_octane_ioc3_ethernet_polled(bool octane2)
{
    const uint32_t pci_base = 0xa0000000u;
    const uint32_t tx_desc = 0x4000;
    const uint32_t rx_ring = 0x8000;
    const uint32_t rx_buf = 0xc000;
    uint8_t frame[60], landed[sizeof(frame)], sent[sizeof(frame)];
    uint32_t length;
    struct timeval timeout = { .tv_sec = SGI_WAIT_S };
    g_autofree char *args = NULL;
    QTestState *qts;
    int sv[2];
    SgiWait w;

    g_assert_cmpint(socketpair(PF_UNIX, SOCK_STREAM, 0, sv), ==, 0);
    g_assert_cmpint(setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &timeout,
                               sizeof(timeout)), ==, 0);
    args = g_strdup_printf("-nic socket,fd=%d", sv[1]);
    qts = octane2 ? octane2_start_args(args) : octane_start_args(args);
    /* The machine helpers launch paused; socket receive needs a running VM. */
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000006);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);

    memset(frame, 0, sizeof(frame));
    memset(frame, 0xff, 6);
    for (unsigned int i = 6; i < sizeof(frame); i++) {
        frame[i] = i;
    }

    qtest_writeq(qts, RAM + rx_ring, pci_base + rx_buf);
    qtest_writeq(qts, RAM + rx_ring + 8, pci_base + rx_buf + 0x1000);
    qtest_writel(qts, IOC3_ENET_RX_RING_LO, pci_base + rx_ring);
    qtest_writel(qts, IOC3_ENET_RX_PRODUCE, 16);
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_INT_ENABLE), ==, 0);
    qtest_writel(qts, IOC3_ENET_MAC_CONTROL,
                 (1u << 1) | (17u << 3) | (1u << 2) |
                 (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16));

    length = htonl(sizeof(frame));
    g_assert_cmpint(send(sv[0], &length, sizeof(length), 0), ==,
                    sizeof(length));
    g_assert_cmpint(send(sv[0], frame, sizeof(frame), 0), ==, sizeof(frame));

    /* The buffer valid bit is the poll result; no index or IRQ is needed. */
    sgi_wait_start(&w, "received frame valid bit");
    for (;;) {
        if (qtest_readl(qts, RAM + rx_buf) & (1u << 31)) {
            break;
        }
        sgi_wait_pause(&w, 5000);
        qtest_clock_step(qts, 50000);
    }
    g_assert_cmphex(qtest_readl(qts, RAM + rx_buf) & (1u << 31), ==,
                    1u << 31);
    qtest_memread(qts, RAM + rx_buf + 34, landed, sizeof(landed));
    g_assert_cmpmem(landed, sizeof(landed), frame, sizeof(frame));
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_INT_STATUS) &
                    (ENET_INT_RX_TIMER | ENET_INT_RX_THRESHOLD), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & ENET_PIN, ==, 0);

    qtest_writel(qts, RAM + tx_desc, sizeof(frame) | (1u << 16));
    qtest_writel(qts, RAM + tx_desc + 4, sizeof(frame));
    qtest_memwrite(qts, RAM + tx_desc + 24, frame, sizeof(frame));
    qtest_writel(qts, IOC3_ENET_TX_RING_LO, pci_base + tx_desc);
    qtest_writel(qts, IOC3_ENET_TX_PRODUCE, 128);
    g_assert_cmpint(recv(sv[0], &length, sizeof(length), MSG_WAITALL), ==,
                    sizeof(length));
    g_assert_cmpuint(ntohl(length), ==, sizeof(frame));
    g_assert_cmpint(recv(sv[0], sent, sizeof(sent), MSG_WAITALL), ==,
                    sizeof(sent));
    g_assert_cmpmem(sent, sizeof(sent), frame, sizeof(frame));
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_TX_CONSUME), ==,
                    128 | (1u << 31));
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & ENET_PIN, ==, 0);

    octane_finish(qts);
    close(sv[0]);
}

static void test_octane_ethernet_polled(void)
{
    test_octane_ioc3_ethernet_polled(false);
}

static void test_octane2_ethernet_polled(void)
{
    test_octane_ioc3_ethernet_polled(true);
}

static uint32_t octane_cpu_cause(QTestState *qts);

/* Model integration: Bridge DMA and IRQ routing, not an IP30 board contract. */
static void test_octane_ioc3_ethernet_dma_and_interrupt(bool octane2)
{
    const uint32_t pci_base = 0xa0000000u;
    const uint32_t tx_desc = 0x4000;
    const uint32_t rx_ring = 0x8000;
    const uint32_t rx_buf = 0xc000;
    const uint32_t irq_bits = ENET_INT_RX_TIMER | ENET_INT_TX_COMPLETE;
    uint8_t frame[60];
    uint8_t landed[sizeof(frame)];
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    memset(frame, 0, sizeof(frame));
    memset(frame, 0xff, 6);
    for (unsigned int i = 6; i < sizeof(frame); i++) {
        frame[i] = i;
    }

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000006);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);

    qtest_writel(qts, BRIDGE_REG(0x030), 8u << 16);
    qtest_writel(qts, BRIDGE_REG(0x038), 0x80);
    qtest_writel(qts, BRIDGE_REG(0x130 + 8 * 2), 17);
    qtest_writel(qts, BRIDGE_REG(0x118), ENET_PIN);
    qtest_writel(qts, BRIDGE_REG(0x108), ENET_PIN);
    qtest_writeq(qts, HEART + 0x10000, ENET_VECTOR);

    qtest_writeq(qts, RAM + rx_ring, pci_base + rx_buf);
    qtest_writel(qts, IOC3_ENET_RX_RING_LO, pci_base + rx_ring);
    qtest_writel(qts, IOC3_ENET_RX_TIMER, 0);
    qtest_writel(qts, IOC3_ENET_RX_PRODUCE, 8 | (1u << 31));
    qtest_writel(qts, IOC3_ENET_INT_ENABLE, irq_bits);
    qtest_writel(qts, IOC3_ENET_MAC_CONTROL,
                 (1u << 1) | (33u << 3) | (1u << 13) | (1u << 14) |
                 (1u << 15) | (1u << 16) | (1u << 17));

    qtest_writel(qts, RAM + tx_desc, sizeof(frame) | (1u << 12) |
                 (1u << 16));
    qtest_writel(qts, RAM + tx_desc + 4, sizeof(frame));
    qtest_memwrite(qts, RAM + tx_desc + 24, frame, sizeof(frame));
    qtest_writel(qts, IOC3_ENET_TX_RING_LO, pci_base + tx_desc);
    qtest_writel(qts, IOC3_ENET_TX_PRODUCE, 128);

    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_TX_CONSUME), ==,
                    128 | (1u << 31));
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_RX_CONSUME), ==, 8);
    g_assert_cmphex(qtest_readl(qts, RAM + rx_buf) & 0x80000000u, ==,
                    0x80000000u);
    qtest_memread(qts, RAM + rx_buf + 66, landed, sizeof(landed));
    g_assert_cmpmem(landed, sizeof(landed), frame, sizeof(frame));
    g_assert_cmphex(qtest_readl(qts, IOC3_ENET_INT_STATUS) & irq_bits, ==,
                    irq_bits);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & ENET_PIN, ==,
                    ENET_PIN);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030) & ENET_VECTOR, ==,
                    ENET_VECTOR);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);

    qtest_writel(qts, IOC3_ENET_INT_STATUS, irq_bits);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & ENET_PIN, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030) & ENET_VECTOR, ==, 0);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==, 0);
    octane_finish(qts);
}

static void test_octane_ethernet_dma_and_interrupt(void)
{
    test_octane_ioc3_ethernet_dma_and_interrupt(false);
}

static void test_octane2_ethernet_dma_and_interrupt(void)
{
    test_octane_ioc3_ethernet_dma_and_interrupt(true);
}

static void test_octane2_ethernet(void)
{
    test_octane_ioc3_ethernet(true);
}

static bool ioc3_lamp(QTestState *qts, const char *name)
{
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine/ioc3',"
        "'property':%s}}", name);

    g_assert(qdict_haskey(reply, "return"));
    return qdict_get_bool(reply, "return");
}

/*
 * The lightbar lamps follow pin registers 0 (white, inferred) and 1 (red,
 * measured on an Octane2), high is lit, and reset turns both off. The pin
 * registers keep their own behaviour.
 */
static void test_ioc3_lightbar(gconstpointer data)
{
    QTestState *qts = GPOINTER_TO_INT(data) ? octane2_start_args("") :
                                              octane_start();

    /* Map the chip's registers, as the firmware does. */
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);

    g_assert(!ioc3_lamp(qts, "lightbar-white"));
    g_assert(!ioc3_lamp(qts, "lightbar-red"));

    qtest_writel(qts, IOC3_PIN_REG(1), 1);
    g_assert(ioc3_lamp(qts, "lightbar-red"));
    g_assert(!ioc3_lamp(qts, "lightbar-white"));
    g_assert_cmphex(qtest_readl(qts, IOC3_PIN_REG(1)), ==, 1);
    g_assert_cmphex(qtest_readl(qts, IOC3_PIN_DATA) & 3, ==, 2);

    qtest_writel(qts, IOC3_PIN_REG(0), 1);
    g_assert(ioc3_lamp(qts, "lightbar-white"));
    g_assert(ioc3_lamp(qts, "lightbar-red"));

    qtest_writel(qts, IOC3_PIN_REG(1), 0);
    g_assert(ioc3_lamp(qts, "lightbar-white"));
    g_assert(!ioc3_lamp(qts, "lightbar-red"));

    /* The pin data register reaches the same latch. */
    qtest_writel(qts, IOC3_PIN_DATA, 2);
    g_assert(!ioc3_lamp(qts, "lightbar-white"));
    g_assert(ioc3_lamp(qts, "lightbar-red"));

    /* A pin other than 0 and 1 leaves the lamps alone. */
    qtest_writel(qts, IOC3_PIN_REG(4), 1);
    g_assert(!ioc3_lamp(qts, "lightbar-white"));
    g_assert(ioc3_lamp(qts, "lightbar-red"));

    qtest_writel(qts, IOC3_PIN_DATA, 3);
    qtest_system_reset(qts);
    g_assert(!ioc3_lamp(qts, "lightbar-white"));
    g_assert(!ioc3_lamp(qts, "lightbar-red"));
    octane_finish(qts);
}

static void test_octane2_serial(void)
{
    g_autofree char *quoted = g_shell_quote(flash_path);
    g_autofree char *args = g_strdup_printf(
        MEMTX_TEST_DEVICE
        "-vga none -M octane2 -m 64M -cpu " OCTANE2_CPU " -bios %s -S",
        quoted);
    int sock;
    QTestState *qts = qtest_init_with_serial(args, &sock);
    const uint8_t sent = '2';
    uint8_t received;
    struct timeval deadline = { .tv_sec = SGI_WAIT_S };
    SgiWait w;

    g_assert_cmpint(setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                               &deadline, sizeof(deadline)), ==, 0);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writeb(qts, UART_A + 3, 0x03);
    qtest_writeb(qts, UART_A + 1, 0x01);
    g_assert_cmpint(write(sock, &sent, 1), ==, 1);
    sgi_wait_start(&w, "UART status");
    while (!(qtest_readb(qts, UART_A + 5) & 1)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readb(qts, UART_A), ==, sent);
    qtest_writeb(qts, UART_A, 'O');
    g_assert_cmpint(read(sock, &received, 1), ==, 1);
    g_assert_cmphex(received, ==, 'O');
    close(sock);
    qtest_quit(qts);
}

static uint32_t octane_cpu_cause(QTestState *qts)
{
    g_autofree char *registers = qtest_hmp(qts, "info registers");
    const char *field = strstr(registers, "Cause");
    uint32_t cause;

    g_assert_nonnull(field);
    g_assert_cmpint(sscanf(field, "Cause %" SCNx32, &cause), ==, 1);
    return cause;
}

static uint64_t octane_cpu_pc(QTestState *qts)
{
    g_autofree char *registers = qtest_hmp(qts, "info registers");
    const char *field = strstr(registers, "pc=0x");
    uint64_t pc;

    g_assert_nonnull(field);
    g_assert_cmpint(sscanf(field, "pc=0x%" SCNx64, &pc), ==, 1);
    return pc;
}

static void test_widgets_and_memory(void)
{
    QTestState *qts = octane_start();
    uint32_t value;
    uint64_t missing;

    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, BANK0);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x40000001);
    g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 4, &value), ==,
                     MEMTX_OK);
    g_assert_cmphex(value, ==, 0x4c00106d);
    g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET, &missing), ==,
                     MEMTX_OK);
    g_assert_cmphex(missing, ==, (uint64_t)value);
    g_assert_cmpuint(memtx_readl(qts, BRIDGE + 4, &value), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, 0x92000004, &value), !=, MEMTX_OK);

    qtest_writeq(qts, HIGH_RAM, 0x0123456789abcdefULL);
    qtest_writeq(qts, RAM + 4 * UNIT - 8, 0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(qts, HIGH_RAM), ==, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, RAM + 4 * UNIT - 8), ==,
                    0xfedcba9876543210ULL);
    g_assert_cmpuint(memtx_readq(qts, RAM + 4 * UNIT, &missing), !=,
                     MEMTX_OK);

    qtest_writel(qts, HEART + 0x20, WIDE);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, WIDE);
    g_assert_cmphex(qtest_readq(qts, HIGH_RAM + 4 * UNIT), ==,
                    0x0123456789abcdefULL);
    qtest_writel(qts, HEART + 0x20, BANK0);
    g_assert_cmpuint(memtx_readq(qts, RAM + 4 * UNIT, &missing), !=,
                     MEMTX_OK);
    qtest_writel(qts, HEART + 0x20, 0);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, 0);
    g_assert_cmpuint(memtx_readq(qts, HIGH_RAM, &missing), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readq(qts, ATTR0 + HIGH_RAM, &missing), !=,
                     MEMTX_OK);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, XBOW + 4), ==, 0x40000001);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, BANK0);
    g_assert_cmphex(qtest_readl(qts, ATTR0 + HEART + 0x20), ==, BANK0);
    g_assert_cmphex(qtest_readq(qts, HIGH_RAM), ==, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, ATTR0 + HIGH_RAM), ==,
                    0x0123456789abcdefULL);
    octane_finish(qts);
}

/*
 * Revision 4's Crossbow leaves the fence and lock range entirely reserved
 * (hw/misc/sgi-xbow.c); only revision 5 ("Crossbow 2.0") and later decode it.
 */
static void test_octane_fence_lock_errors(void)
{
    QTestState *qts = octane_start();
    uint32_t value;

    g_assert_cmpuint(memtx_readl(qts, XBOW + 0x7c, &value), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xbc, &value), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xc4, &value), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, XBOW + 0xcc, &value), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0x7c, 0), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xbc, 0), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xc4, 0), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(qts, XBOW + 0xcc, 0), !=, MEMTX_OK);
    octane_finish(qts);
}

static void test_heart_widget_control(void)
{
    QTestState *qts = octane_start();
    uint32_t word;

    g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 0x24, &word), ==,
                     MEMTX_OK);
    g_assert_cmphex(word, ==, 0);
    g_assert_cmpuint(memtx_writel(qts, HEART_WIDGET + 0x24, 0x3ca596f0),
                     ==, MEMTX_OK);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x24), ==, 0x3ca592f0);
    g_assert_cmphex(qtest_readl(qts, ATTR0 + HEART_WIDGET + 0x24), ==,
                    0x3ca592f0);
    /*
     * Bits 11:10 clear the link retry counters and read back zero. The
     * PROM writes 0x4c08 on the model; the reference Octane2 reads 0x4218
     * at 0x18000024 afterwards, with both bits clear.
     */
    g_assert_cmpuint(memtx_writel(qts, HEART_WIDGET + 0x24, 0x4c08), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x24), ==, 0x4008);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x24), ==, 0);
    octane_finish(qts);
}

static void test_heart_widget_errors(void)
{
    QTestState *qts = octane_start();
    uint64_t wide;

    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x44), ==, 0);
    qtest_writel(qts, HEART_WIDGET + 0x2c, 0x80);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0x80);
    g_assert_cmphex(qtest_readl(qts, ATTR0 + HEART_WIDGET + 0x2c), ==,
                    0x80);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x2c), ==, 0);
    qtest_writel(qts, HEART_WIDGET + 0x44, 0);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x44), ==, 0);
    g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET + 0x60, &wide), ==,
                     MEMTX_OK);
    g_assert_cmphex(wide, ==, 0);
    g_assert_cmpuint(memtx_writel(qts, HEART_WIDGET + 0x44, 0), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(qts, HEART_WIDGET + 0x60, wide), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(qts, HEART_WIDGET + 0x68,
                                    0x3ff62c07), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x68), ==,
                    0x3ff62c07);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x68), ==, 0);
    g_assert_cmphex(qtest_readq(qts, ATTR0 + HEART_WIDGET + 0x68), ==,
                    0x3ff62c07);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x68), ==, 0);
    octane_finish(qts);
}

/*
 * A store and a read to empty Crossbow ports reach HEART's report: widget
 * 14 at 0x1e130400 and widget 13, the port SGI's Octane ide reference
 * guide reads. The processor-side outcome is in sgi-heart-cpu-test.c.
 */
static void test_heart_dropped_requests(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_UINT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint32_t word;

    qtest_writeq(qts, HEART_WIDGET + 0x68, 0x3ff7fc0f);
    qtest_writeq(qts, HEART + 0x10000, 1ULL << 63);
    qtest_writeq(qts, 0x1e130400, 0);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x60), ==, 0x4);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x70), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x78), ==, 0x1e130400);
    g_assert_cmpuint(memtx_readl(qts, 0x1d00002c, &word), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x60), ==, 0xc);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x90), ==, 0xd000);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10040), ==, 0x10000);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 1ULL << 63);
    /* The Bridge and HEART itself answer, so they report nothing. */
    qtest_writeq(qts, HEART_WIDGET + 0x60, 0xc);
    qtest_writeq(qts, HEART + 0x10040, 0x10000);
    g_assert_cmpuint(memtx_readl(qts, BRIDGE + 4, &word), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 4, &word), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x60), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10040), ==, 0);
    octane_finish(qts);
}

static void test_heart_diagnostic_storage(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    const uint64_t flow_a = 0xa51923456789abc3ULL;
    const uint64_t flow_b = 0x5a96fedcba76543cULL;
    const uint64_t compare_reset = octane2 ? 0xffffff : 0;
    uint64_t wide, count;
    uint32_t word;

    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x28), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x50), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x58), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, compare_reset);

    qtest_writel(qts, HEART_WIDGET + 0x2c, 0x12345678);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x28), ==, 0x12345678);
    qtest_writeq(qts, HEART_WIDGET + 0x28, 0xaabbccddeeadb5a7ULL);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x28), ==, 0xeeadb5a7);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0xeeadb5a7);
    qtest_writeq(qts, HEART_WIDGET + 0x28, 0x112233440019d246ULL);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x28), ==, 0x0019d246);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0x0019d246);
    g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 0x28, &word), !=,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_writew(qts, HEART_WIDGET + 0x2c, 0), !=,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET + 0x58, &wide), !=,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x28), ==, 0x0019d246);

    qtest_writeq(qts, HEART + 0x50, flow_a);
    qtest_writeq(qts, HEART + 0x58, flow_b);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x50), ==, flow_a);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x58), ==, flow_b);
    qtest_writeq(qts, HEART + 0x50, flow_b ^ 0x123456789abcdef0ULL);
    qtest_writeq(qts, HEART + 0x58, flow_a ^ 0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x50), ==,
                    flow_b ^ 0x123456789abcdef0ULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x58), ==,
                    flow_a ^ 0xfedcba9876543210ULL);

    qtest_writeq(qts, HEART + 0xb0, 0xfedcba9876548080ULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb0), ==,
                    0xfedcba9876548080ULL);
    qtest_writeq(qts, HEART + 0xb0, 0x123456789abca55aULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb0), ==,
                    0x123456789abca55aULL);

    qtest_writeq(qts, HEART + 0x10000, UINT64_MAX);
    wide = qtest_readq(qts, HEART + 0x10030);
    g_assert_cmphex(wide, ==, 0);
    count = qtest_readq(qts, HEART + 0x20000);
    qtest_writeq(qts, HEART + 0x30000, 0x1234567800abcde1ULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, 0xabcde1);
    qtest_writeq(qts, HEART + 0x30000, 0xfedcba9800abcde1ULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, 0xabcde1);
    qtest_writeq(qts, HEART + 0x30000, 0xa5a5a5a501573ecaULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, 0x573eca);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, wide);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10038), ==, wide);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x20000), ==, count);

    qtest_writel(qts, HEART + 0x50, 0);
    qtest_writel(qts, HEART + 0xb0, 0);
    qtest_writel(qts, HEART + 0x30000, 0);
    qtest_writeq(qts, HEART + 0x48, 0);
    qtest_writeq(qts, HEART + 0x60, 0);
    qtest_writeq(qts, HEART + 0x30008, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x50), ==,
                    flow_b ^ 0x123456789abcdef0ULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb0), ==,
                    0x123456789abca55aULL);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, 0x573eca);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x50), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x58), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HEART + 0xb0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x30000), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x48), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x60), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30008), ==, 0);

    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x28), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x50), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x58), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, compare_reset);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    octane_finish(qts);
}

static void test_heart_divider_onewire_time(void)
{
    QTestState *qts = octane_start();
    const uint64_t command = (500u << 10) | (65u << 2);

    qtest_writeq(qts, HEART + 0xb8, command);
    qtest_writeq(qts, HEART + 0xb0, 0x123456789abc7f7fULL);
    qtest_clock_step(qts, 564000);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb8) & 2, ==, 0);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readq(qts, HEART + 0xb8) & 2, ==, 2);
    octane_finish(qts);
}

static void test_low_ram(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    const uint64_t offsets[] = { 0, 0x1234, 0x1fff };
    uint64_t wide;
    uint32_t word;
    uint16_t half;
    uint8_t byte;

    for (uint64_t addr = 0; addr <= 0x3ff8; addr += 0x400) {
        g_assert_cmpuint(memtx_readb(qts, addr, &byte), ==, MEMTX_OK);
        g_assert_cmphex(byte, ==, 0);
        g_assert_cmpuint(memtx_readw(qts, addr, &half), ==, MEMTX_OK);
        g_assert_cmphex(half, ==, 0);
        g_assert_cmpuint(memtx_readl(qts, addr, &word), ==, MEMTX_OK);
        g_assert_cmphex(word, ==, 0);
        g_assert_cmpuint(memtx_readq(qts, addr, &wide), ==, MEMTX_OK);
        g_assert_cmphex(wide, ==, 0);
    }
    g_assert_cmpuint(memtx_readw(qts, MPCONF + 0x14, &half), ==,
                     MEMTX_OK);
    g_assert_cmphex(half, ==, 0);
    g_assert_cmpuint(memtx_readb(qts, MPCONF + 0x14, &byte), ==,
                     MEMTX_OK);
    g_assert_cmphex(byte, ==, 0);
    g_assert_cmpuint(memtx_readl(qts, MPCONF + 0x14, &word), ==,
                     MEMTX_OK);
    g_assert_cmphex(word, ==, 0);
    g_assert_cmpuint(memtx_readq(qts, MPCONF + 0x10, &wide), ==,
                     MEMTX_OK);
    g_assert_cmphex(wide, ==, 0);
    g_assert_cmpuint(memtx_readq(qts, 0x1ff8, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, 0);
    g_assert_cmpuint(memtx_readl(qts, 0x1ffc, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0);
    g_assert_cmpuint(memtx_readb(qts, 0x1fff, &byte), ==, MEMTX_OK);
    g_assert_cmphex(byte, ==, 0);

    g_assert_cmpuint(memtx_writeq(qts, 0, 0x0123456789abcdefULL), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readb(qts, 0), ==, 0x01);
    g_assert_cmphex(qtest_readw(qts, 2), ==, 0x4567);
    g_assert_cmphex(qtest_readl(qts, 4), ==, 0x89abcdef);
    g_assert_cmpuint(memtx_writel(qts, 0x400, 0xa1b2c3d4), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readw(qts, 0x400), ==, 0xa1b2);
    g_assert_cmphex(qtest_readb(qts, 0x403), ==, 0xd4);
    g_assert_cmpuint(memtx_writew(qts, MPCONF + 0x14, 0x5a6b), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readq(qts, MPCONF + 0x10), ==,
                    0x000000005a6b0000ULL);
    g_assert_cmphex(qtest_readw(qts, ATTR0 + MPCONF + 0x14), ==, 0x5a6b);
    g_assert_cmpuint(memtx_writeq(qts, 0x1ff8,
                                     0x1020304050607080ULL), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeb(qts, 0x1fff, 0x9a), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(qts, 0x1ff8), ==, 0x102030405060709aULL);

    g_assert_cmpuint(memtx_readq(qts, LOW_RAM_HALF, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, 0);
    for (unsigned i = 0; i < G_N_ELEMENTS(offsets); i++) {
        uint64_t lower = offsets[i];
        uint64_t upper = LOW_RAM_HALF + lower;
        uint8_t lower_value = 0x31 + i;
        uint8_t upper_value = 0xa1 + i;

        g_assert_cmpuint(memtx_writeb(qts, lower, lower_value), ==,
                         MEMTX_OK);
        g_assert_cmpuint(memtx_writeb(qts, upper, upper_value), ==,
                         MEMTX_OK);
        g_assert_cmpuint(memtx_readb(qts, lower, &byte), ==, MEMTX_OK);
        g_assert_cmphex(byte, ==, lower_value);
        g_assert_cmpuint(memtx_readb(qts, upper, &byte), ==, MEMTX_OK);
        g_assert_cmphex(byte, ==, upper_value);
    }
    g_assert_cmpuint(memtx_writeq(qts, LOW_RAM_SIZE - 8,
                                     0x1020304050607080ULL), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readq(qts, LOW_RAM_SIZE - 8, &wide), ==,
                     MEMTX_OK);
    g_assert_cmphex(wide, ==, 0x1020304050607080ULL);
    g_assert_cmpuint(memtx_readb(qts, 0x3fff, &byte), ==, MEMTX_OK);
    g_assert_cmphex(byte, ==, 0x80);
    g_assert_cmpuint(memtx_readb(qts, 0x4000, &byte), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writeb(qts, 0x4000, 0xff), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, ATTR0 + LOW_RAM_HALF, &byte), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, HIGH_GUARD, &byte), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writeb(qts, HIGH_GUARD, 0xff), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, HIGH_GUARD + 0x3fff, &byte), !=,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_writeb(qts, HIGH_GUARD + 0x3fff, 0xff), !=,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readw(qts, RAM + 0x614, &half), !=,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(qts, HIGH_RAM,
                                     0x1122334455667788ULL), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readq(qts, HIGH_RAM, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, 0x1122334455667788ULL);
    g_assert_cmphex(qtest_readw(qts, MPCONF + 0x14), ==, 0x5a6b);

    /* The window is RAM, so a reset leaves what the guest wrote. */
    uint8_t pattern[LOW_RAM_SIZE], readback[LOW_RAM_SIZE];

    for (uint64_t addr = 0; addr < LOW_RAM_SIZE; addr += 8) {
        stq_be_p(pattern + addr, ~addr);
    }
    qtest_memwrite(qts, 0, pattern, LOW_RAM_SIZE);
    qtest_system_reset(qts);
    qtest_memread(qts, 0, readback, LOW_RAM_SIZE);
    g_assert_cmpmem(readback, LOW_RAM_SIZE, pattern, LOW_RAM_SIZE);
    /* The processor still cannot reach those bytes at their own address. */
    g_assert_cmpuint(memtx_readq(qts, HIGH_GUARD + 0x3ff8, &wide), !=,
                     MEMTX_OK);
    octane_finish(qts);
}

static void test_heart_identity(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint8_t byte;
    uint16_t half;
    uint32_t word;
    uint64_t wide;

    octane_heart_identity_check(qts, octane2);
    for (unsigned offset = 0; offset < 8; offset++) {
        uint64_t addr = HEART_WIDGET + offset;

        g_assert_cmpuint(memtx_readb(qts, addr, &byte), ==, MEMTX_ERROR);
        g_assert_cmpuint(memtx_readw(qts, addr, &half), ==, MEMTX_ERROR);
        if (offset != 4) {
            g_assert_cmpuint(memtx_readl(qts, addr, &word), ==,
                             MEMTX_ERROR);
        }
        if (offset != 0) {
            g_assert_cmpuint(memtx_readq(qts, addr, &wide), ==,
                             MEMTX_ERROR);
        }
        g_assert_cmpuint(memtx_writeb(qts, addr, 0), ==, MEMTX_ERROR);
        g_assert_cmpuint(memtx_writew(qts, addr, 0), ==, MEMTX_ERROR);
        g_assert_cmpuint(memtx_writel(qts, addr, 0), ==, MEMTX_ERROR);
        g_assert_cmpuint(memtx_writeq(qts, addr, 0), ==, MEMTX_ERROR);
    }
    octane_heart_identity_check(qts, octane2);
    qtest_system_reset(qts);
    octane_heart_identity_check(qts, octane2);
    octane_finish(qts);
}

/*
 * The Bridge identification word carries the silicon revision in bits 31:28.
 * The 175 MHz Octane's OpenBSD capture reads "Bridge revision 3". The
 * reference Octane2's PROM Command Monitor read the word as 0x4c00206d,
 * revision 4.
 */
static void test_octane_bridge_identity(void)
{
    QTestState *qts = octane_start();
    uint32_t value;

    g_assert_cmpuint(memtx_readl(qts, BRIDGE + 4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x3c00206d);
    qtest_system_reset(qts);
    g_assert_cmpuint(memtx_readl(qts, BRIDGE + 4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x3c00206d);
    octane_finish(qts);

    qts = octane2_start_args("");
    g_assert_cmpuint(memtx_readl(qts, BRIDGE + 4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x4c00206d);
    octane_finish(qts);
}

/*
 * The Bridge is on the system board, so only the Crossbow's link reset for
 * widget 15 reaches it. A register it holds is lost then, and a reset of
 * another widget's link leaves it alone.
 */
static void test_octane_bridge_link_reset(void)
{
    const uint64_t link_reset_15 = XBOW + 0x100 + (15 - 8) * 0x40 + 0x30 + 4;
    const uint64_t link_reset_11 = XBOW + 0x100 + (11 - 8) * 0x40 + 0x30 + 4;
    QTestState *qts = octane_start();
    uint32_t reset_value = qtest_readl(qts, BRIDGE_REG(0x080));

    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x080)), ==, 8u << 20);
    g_assert_cmpuint(memtx_writel(qts, link_reset_11, 0), ==, MEMTX_OK);
    qtest_clock_step(qts, 20);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x080)), ==, 8u << 20);
    g_assert_cmpuint(memtx_writel(qts, link_reset_15, 0), ==, MEMTX_OK);
    qtest_clock_step(qts, 20);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x080)), ==, reset_value);
    g_assert_cmphex(qtest_readl(qts, BRIDGE + 4), ==, 0x3c00206d);
    octane_finish(qts);
}

/*
 * Words the reference Octane2's HEART revision F returned in the PROM
 * monitor, after firmware initialisation in a session in which IRIX had
 * also run: status 0x8118 at 0x0ff00080 (big-endian bit 8 and the unnamed
 * bit 15), the three request limits in mode 0xe92000000203fdff at
 * 0x0ff00000 reading 4, compare 0xffffff at 0x0ff30000, and zero from a
 * 64-bit read of widget 0x10. The model's PROM preserves the limits and
 * never writes compare, so treating those two as reset values is inferred.
 * The Octane's revision 4 is unmeasured; it keeps the big-endian bit
 * (inferred) and zero mode and compare.
 */
static void test_heart_measured_words(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint64_t wide;

    for (int pass = 0; pass < 2; pass++) {
        g_assert_cmphex(qtest_readq(qts, HEART + 0x80), ==,
                        octane2 ? 0x8118 : 0x118);
        g_assert_cmphex(qtest_readq(qts, HEART), ==,
                        octane2 ? 0x0920000000000000ULL : 0);
        g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==,
                        octane2 ? 0xffffff : 0);
        g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET + 0x10, &wide), ==,
                         MEMTX_OK);
        g_assert_cmphex(wide, ==, 0);
        qtest_writeq(qts, HEART, 0);
        qtest_writeq(qts, HEART + 0x30000, 0x123);
        g_assert_cmphex(qtest_readq(qts, HEART), ==, 0);
        g_assert_cmphex(qtest_readq(qts, HEART + 0x30000), ==, 0x123);
        qtest_system_reset(qts);
    }
    octane_finish(qts);
}

/*
 * Linux restarts an Octane by setting HEART mode bit 23 (software
 * expectation); other mode writes do not reset.
 */
static void test_heart_cold_reset(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint64_t reset_mode = qtest_readq(qts, HEART);
    QDict *rsp;

    qtest_writeq(qts, HEART, reset_mode | 0x200810ULL);
    rsp = qtest_qmp(qts, "{ 'execute': 'query-status' }");
    qobject_unref(rsp);
    g_assert_null(qtest_qmp_event_ref(qts, "RESET"));

    qtest_writeq(qts, HEART, qtest_readq(qts, HEART) | (1ULL << 23));
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readq(qts, HEART), ==, reset_mode);
    octane_finish(qts);
}

/*
 * The reference Octane2's Crossbow, revision 5, read in the PROM monitor
 * through HEART at widget 8: widget 0 status 0x200 at 0x1000000c, bits 9:6
 * naming port 8; auxiliary status 0x20 for HEART (link 8), 0x30 for the
 * Bridge (link 15, the Bridge's 8-bit link) and 0x50 for each empty port.
 * Revision 4 reserves the status field, and its empty ports are unmeasured
 * and keep reporting failure mode alone.
 */
static void test_crossbow_measured_links(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    for (int pass = 0; pass < 2; pass++) {
        g_assert_cmphex(qtest_readl(qts, XBOW + 0x0c), ==,
                        octane2 ? 0x200 : 0);
        g_assert_cmphex(qtest_readl(qts, XBOW + 0x13c), ==, 0x20);
        for (unsigned link = 1; link < 7; link++) {
            g_assert_cmphex(qtest_readl(qts, XBOW + 0x13c + link * 0x40),
                            ==, octane2 ? 0x50 : 0x40);
        }
        g_assert_cmphex(qtest_readl(qts, XBOW + 0x13c + 7 * 0x40), ==, 0x30);
        qtest_system_reset(qts);
    }
    octane_finish(qts);
}

static void test_heart_widget_status(void)
{
    QTestState *qts = octane2_start_args("");
    uint64_t wide;
    uint32_t word;

    /* Measured on an Octane2; the Octane answers the same by model choice. */
    for (int first = 1; first >= 0; first--) {
        g_assert_cmpuint(memtx_readq(qts, HEART_WIDGET + 0x08, &wide), ==,
                         MEMTX_OK);
        g_assert_cmphex(wide, ==, 0x60);
        g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 0x0c, &word), ==,
                         MEMTX_OK);
        g_assert_cmphex(word, ==, 0x60);
        g_assert_cmpuint(memtx_readl(qts, HEART_WIDGET + 0x08, &word), !=,
                         MEMTX_OK);
        g_assert_cmpuint(memtx_writeq(qts, HEART_WIDGET + 0x08, 0), !=,
                         MEMTX_OK);
        g_assert_cmpuint(memtx_writel(qts, HEART_WIDGET + 0x0c, 0), !=,
                         MEMTX_OK);
        g_assert_cmphex(qtest_readq(qts, HEART_WIDGET + 0x08), ==, 0x60);
        octane_finish(qts);
        if (first) {
            qts = octane_start();
        }
    }
}

static void test_flash_and_pci(void)
{
    QTestState *qts = octane_start();
    uint32_t value;
    uint64_t last;

    g_assert_cmpuint(memtx_readl(qts, FLASH, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x12345678);
    g_assert_cmphex(qtest_readb(qts, FLASH), ==, 0x12);
    g_assert_cmphex(qtest_readb(qts, FLASH + 1), ==, 0x34);
    g_assert_cmphex(qtest_readb(qts, FLASH + 2), ==, 0x56);
    g_assert_cmphex(qtest_readb(qts, FLASH + 3), ==, 0x78);
    g_assert_cmphex(qtest_readb(qts, FLASH + 4), ==, 0xff);
    g_assert_cmphex(qtest_readb(qts, FLASH + 0x1fffff), ==, 0xff);
    g_assert_cmphex(qtest_readw(qts, FLASH + 1), ==, 0x3456);
    g_assert_cmphex(qtest_readl(qts, FLASH + 1), ==, 0x345678ff);
    g_assert_cmphex(qtest_readq(qts, FLASH + 1), ==,
                    0x345678ffffffffffULL);
    g_assert_cmphex(qtest_readl(qts, FLASH + MiB), ==, 0x12345678);
    /* Bytes on the empty select float high, as the measured read does. */
    g_assert_cmpuint(memtx_readq(qts, FLASH + FLASH_SELECT_SIZE - 7,
                                    &last), ==, MEMTX_OK);
    g_assert_cmphex(last, ==, UINT64_C(0xffffffffffffffff));
    g_assert_cmpuint(memtx_writew(qts, FLASH, 0x90), ==, MEMTX_ERROR);
    g_assert_cmpuint(memtx_readl(qts, FLASH, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0x12345678);
    g_assert_cmphex(qtest_readb(qts, FLASH), ==, 0x12);
    qtest_writel(qts, BRIDGE_REG(0x020),
                 qtest_readl(qts, BRIDGE_REG(0x020)) | FLASH_WRITE_EN);
    g_assert_cmpuint(memtx_writeb(qts, FLASH, 0x90), ==, MEMTX_ERROR);
    g_assert_cmpuint(memtx_writel(qts, FLASH, 0x90909090), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, CFG(0)), ==, 0x10201077);
    g_assert_cmphex(qtest_readl(qts, CFG(1)), ==, 0x10201077);
    g_assert_cmphex(qtest_readl(qts, CFG(2)), ==, 0x000310a9);
    g_assert_cmpuint(memtx_readl(qts, CFG(3), &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, RAD_PCI_ID);
    g_assert_cmpuint(memtx_readl(qts, OCTANE_LONG_BRIDGE + 4, &value), ==,
                     MEMTX_OK);
    /* An empty one-wire bus has no device to pull a reset slot low. */
    qtest_writel(qts, BRIDGE_NIC, (520u << 10) | (65u << 2));
    g_assert_cmphex(qtest_readl(qts, BRIDGE_NIC) & 3, ==, 2);
    octane_finish(qts);
}

/*
 * The reference Octane2's Bridge status reads 0x62 at 0x1f00000c in the
 * PROM monitor: the flash strap (bit 6) and PCI mode (bit 5) set. Its
 * outstanding-read count of 2 was the chip's live count while it served
 * that read; this model completes every read before the next access, so
 * the count reads zero. The boot part answers at the window base
 * (0xc00000) on both machines.
 */
static void test_bridge_status_strap(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x008)), ==,
                    octane2 ? 0x60 : 0x20);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x008)), ==,
                    octane2 ? 0x60 : 0x20);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    octane_finish(qts);
}

static void test_alternate_flash(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint16_t word;

    uint32_t wide;

    /*
     * The Octane2's PROM Command Monitor read 0xffff here, with nothing
     * on the second chip select to drive the data lines.
     */
    g_assert_cmpuint(memtx_readw(qts, FLASH + FLASH_SELECT_SIZE, &word),
                     ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xffff);
    g_assert_cmphex(qtest_readb(qts, FLASH + FLASH_SELECT_SIZE + 1), ==,
                    0xff);
    g_assert_cmpuint(memtx_readl(qts, FLASH + FLASH_SELECT_SIZE + 0x1000,
                                 &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    qtest_writel(qts, BRIDGE_REG(0x020), FLASH_WRITE_EN);
    g_assert_cmpuint(memtx_writew(qts, FLASH + FLASH_SELECT_SIZE, 0x90),
                     ==, MEMTX_DECODE_ERROR);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    octane_finish(qts);
}

static void test_flash_bios_strap(void)
{
    QTestState *qts = octane_start_args("-machine flash-strap=on");
    uint32_t word;
    uint64_t wide;

    g_assert_cmpuint(memtx_readl(qts, FLASH, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xffffffff);
    g_assert_cmpuint(memtx_readl(qts, FLASH + FLASH_SELECT_SIZE, &word), ==,
                     MEMTX_OK);
    g_assert_cmphex(word, ==, 0x12345678);
    /* Crossing from the empty select into the fitted one: ones, then data. */
    g_assert_cmpuint(memtx_readq(qts, FLASH + FLASH_SELECT_SIZE - 4, &wide),
                     ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, UINT64_C(0xffffffff12345678));
    octane_finish(qts);
}

static QTestState *octane_start_flash(const char *path,
                                     unsigned select, unsigned strap)
{
    g_autofree char *image = g_shell_quote(path);

    return qtest_initf(
        MEMTX_TEST_DEVICE "-vga none -M octane,flash-select=%s,flash-strap=%s,"
        "node0-flash=flash0 -m 64M -cpu R10000 "
        "-drive if=none,id=flash0,file=%s,format=raw",
        select ? "on" : "off", strap ? "on" : "off", image);
}

static void test_flash(gconstpointer data)
{
    unsigned select = GPOINTER_TO_UINT(data) >> 1;
    unsigned strap = GPOINTER_TO_UINT(data) & 1;
    bool lower = select == strap;
    uint64_t base = FLASH + (lower ? 0 : FLASH_SELECT_SIZE);
    uint64_t absent = FLASH + (lower ? FLASH_SELECT_SIZE : 0);
    g_autofree char *dir = g_dir_make_tmp("octane-flash-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "working.raw", NULL);
    g_autofree char *image = g_malloc(MiB);
    g_autofree char *stored = NULL;
    gsize size;
    QTestState *qts;
    uint16_t word;
    uint64_t wide;

    memset(image, 0xff, MiB);
    stw_be_p(image, 0x1234);
    stw_be_p(image + 64 * KiB, 0xabcd);
    g_assert_true(g_file_set_contents(path, image, MiB, NULL));
    qts = octane_start_flash(path, select, strap);
    g_assert_cmpuint(memtx_readw(qts, absent, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xffff);
    g_assert_cmpuint(memtx_readw(qts, base, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0x1234);
    g_assert_cmphex(qtest_readb(qts, base), ==, 0x12);
    g_assert_cmphex(qtest_readl(qts, base), ==, 0x1234ffff);
    g_assert_cmphex(qtest_readq(qts, base), ==,
                    UINT64_C(0x1234ffffffffffff));
    /* Across the two selects: the empty one reads high, the part its data. */
    g_assert_cmpuint(memtx_readq(qts, FLASH + FLASH_SELECT_SIZE - 4,
                                    &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, lower ? UINT64_C(0xffffffffffffffff) :
                                      UINT64_C(0xffffffff1234ffff));
    g_assert_cmphex(qtest_readw(qts, base + MiB), ==, 0x1234);
    g_assert_cmpuint(memtx_readq(qts, base + MiB - 4, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, UINT64_C(0xffffffff1234ffff));
    g_assert_cmpuint(memtx_writew(qts, base, 0x9090), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readw(qts, base), ==, 0x1234);
    qtest_writel(qts, BRIDGE_REG(0x020),
                 qtest_readl(qts, BRIDGE_REG(0x020)) | FLASH_WRITE_EN);
    g_assert_cmpuint(memtx_writeb(qts, base, 0x90), ==, MEMTX_ERROR);
    g_assert_cmpuint(memtx_writel(qts, base, 0x90909090), ==, MEMTX_ERROR);
    g_assert_cmpuint(memtx_writew(qts, base + 1, 0x9090), ==, MEMTX_ERROR);
    g_assert_cmpuint(memtx_writew(qts, absent, 0x9090), ==,
                     MEMTX_DECODE_ERROR);
    g_assert_cmpuint(memtx_writeq(qts, base + MiB - 4,
                                 UINT64_C(0x9090909090909090)), ==,
                     MEMTX_ERROR);
    qtest_writew(qts, base + MiB, 0x9090);
    g_assert_cmphex(qtest_readw(qts, base), ==, 0x00b0);
    g_assert_cmphex(qtest_readw(qts, base + 2), ==, 0x66a8);
    g_assert_cmphex(qtest_readw(qts, base + MiB), ==, 0x00b0);
    /* Sustained ID/status reads must never expose cached array bytes. */
    for (unsigned i = 0; i < 64; i++) {
        g_assert_cmphex(qtest_readw(qts, base), ==, 0x00b0);
    }
    qtest_writew(qts, base, 0x7070);
    for (unsigned i = 0; i < 64; i++) {
        g_assert_cmphex(qtest_readw(qts, base), ==, 0x0080);
    }
    qtest_writew(qts, base, 0xffff);
    /* Cached and callback reads agree through both aliases. */
    for (unsigned i = 0; i < 64; i++) {
        g_assert_cmphex(qtest_readw(qts, base + (i & 1) * MiB), ==, 0x1234);
    }

    /* Opcode-shaped data must complete the setup, not change read mode. */
    qtest_writew(qts, base, 0x4040);
    qtest_writew(qts, base + MiB + 0x20, 0x1290);
    qtest_writew(qts, base, 0x7070);
    g_assert_cmphex(qtest_readw(qts, base), ==, 0x80);
    qtest_writew(qts, base, 0xffff);
    g_assert_cmphex(qtest_readw(qts, base + 0x20), ==, 0x1290);
    g_assert_cmphex(qtest_readw(qts, base + MiB + 0x20), ==, 0x1290);
    qtest_writew(qts, base, 0x9090);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readw(qts, base), ==, 0x1234);
    g_assert_cmphex(qtest_readw(qts, base + 0x20), ==, 0x1290);
    g_assert_cmpuint(memtx_writew(qts, base, 0x9090), ==, MEMTX_ERROR);
    octane_finish(qts);

    qts = octane_start_flash(path, select, strap);
    g_assert_cmphex(qtest_readw(qts, base + 0x20), ==, 0x1290);
    qtest_writel(qts, BRIDGE_REG(0x020), FLASH_WRITE_EN);
    qtest_writew(qts, base + MiB + 64 * KiB, 0x2020);
    qtest_writew(qts, base + MiB + 64 * KiB, 0xd0d0);
    qtest_writew(qts, base, 0x7070);
    g_assert_cmphex(qtest_readw(qts, base), ==, 0x80);
    qtest_writew(qts, base, 0xffff);
    g_assert_cmphex(qtest_readw(qts, base + 64 * KiB), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, base + MiB + 64 * KiB), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, base), ==, 0x1234);
    g_assert_cmphex(qtest_readw(qts, base + 0x20), ==, 0x1290);
    octane_finish(qts);
    qts = octane_start_flash(path, select, strap);
    g_assert_cmphex(qtest_readw(qts, base + 64 * KiB), ==, 0xffff);
    g_assert_cmphex(qtest_readw(qts, base + 0x20), ==, 0x1290);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(path, &stored, &size, NULL));
    g_assert_cmpuint(size, ==, MiB);
    g_assert_cmphex(lduw_be_p(stored + 0x20), ==, 0x1290);
    g_assert_cmphex(lduw_be_p(stored + 64 * KiB), ==, 0xffff);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_flash_execute(void)
{
    const uint64_t address = FLASH;
    static const uint32_t code[] = {
        0x400a6000, 0x354a0080, 0x408a6000, /* Status.KX = 1 */
        0, 0, 0, 0,
        0x3c089600, 0x0008403c,             /* t0 = 0x9600000000000000 */
        0x3c092000, 0x35294000, 0x01094025, /* t0 |= RAM + 0x4000 */
        0x340a1357, 0xad0a0000,             /* RAM[0x4000] = 0x1357 */
        0x65090008, 0x01200008, 0,          /* Loop in RAM during programming */
    };
    g_autofree char *dir = g_dir_make_tmp("flash-execute-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "working.raw", NULL);
    g_autofree char *image = g_malloc(1 * MiB);
    QTestState *qts;

    memset(image, 0xff, 1 * MiB);
    for (unsigned i = 0; i < G_N_ELEMENTS(code); i++) {
        stl_be_p(image + 4 * i, code[i]);
    }
    g_assert_true(g_file_set_contents(path, image, MiB, NULL));
    qts = qtest_initf(MEMTX_TEST_DEVICE
        "-vga none -M octane,node0-flash=flash0 -m 64M -cpu R10000 "
        "-drive if=none,id=flash0,file=%s,format=raw "
        "-accel tcg,thread=single -S", path);
    qtest_writel(qts, RAM + 0x4008, 0x1000ffff);
    qtest_writel(qts, RAM + 0x400c, 0);
    for (unsigned pass = 0; pass < 2; pass++) {
        uint32_t result = 0;
        uint64_t entry_pc;
        SgiWait w;

        qtest_writel(qts, RAM + 0x4000, 0);
        entry_pc = octane_cpu_pc(qts);
        qtest_qmp_assert_success(qts, "{'execute':'cont'}");
        sgi_wait_start(&w, "flash execution pass %u", pass);
        do {
            result = qtest_readl(qts, RAM + 0x4000);
            if (result) {
                break;
            }
        } while (sgi_wait_continue(&w, 1000));
        qtest_qmp_assert_success(qts, "{'execute':'stop'}");
        if (result != (pass ? 0x0357 : 0x1357)) {
            g_autofree char *registers = qtest_hmp(qts, "info registers");

            g_test_message("flash execution pass %u, entry PC 0x%" PRIx64
                           ": %s", pass, entry_pc, registers);
        }
        g_assert_cmphex(result, ==, pass ? 0x0357 : 0x1357);
        if (!pass) {
            qtest_writel(qts, BRIDGE_REG(0x020),
                         qtest_readl(qts, BRIDGE_REG(0x020)) | FLASH_WRITE_EN);
            qtest_writew(qts, FLASH, 0x90);
            g_assert_cmphex(qtest_readw(qts, FLASH), ==, 0x00b0);
            g_assert_cmphex(qtest_readw(qts, FLASH + 2), ==, 0x66a8);
            qtest_writew(qts, FLASH, 0xff);
            g_assert_cmphex(qtest_readl(qts, address), ==, code[0]);
            qtest_writew(qts, address + 50, 0x40);
            qtest_writew(qts, address + 50, 0x0357);
            qtest_writew(qts, FLASH, 0x70);
            g_assert_cmphex(qtest_readw(qts, FLASH), ==, 0x80);
            qtest_writew(qts, FLASH, 0xff);
            g_assert_cmphex(qtest_readl(qts, address + 48), ==, 0x340a0357);
            qtest_system_reset(qts);
        }
    }
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_flash_cpu_program_benchmark(void)
{
    const unsigned words = 32768;
    static const uint32_t boot[] = {
        0x400a6000, 0x354a0080, 0x408a6000, /* Status.KX = 1 */
        0, 0, 0, 0,
        0x3c089600, 0x0008403c,
        0x3c092000, 0x35294000, 0x01094025,
        0x01000008, 0,                    /* Jump to XKPHYS RAM + 0x4000. */
    };
    static const uint32_t code[] = {
        0x3c089600, 0x0008403c,
        0x3c092000, 0x35295000, 0x01094025, /* Results at RAM + 0x5000. */
        0x3c09bfc3, 0x652a0002,             /* Array starts past sector. */
        0x340b0000, 0x340c8000,
        0x340d4040, 0x340e7070, 0x340fffff, 0x34100080,
        0x3971a55a,                       /* Halfword = i ^ 0xa55a. */
        0xa52d0000, 0xa5510000, 0xa52e0000,
        0x95320000, 0x1650000d, 0,          /* Bad status jumps to error 2. */
        0xa52f0000, 0x95520000,
        0x1651000c, 0,                    /* Bad readback jumps to error 3. */
        0x256b0001, 0x156cfff3, 0x654a0002,
        0xad0b0004, 0x34090001, 0xad090000, /* Completed word count, success. */
        0x1000ffff, 0,
        0x340c0002, 0x10000002, 0,
        0x340c0003,
        0xad0b0004, 0xad120008, 0xad11000c, 0xad0c0000,
        0x1000ffff, 0,
    };
    g_autofree char *dir =
        g_dir_make_tmp("octane-flash-cpu-bench-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "working.raw", NULL);
    g_autofree char *quoted = g_shell_quote(path);
    g_autofree char *image = g_malloc(MiB);
    uint8_t ram_code[sizeof(code)];
    QTestState *qts;
    uint32_t result = 0;
    int64_t started, elapsed;
    SgiWait w;

    memset(image, 0xff, MiB);
    for (unsigned i = 0; i < G_N_ELEMENTS(boot); i++) {
        stl_be_p(image + 4 * i, boot[i]);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(code); i++) {
        stl_be_p(ram_code + 4 * i, code[i]);
    }
    g_assert_true(g_file_set_contents(path, image, MiB, NULL));
    qts = qtest_initf(MEMTX_TEST_DEVICE
        "-vga none -M octane,node0-flash=flash0 -m 64M -cpu R10000 "
        "-drive if=none,id=flash0,file=%s,format=raw "
        "-accel tcg,thread=single -S -icount shift=3,align=off,sleep=off "
        "-rtc clock=host", quoted);
    qtest_memwrite(qts, RAM + 0x4000, ram_code, sizeof(ram_code));
    qtest_writel(qts, RAM + 0x5000, 0);
    qtest_writel(qts, BRIDGE_REG(0x020), FLASH_WRITE_EN);
    started = g_get_monotonic_time();
    /*
     * The program's completion word is the only verdict. How long the
     * vCPU thread takes depends on the host, so the wait only bounds a
     * hang and the rate below is reported, never asserted.
     */
    sgi_wait_start(&w, "flash halfword programs");
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    do {
        result = qtest_readl(qts, RAM + 0x5000);
        if (result) {
            break;
        }
    } while (sgi_wait_continue(&w, 10000));
    elapsed = g_get_monotonic_time() - started;
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    if (result != 1) {
        g_test_message("CPU batch: result %u, word %u, "
                       "read 0x%x, expected 0x%x",
                       result, qtest_readl(qts, RAM + 0x5004),
                       qtest_readl(qts, RAM + 0x5008),
                       qtest_readl(qts, RAM + 0x500c));
    }
    g_assert_cmpuint(result, ==, 1);
    g_assert_cmpuint(qtest_readl(qts, RAM + 0x5004), ==, words);
    g_test_message("TCG node0-flash, icount shift=3: %u halfword programs in %"
                   PRIi64 " us, %.1f words/s, MALLOC_PERTURB_=%s",
                   words, elapsed,
                   words * (double)G_TIME_SPAN_SECOND / MAX(elapsed, 1),
                   g_getenv("MALLOC_PERTURB_") ?: "unset");
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static char *octane_blockdev(const char *node, const char *path);
static void octane_make_store(const char *path, size_t size, uint8_t fill,
                              uint16_t mark);

/* A machine whose boot flash is the raw file @path, as a launcher binds it. */
static QTestState *octane_start_bound_flash(const char *path, const char *extra)
{
    g_autofree char *node = octane_blockdev("flash", path);

    return qtest_initf(MEMTX_TEST_DEVICE
                       "-vga none -M octane,node0-flash=flash "
                       "-m 64M -cpu R10000 -blockdev %s %s", node, extra);
}

/*
 * A machine with bound boot flash migrates as the SN machines' do: the
 * part's command state and array travel with the machine, the destination
 * reads what the source programmed, and both programs reach the shared
 * file. The source is left in read-status mode, so the destination must
 * also restore the part's non-array read mode, not just its bytes.
 */
static void test_flash_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("octane-flash-migrate-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "node0-flash.raw", NULL);
    g_autofree char *socket = g_build_filename(dir, "migrate.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *incoming = g_strdup_printf("-incoming %s", uri);
    g_autofree char *stored = NULL;
    QTestState *from, *to;
    gsize size;

    octane_make_store(path, MiB, 0xff, 0x1234);
    from = octane_start_bound_flash(path, "");
    to = octane_start_bound_flash(path, incoming);
    qtest_writel(from, BRIDGE_REG(0x020),
                 qtest_readl(from, BRIDGE_REG(0x020)) | FLASH_WRITE_EN);
    qtest_writew(from, FLASH, 0x4040);
    qtest_writew(from, FLASH + 0x20, 0x1290);
    qtest_writew(from, FLASH, 0x7070);
    g_assert_cmphex(qtest_readw(from, FLASH), ==, 0x0080);

    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    /* Still in read-status mode, then the programmed word and the image. */
    g_assert_cmphex(qtest_readw(to, FLASH), ==, 0x0080);
    qtest_writew(to, FLASH, 0xffff);
    g_assert_cmphex(qtest_readw(to, FLASH), ==, 0x1234);
    g_assert_cmphex(qtest_readw(to, FLASH + 0x20), ==, 0x1290);
    qtest_writew(to, FLASH, 0x4040);
    qtest_writew(to, FLASH + 0x40, 0x5678);
    qtest_writew(to, FLASH, 0xffff);
    g_assert_cmphex(qtest_readw(to, FLASH + 0x40), ==, 0x5678);
    qtest_quit(from);
    qtest_quit(to);

    g_assert_true(g_file_get_contents(path, &stored, &size, NULL));
    g_assert_cmpuint(size, ==, MiB);
    g_assert_cmphex(lduw_be_p(stored), ==, 0x1234);
    g_assert_cmphex(lduw_be_p(stored + 0x20), ==, 0x1290);
    g_assert_cmphex(lduw_be_p(stored + 0x40), ==, 0x5678);
    g_unlink(socket);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_flash_storage_rejections(void)
{
    g_autofree char *dir = g_dir_make_tmp("octane-flash-storage-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "working.raw", NULL);
    g_autofree char *image = g_malloc(MiB);
    g_autofree char *drive = g_strdup_printf(
        "if=none,id=flash0,file=%s,format=raw", path);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "octane,node0-flash=flash0", "-m",
        "64M", "-cpu", "R10000", "-drive", drive, "-display", "none",
        "-qmp", "stdio", NULL
    };

    memset(image, 0xff, MiB);
    g_assert_true(g_file_set_contents(path, image, MiB, NULL));
    g_assert_cmpint(truncate(path, MiB - 512), ==, 0);
    assert_qtest_launch_rejected(args, "octane: node0-flash is 1048064 bytes; it "
                                 "must be exactly 1048576");
    g_assert_cmpint(truncate(path, MiB + 512), ==, 0);
    assert_qtest_launch_rejected(args, "octane: node0-flash is 1049088 bytes; it "
                                 "must be exactly 1048576");
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_flash_backend_error(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree char *config = NULL;
    g_autofree char *image = NULL;

    if (g_test_subprocess()) {
        g_autofree char *drive = g_strdup_printf(
            "blkdebug:%s:%s", g_getenv("OCTANE_DEBUG_CONFIG"),
            g_getenv("OCTANE_WORKING_IMAGE"));
        g_autofree char *quoted = g_shell_quote(drive);
        QTestState *qts = qtest_initf(
            MEMTX_TEST_DEVICE "-vga none -M octane,node0-flash=flash0 "
            "-m 64M -cpu R10000 -drive if=none,id=flash0,file=%s,format=raw",
            quoted);
        g_autoptr(QDict) status = NULL;

        qtest_qmp_assert_success(qts, "{'execute':'cont'}");
        qtest_writel(qts, BRIDGE_REG(0x020), FLASH_WRITE_EN);
        qtest_writew(qts, FLASH + 0x20, 0x40);
        qtest_writew(qts, FLASH + 0x20, 0x1234);
        status = qtest_qmp_assert_success_ref(qts,
            "{'execute':'query-status'}");
        g_assert_true(qdict_get_bool(status, "running"));
        g_assert_cmpstr(qdict_get_str(status, "status"), ==, "running");
        qtest_writew(qts, FLASH, 0xff);
        g_assert_cmphex(qtest_readw(qts, FLASH + 0x20), ==, 0x1234);
        qtest_quit(qts);
        return;
    }

    dir = g_dir_make_tmp("octane-flash-error-XXXXXX", NULL);
    path = g_build_filename(dir, "working.raw", NULL);
    config = g_build_filename(dir, "blkdebug.conf", NULL);
    image = g_malloc(MiB);
    memset(image, 0xff, MiB);
    g_assert_true(g_file_set_contents(path, image, MiB, NULL));
    g_assert_true(g_file_set_contents(config,
        "[inject-error]\nevent = \"write_aio\"\n"
        "errno = \"5\"\nonce = \"on\"\n", -1, NULL));
    g_setenv("OCTANE_WORKING_IMAGE", path, true);
    g_setenv("OCTANE_DEBUG_CONFIG", config, true);
    g_test_trap_subprocess(NULL, SGI_WAIT_S * G_TIME_SPAN_SECOND, 0);
    g_test_trap_assert_passed();
    g_test_trap_assert_stderr("*Could not update PFLASH:*");
    g_unsetenv("OCTANE_WORKING_IMAGE");
    g_unsetenv("OCTANE_DEBUG_CONFIG");
    g_assert_cmpint(g_unlink(config), ==, 0);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_rad_pci_identity(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();

    g_assert_cmphex(qtest_readl(qts, CFG(3)), ==, RAD_PCI_ID);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8), ==, RAD_REVISION);
    /*
     * Status: slow DEVSEL and fast back-to-back capable, as the reference
     * Octane2's chip reads at 0x1f023004 (0x04800006 after its PROM).
     */
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 4) >> 16, ==, RAD_PCI_STATUS);
    qtest_writel(qts, CFG(3) + 4, 0xffff0000);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 4) >> 16, ==, RAD_PCI_STATUS);
    qtest_writel(qts, CFG(3) + 8, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8), ==, RAD_REVISION);
    qtest_writel(qts, CFG(3) + 8, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8), ==, RAD_REVISION);

    qtest_writel(qts, CFG(3) + 0x10, RAD_PCI_BAR0);
    qtest_writel(qts, CFG(3) + 4, 6);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 0x10), ==, RAD_PCI_BAR0);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 4) & 0xffff, ==, 6);
    /* Machine reset also reaches PCI bus reset and clears writable config. */
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 4), ==,
                    (uint32_t)RAD_PCI_STATUS << 16);
    g_assert_cmphex(qtest_readl(qts, CFG(3)), ==, RAD_PCI_ID);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8), ==, RAD_REVISION);
    qtest_writel(qts, CFG(3) + 8, 0x04010070);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8), ==, RAD_REVISION);
    octane_finish(qts);
}

static void test_rad_pci(void)
{
    QTestState *qts = octane_start();
    uint32_t value;

    g_assert_cmphex(qtest_readl(qts, CFG(3)), ==, RAD_PCI_ID);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8) & 0xff, ==, RAD_REVISION);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);

    /* BAR sizing is a model property, not a physical-card measurement. */
    qtest_writel(qts, CFG(3) + 0x10, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 0x10), ==, 0xffffe000);
    qtest_writel(qts, CFG(3) + 0x10, RAD_PCI_BAR0);
    qtest_writel(qts, CFG(3) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 3 + 4, 0x1130);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 0x10), ==, RAD_PCI_BAR0);
    /* A failed RAD read propagates even with Bridge error reporting masked. */
    g_assert_cmpuint(memtx_readl(qts, RAD_BAR0, &value), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & (1u << 15), ==, 0);
    g_assert_cmpuint(memtx_readl(qts, RAD_BAR0 + 0x30, &value), ==,
                     MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(2)), ==, 0x000310a9);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);

    octane_finish(qts);
}

static void octane_rad_map(QTestState *qts)
{
    qtest_writel(qts, CFG(3) + 0x10, RAD_PCI_BAR0);
    qtest_writel(qts, CFG(3) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 3 + 4, 0x1130);
}


static const struct {
    uint16_t offset;
    uint32_t value;
} octane_rad_startup_words[] = {
    { 0x44, 0xa0000008 }, { 0x48, 0x10 }, { 0x4c, 0x03000000 },
    { 0x50, 0x60000000 }, { 0x54, 0x4000000c }, { 0x70, 0x1440 },
    { 0x74, 0x08000010 }, { 0x78, 0x00fac688 }, { 0x7c, 0xd6d6d6d6 },
    { 0x80, 0xffe20000 }, { 0x88, 3 }, { 0x8c, 2 }, { 0x90, 2 },
    { 0xa0, 0x02000001 }, { 0xa4, 0x12345678 }, { 0xa8, 1 },
    { 0xac, 2 }, { 0xb0, 3 }, { 0xb4, 4 }, { 0xb8, 0x9fffffff },
    { 0xbc, 0x9fffffff }, { 0x4d0, 0xa000d000 }, { 0x4d8, 0xa000d800 },
    { 0x4e0, 0xa000e000 }, { 0x4e8, 0xa000e800 }, { 0x4f0, 0xa000f000 },
};

static bool octane_rad_subcode_word(unsigned offset)
{
    return offset >= 0x1000 && offset <= 0x1218 &&
           offset != 0x1078 && offset != 0x10f8;
}

static uint64_t octane_rad_subcode_pattern(unsigned offset)
{
    return UINT64_C(0x0123456789abcdef) ^ ((uint64_t)offset << 32) ^ offset;
}

static void octane_rad_startup_program(QTestState *qts)
{
    for (unsigned i = 0; i < ARRAY_SIZE(octane_rad_startup_words); i++) {
        qtest_writel(qts, RAD_BAR0 + octane_rad_startup_words[i].offset,
                     octane_rad_startup_words[i].value);
    }
    for (unsigned offset = 0x1000; offset <= 0x1218; offset += 8) {
        if (octane_rad_subcode_word(offset)) {
            qtest_writeq(qts, RAD_BAR0 + offset,
                         octane_rad_subcode_pattern(offset));
        }
    }
}

static void octane_rad_startup_check(QTestState *qts, bool reset)
{
    for (unsigned i = 0; i < ARRAY_SIZE(octane_rad_startup_words); i++) {
        g_assert_cmphex(qtest_readl(qts,
                        RAD_BAR0 + octane_rad_startup_words[i].offset), ==,
                        reset ? 0 : octane_rad_startup_words[i].value);
    }
    for (unsigned offset = 0x1000; offset <= 0x1218; offset += 8) {
        if (octane_rad_subcode_word(offset)) {
            g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + offset), ==,
                            reset ? 0 : octane_rad_subcode_pattern(offset));
        }
    }
}

static void test_rad_startup_storage(void)
{
    QTestState *qts = octane_start();
    static const struct { unsigned offset; uint32_t value; } sequence[] = {
        { 0x80, 0xffffffff }, { 0x80, 0xffe3cffe },
        { 0x80, 0xffe3c0fe }, { 0x80, 0xffe24070 },
        { 0x80, 0xffe20000 }, { 0x70, 0x1500 }, { 0x70, 0x1540 },
        { 0x70, 0x1440 }, { 0x70, 0x1540 }, { 0x88, 3 },
        { 0x88, 2 }, { 0x88, 0 }, { 0x7c, 0xc0c0c0c0 },
        { 0x70, 0x480 }, { 0x80, 0xfffffffe },
        { 0x80, 0xffffcbfc }, { 0x80, 0xffff8bfc },
        { 0xa8, 0x13579bdf }, { 0xac, 0x2468ace0 },
        { 0xb0, 0x89abcdef }, { 0xb4, 0xfedcba98 },
    };

    octane_rad_map(qts);
    octane_rad_startup_check(qts, true);
    for (unsigned i = 0; i < ARRAY_SIZE(sequence); i++) {
        qtest_writel(qts, RAD_BAR0 + sequence[i].offset, sequence[i].value);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + sequence[i].offset), ==,
                        sequence[i].value);
    }
    octane_rad_startup_program(qts);
    octane_rad_startup_check(qts, false);
    qtest_writeq(qts, RAD_BAR0 + 0x1060, 0);
    qtest_writeq(qts, RAD_BAR0 + 0x10e0, 0);
    for (unsigned offset = 0x1000; offset <= 0x1218; offset += 8) {
        if (octane_rad_subcode_word(offset)) {
            g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + offset), ==,
                            offset == 0x1060 || offset == 0x10e0 ? 0 :
                            octane_rad_subcode_pattern(offset));
        }
    }
    qtest_system_reset(qts);
    octane_rad_map(qts);
    octane_rad_startup_check(qts, true);
    octane_finish(qts);
}

static void test_rad_subcode_width_swap(void)
{
    QTestState *qts = octane_start();
    const uint64_t value = UINT64_C(0x0123456789abcdef);
    const uint64_t sentinel = UINT64_C(0xfedcba9876543210);

    /*
     * Under every width and swap setting the Bridge's tables pair a store
     * and a load the same way, so a word load finds a doubleword's halves
     * as big-endian memory would hold them: the more significant at +0.
     */
    const uint32_t low = value >> 32;
    const uint32_t high = (uint32_t)value;

    octane_rad_map(qts);
    for (unsigned mode = 0; mode < 4; mode++) {
        uint32_t config = 0x1130 | ((mode & 1) ? 1u << 22 : 0) |
                          ((mode & 2) ? 1u << 13 : 0);

        qtest_writel(qts, BRIDGE_REG(0x218), config);
        for (unsigned offset = 0x1000; offset <= 0x1218; offset += 8) {
            uint64_t pattern = octane_rad_subcode_pattern(offset);

            if (!octane_rad_subcode_word(offset)) {
                continue;
            }
            qtest_writeq(qts, RAD_BAR0 + offset, pattern);
            g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + offset), ==, pattern);
            g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + offset), ==,
                            pattern >> 32);
            g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + offset + 4), ==,
                            (uint32_t)pattern);
        }
        qtest_writeq(qts, RAD_BAR0 + 0x1100, sentinel);
        g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + 0x1100), ==, sentinel);
        qtest_writeq(qts, RAD_BAR0 + 0x1110, sentinel);
        qtest_writeq(qts, RAD_BAR0 + 0x1108, value);
        g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + 0x1108), ==, value);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1108), ==, low);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x110c), ==, high);
        /* Independent halves must preserve their neighbor at the BAR. */
        qtest_writel(qts, RAD_BAR0 + 0x1108, 0x13579bdf);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x110c), ==, high);
        qtest_writel(qts, RAD_BAR0 + 0x110c, 0x2468ace0);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1108), ==, 0x13579bdf);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x110c), ==, 0x2468ace0);
        for (unsigned dma = 0; dma < 4; dma++) {
            qtest_writel(qts, RAD_BAR0 + 0x1108, 0x13579bdf);
            qtest_writel(qts, BRIDGE_REG(0x218), config | (dma << 19));
            g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1108), ==,
                            0x13579bdf);
            qtest_writeq(qts, RAD_BAR0 + 0x1108, value);
            g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + 0x1108), ==, value);
            g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1108), ==, low);
            g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x110c), ==, high);
        }
        g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + 0x1100), ==, sentinel);
        g_assert_cmphex(qtest_readq(qts, RAD_BAR0 + 0x1110), ==, sentinel);
    }
    octane_finish(qts);
}

static void octane_rad_status_program(QTestState *qts, uint64_t base,
                                      uint32_t limit)
{
    qtest_writel(qts, RAD_BAR0 + 0x500, base);
    qtest_writel(qts, RAD_BAR0 + 0x528, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x504, limit);
    qtest_writel(qts, RAD_BAR0 + 0x4b4, base);
    qtest_writel(qts, RAD_BAR0 + 0x4b8, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x4bc, limit);
}

static void test_rad_status_direct(void)
{
    QTestState *qts = octane_start_args_fresh_64("");
    const uint64_t buffer = RAM + 0x8000;

    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, BRIDGE_REG(0x030), 8u << 16);
    qtest_writel(qts, BRIDGE_REG(0x038), 0x80);
    qtest_writel(qts, BRIDGE_REG(0x130 + 8 * 3), 16);
    qtest_writel(qts, BRIDGE_REG(0x118), RAD_PIN);
    qtest_writel(qts, BRIDGE_REG(0x108), RAD_PIN);
    qtest_writeq(qts, HEART + 0x10000, UINT64_MAX);
    qtest_memset(qts, buffer - 4, 0xa5, 0x88);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, 0x01020304ULL * 960);
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0xa5a5a5a5);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x70), ==, 0x01020304);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x78), ==, 0);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0x80080000);
    g_assert_cmphex(qtest_readl(qts, buffer + 4), ==, 0xa5a5a5a5);
    g_assert_cmphex(qtest_readl(qts, buffer - 4), ==, 0xa5a5a5a5);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x80), ==, 0xa5a5a5a5);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }
    qtest_quit(qts);
}

static void test_rad_status_primary_only(gconstpointer data)
{
    bool secondary = GPOINTER_TO_INT(data);
    QTestState *qts = octane_start();
    const uint64_t buffer = RAM + 0x8000;
    const uint64_t other = RAM + 0x9000;

    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_memset(qts, buffer, 0xa5, 0x80);
    qtest_memset(qts, other, 0xa5, 0x80);
    qtest_writel(qts, RAD_BAR0 + 0x500, 0xa0008000);
    qtest_writel(qts, RAD_BAR0 + 0x528, 0);
    qtest_writel(qts, RAD_BAR0 + 0x504, 0xfffffffc);
    if (secondary) {
        qtest_writel(qts, RAD_BAR0 + 0x4b4, 0xa0009000);
        qtest_writel(qts, RAD_BAR0 + 0x4b8, 0x12345678);
        qtest_writel(qts, RAD_BAR0 + 0x4bc, 0xffffc078);
    }
    g_assert_cmpuint(memtx_writel(qts, RAD_BAR0 + 0x5c, 0x40001), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0x80080000);
    g_assert_cmphex(qtest_readl(qts, other + 0x7c), ==, 0xa5a5a5a5);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4b4), ==,
                    secondary ? 0xa0009000 : 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4b8), ==,
                    secondary ? 0x12345678 : 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4bc), ==,
                    secondary ? 0xffffc078 : 0);

    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x1fffc);
    qtest_writel(qts, buffer + 0x7c, 0xa5a5a5a5);
    qtest_writel(qts, RAD_BAR0 + 0x504, 0xffffc078);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0xa5a5a5a5);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, 0x1fffc);
    qtest_writel(qts, RAD_BAR0 + 0x504, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x500, 0);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0xa5a5a5a5);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, 0x1fffc);
    octane_finish(qts);
}

static void octane_rad_output_program(QTestState *qts, uint64_t base)
{
    qtest_writel(qts, RAD_BAR0 + 0x4f8, base);
    qtest_writel(qts, RAD_BAR0 + 0x524, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x4fc, 0xfffff008);
    qtest_writel(qts, RAD_BAR0 + 0x40c, base);
    qtest_writel(qts, RAD_BAR0 + 0x410, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x414, 0xfffff008);
}

static void test_rad_status_routes(void)
{
    QTestState *qts = octane_start();
    const uint64_t buffer = RAM + 0x8000;
    const uint64_t page = RAM + 0x9000;

    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, 0x01020304ULL * 960);
    for (unsigned swap = 0; swap < 4; swap++) {
        qtest_writel(qts, BRIDGE_REG(0x218), 0x1130 | (swap << 19));
        qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
        octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
        qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
        g_assert_cmphex(qtest_readl(qts, buffer + 0x70), ==,
                        swap & 1 ? 0x04030201 : 0x01020304);
        qtest_writeq(qts, BRIDGE + 0x10000, buffer | 0x801);
        octane_rad_status_program(qts, 0x40000000, 0xfffffffc);
        qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
        g_assert_cmphex(qtest_readl(qts, buffer + 0x70), ==,
                        swap & 2 ? 0x04030201 : 0x01020304);
    }
    qtest_writel(qts, BRIDGE_REG(0x218), 0x1130);
    octane_rad_status_program(qts, 0x8000000020008000ULL, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0x80080000);

    /* The two virtual pages deliberately name nonadjacent RAM pages. */
    qtest_writeq(qts, BRIDGE + 0x10000, buffer | 0x801);
    qtest_writeq(qts, BRIDGE + 0x10008, (RAM + 0xb000) | 0x801);
    octane_rad_status_program(qts, 0x40000fc0, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAM + 0xb03c), ==, 0x80080000);
    qtest_memset(qts, page, 0xa5, 0x80);
    qtest_writel(qts, BRIDGE_REG(0x080), 9u << 20);
    octane_rad_status_program(qts, 0xa0009000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, page + 0x7c), ==, 0xa5a5a5a5);
    qtest_writeq(qts, BRIDGE + 0x10000, 0);
    octane_rad_status_program(qts, 0x40000000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, page + 0x7c), ==, 0xa5a5a5a5);

    /* Mirrors succeed before the final page's invalid translation fails. */
    qtest_memset(qts, RAM + 0x8f88, 0xa5, 0x78);
    qtest_writeq(qts, BRIDGE + 0x10000, buffer | 0x801);
    qtest_writeq(qts, BRIDGE + 0x10008, 0);
    octane_rad_status_program(qts, 0x40000f88, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8ff8), ==, 0x01020304);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8ffc), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x9004), ==, 0xa5a5a5a5);
    octane_finish(qts);
}

static void test_rad_output_clock(void)
{
    QTestState *qts = octane_start_args_fresh_64("");
    const uint64_t buffer = RAM + 0x8000;
    uint32_t count;

    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, BRIDGE_REG(0x030), 8u << 16);
    qtest_writel(qts, BRIDGE_REG(0x038), 0x80);
    qtest_writel(qts, BRIDGE_REG(0x130 + 8 * 3), 16);
    qtest_writel(qts, BRIDGE_REG(0x118), RAD_PIN);
    qtest_writel(qts, BRIDGE_REG(0x108), RAD_PIN);
    qtest_writeq(qts, HEART + 0x10000, UINT64_MAX);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x80, 1);
    qtest_writel(qts, RAD_BAR0 + 0x4c, 1);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 22675);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==,
                    (1u << 18) | ((1022676 / 960) & 0x3ffff));
    qtest_clock_step(qts, 24977324);
    count = 1102;
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, count);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==, count << 4);
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x38), ==,
                    0xa000a000 + (count * 8) % 4096);
    for (unsigned i = 0; i < 8; i++) {
        if (i != 7) {
            g_assert_cmphex(qtest_readl(qts, buffer + 8 * i), ==, 0);
        }
    }
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, count);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 22676);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, count + 1);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x38), ==, 0xa000a008);
    qtest_clock_step(qts, 400000000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==,
                     (count + 1 + 17640) & 0x3fff);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }
    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4f8), ==, 0);
    qtest_quit(qts);
}

static void octane_rad_input_program(QTestState *qts, uint64_t base,
                                     uint32_t ctrl)
{
    qtest_writel(qts, RAD_BAR0 + 0x4d0, base);
    qtest_writel(qts, RAD_BAR0 + 0x510, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x4d4, ctrl);
    qtest_writel(qts, RAD_BAR0 + 0x400, base);
    qtest_writel(qts, RAD_BAR0 + 0x404, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x408, ctrl);
}

/*
 * IRIX opens analog input for recording clients and for demos with voice
 * input. Its status servicer turns the input pointer in status slot +0x10
 * into the ring's write index, so the engine must run and publish a pointer
 * inside the ring once enabled.
 */
static void test_rad_input_clock(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    const uint64_t buffer = RAM + 0x8000;
    const uint64_t ring = RAM + 0xa000;
    int fd = g_file_open_tmp("octane-rad-input-XXXXXX", &log_path, NULL);
    uint8_t memory[0x1000];
    uint32_t count;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", quoted);
    qts = octane_start_args_fresh_64(extra);
    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_memset(qts, ring, 0xa5, sizeof(memory));

    /* The output's tag in the input's control word names no input ring. */
    octane_rad_input_program(qts, 0xa000a000, 0xfffff008);
    qtest_writel(qts, RAD_BAR0 + 0x4c, 0x03000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4c), ==, 0);

    /* The board-12 interface word and the logged IRIX ring, tag 0, 4 KiB. */
    octane_rad_input_program(qts, 0xa000a000, 0xfffff000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x510), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4d4), ==, 0xfffff000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x408), ==, 0xfffff000);
    qtest_writel(qts, RAD_BAR0 + 0x4c, 0x03000000);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x14), ==, 0);
    qtest_writel(qts, RAD_BAR0 + 0x4c, 0x03000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4c), ==, 0x03000001);
    qtest_clock_step(qts, 22675);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x14), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x14), ==,
                    (1u << 18) | ((1022676 / 960) & 0x3ffff));
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==, 1u << 18);

    /* With no host input a frame is silence; the ring past it is not. */
    qtest_memread(qts, ring, memory, sizeof(memory));
    for (unsigned i = 0; i < sizeof(memory); i++) {
        g_assert_cmphex(memory[i], ==, i < 8 ? 0 : 0xa5);
    }

    /* A running ring cannot be reprogrammed. */
    qtest_writel(qts, RAD_BAR0 + 0x4d0, 0xa000b000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4d0), ==, 0xa000a000);

    qtest_clock_step(qts, 24977324);
    count = 1102;
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x14) >> 18, ==, count);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==, count << 18);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);

    /* More than two laps: the whole ring now holds silence. */
    qtest_memread(qts, ring, memory, sizeof(memory));
    for (unsigned i = 0; i < sizeof(memory); i++) {
        g_assert_cmphex(memory[i], ==, 0);
    }
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x10), ==,
                    0xa000a000 + count * 8 % 4096);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x38), ==, 0);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x54), ==,
                    qtest_readl(qts, RAD_BAR0 + 0x14));

    /* Disable holds the count; the interface word keeps its other bits. */
    qtest_writel(qts, RAD_BAR0 + 0x4c, 0x03000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4c), ==, 0x03000000);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x14) >> 18, ==, count);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }

    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x14), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4d0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x408), ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x4c "
                                 "value 0x3000001"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x4d0 "
                                 "value 0xa000b000"));
    g_assert_null(strstr(log, "at 0x510"));
    g_assert_null(strstr(log, "at 0x4d4"));
    g_assert_null(strstr(log, "at 0x400"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

static void G_GNUC_PRINTF(3, 4)
octane_rad_log_check(const char *log, bool present, const char *format, ...)
{
    g_autofree char *needle = NULL;
    va_list ap;

    va_start(ap, format);
    needle = g_strdup_vprintf(format, ap);
    va_end(ap);
    g_assert_true(!!strstr(log, needle) == present);
}

static void octane_rad_digital_in_program(QTestState *qts, bool adat,
                                          uint64_t base, uint32_t ctrl)
{
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x4c0 : 0x4c8), base);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x508 : 0x50c), base >> 32);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x4c4 : 0x4cc), ctrl);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x430 : 0x418), base);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x434 : 0x41c), base >> 32);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x438 : 0x420), ctrl);
}

/*
 * IRIX opens a digital input when a client records from it, and turns the
 * input's status-slot pointer (+0x08 AES3, +0x00 ADAT) into the ring's write
 * index. A refused enable leaves that pointer at zero, which gives an index
 * far outside the ring, and the kernel's next copy runs off the end of the
 * client's buffer and panics the guest. Once enabled with the driver's ring
 * the input must run on its 48 kHz default with no source, filling the ring
 * with silence and publishing a pointer inside it.
 */
static void test_rad_digital_input(gconstpointer data)
{
    const bool adat = GPOINTER_TO_INT(data);
    const unsigned enable = adat ? 0x44 : 0x48;
    const unsigned idle = adat ? 0xa0000008 : 0x10;
    const unsigned lo = adat ? 0x4c0 : 0x4c8;
    const unsigned ctrl_reg = adat ? 0x4c4 : 0x4cc;
    const unsigned hi_reg = adat ? 0x508 : 0x50c;
    const unsigned set_b_lo = adat ? 0x430 : 0x418;
    const unsigned set_b_ctrl = adat ? 0x438 : 0x420;
    const unsigned pos_a = adat ? 0x04 : 0x0c;
    const unsigned pos_b = adat ? 0x08 : 0x10;
    const unsigned slot_ptr = adat ? 0x00 : 0x08;
    const uint32_t ctrl = adat ? 0xffffc020 : 0xfffff010;
    const uint32_t wrong = adat ? 0xfffff010 : 0xfffff000;
    const unsigned ring_len = adat ? 0x4000 : 0x1000;
    const unsigned frame = adat ? 32 : 8;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree uint8_t *memory = g_malloc(ring_len);
    QTestState *qts;
    const uint64_t buffer = RAM + 0x8000;
    const uint64_t ring = RAM + 0xa000;
    const uint32_t base = 0xa000a000;
    int fd = g_file_open_tmp("octane-rad-digital-in-XXXXXX", &log_path, NULL);
    uint32_t count;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", quoted);
    qts = octane_start_args_fresh_64(extra);
    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_memset(qts, ring, 0xa5, ring_len);

    /* IRIX's start-up word leaves the input stopped. */
    qtest_writel(qts, RAD_BAR0 + enable, idle);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enable), ==, idle);

    /* The other digital input's tag in the control word names no ring. */
    octane_rad_digital_in_program(qts, adat, base, wrong);
    qtest_writel(qts, RAD_BAR0 + enable, idle | 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enable), ==, idle);
    /* Set B must repeat set A. */
    octane_rad_digital_in_program(qts, adat, base, ctrl);
    qtest_writel(qts, RAD_BAR0 + set_b_lo, base + 0x1000);
    qtest_writel(qts, RAD_BAR0 + enable, idle | 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enable), ==, idle);

    /* The ring IRIX programs: 4 KiB tag 2 or 16 KiB tag 4. */
    octane_rad_digital_in_program(qts, adat, base, ctrl);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + lo), ==, base);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + hi_reg), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + ctrl_reg), ==, ctrl);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + set_b_ctrl), ==, ctrl);
    qtest_writel(qts, RAD_BAR0 + enable, idle | 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enable), ==, idle | 1);
    qtest_clock_step(qts, 20833);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + pos_a) >> 18, ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + pos_a) >> 18, ==, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + pos_b) >> 18, ==, 1);

    /* With no source a frame is silence; the ring past it is not. */
    qtest_memread(qts, ring, memory, ring_len);
    for (unsigned i = 0; i < ring_len; i++) {
        g_assert_cmphex(memory[i], ==, i < frame ? 0 : 0xa5);
    }

    /* A running ring cannot be reprogrammed. */
    qtest_writel(qts, RAD_BAR0 + lo, 0xa000b000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + lo), ==, base);

    /* 25 ms at 48 kHz: 1200 frames, past two laps of the 512-frame ring. */
    qtest_clock_step(qts, 24979166);
    count = 1200;
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + pos_a) >> 18, ==, count);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + pos_b) >> 18, ==, count);
    qtest_memread(qts, ring, memory, ring_len);
    for (unsigned i = 0; i < ring_len; i++) {
        g_assert_cmphex(memory[i], ==, 0);
    }
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + slot_ptr), ==,
                    base + count * frame % ring_len);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0x80080000);

    /* Disable holds the count; the register keeps its other bits. */
    qtest_writel(qts, RAD_BAR0 + enable, idle);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enable), ==, idle);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + pos_a) >> 18, ==, count);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }

    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + pos_a), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enable), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + lo), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + set_b_ctrl), ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    octane_rad_log_check(log, true, "unsupported 4-byte BAR0 write at 0x%x "
                         "value 0x%x", enable, idle | 1);
    octane_rad_log_check(log, true, "unsupported 4-byte BAR0 write at 0x%x "
                         "value 0xa000b000", lo);
    octane_rad_log_check(log, false, "at 0x%x", hi_reg);
    octane_rad_log_check(log, false, "at 0x%x", ctrl_reg);
    octane_rad_log_check(log, false, "at 0x%x", set_b_ctrl);
    g_assert_null(strstr(log, "DMA at"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/* The digital channels have no host voice, so a bound audiodev is refused. */
static void test_rad_digital_audiodev_refused(void)
{
    const char *properties[] = { "aes-audiodev", "adat-audiodev" };

    for (unsigned i = 0; i < ARRAY_SIZE(properties); i++) {
        g_autofree char *extra = g_strdup_printf(
            "-bios %s -audiodev none,id=radnone "
            "-global sgi-rad1-octane.%s=radnone", flash_path, properties[i]);

        octane_storage_rejected("octane", extra,
                                "aes-audiodev and adat-audiodev unsupported");
    }
}

static void octane_rad_digital_out_program(QTestState *qts, bool adat,
                                           uint64_t base, uint32_t ctrl)
{
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x4e8 : 0x4f0), base);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x51c : 0x520), base >> 32);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x4ec : 0x4f4), ctrl);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x43c : 0x424), base);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x440 : 0x428), base >> 32);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x444 : 0x42c), ctrl);
}

/*
 * Discreet Flame 7.6 opens the AES3 and ADAT outputs through IRIX 6.5.13f.
 * The kernel mixer turns each output's status-slot pointer (+0x30 AES3, +0x28
 * ADAT) into the ring's read index, so a refused enable that leaves the
 * pointer at zero gives an index far outside the ring, and the mixer then
 * zero-fills its buffer without end. Once enabled with the driver's rings,
 * both outputs must run and publish pointers inside their rings.
 */
static void test_rad_digital_outputs(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    const uint64_t buffer = RAM + 0x8000;
    const uint32_t aes = 0xa000a000, adat = 0xa000c000;
    int fd = g_file_open_tmp("octane-rad-digital-XXXXXX", &log_path, NULL);
    uint32_t count, aes_ptr, adat_ptr;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", quoted);
    qts = octane_start_args_fresh_64(extra);
    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);

    /* IRIX's start-up words leave both outputs stopped. */
    qtest_writel(qts, RAD_BAR0 + 0x50, 0x60000000);
    qtest_writel(qts, RAD_BAR0 + 0x54, 0x40000000);

    /* The AES3 ring size in the ADAT descriptor names no ADAT ring. */
    octane_rad_digital_out_program(qts, true, adat, 0xfffff028);
    qtest_writel(qts, RAD_BAR0 + 0x50, 0x60000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x50), ==, 0x60000000);
    /* Set B must repeat set A. */
    octane_rad_digital_out_program(qts, false, aes, 0xfffff018);
    qtest_writel(qts, RAD_BAR0 + 0x424, aes + 0x1000);
    qtest_writel(qts, RAD_BAR0 + 0x54, 0x40000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x54), ==, 0x40000000);

    /* The rings IRIX 6.5.13f programs: 4 KiB AES3, 16 KiB ADAT. */
    octane_rad_digital_out_program(qts, false, aes, 0xfffff018);
    octane_rad_digital_out_program(qts, true, adat, 0xffffc028);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4f4), ==, 0xfffff018);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4e8), ==, adat);
    qtest_writel(qts, RAD_BAR0 + 0x54, 0x40000001);
    qtest_writel(qts, RAD_BAR0 + 0x50, 0x60000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x54), ==, 0x40000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x50), ==, 0x60000001);
    qtest_clock_step(qts, 22675);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x24) >> 18, ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1c) >> 18, ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x24) >> 18, ==, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1c) >> 18, ==, 1);

    /* A running ring cannot be reprogrammed. */
    qtest_writel(qts, RAD_BAR0 + 0x4f0, 0xa000b000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4f0), ==, aes);
    qtest_writel(qts, RAD_BAR0 + 0x444, 0xfffff028);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x444), ==, 0xffffc028);

    /* 25 ms at 44.1 kHz: past one lap of each 512-frame ring. */
    qtest_clock_step(qts, 24977324);
    count = 1102;
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x24) >> 18, ==, count);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x28) >> 18, ==, count);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x1c) >> 18, ==, count);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x20) >> 18, ==, count);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);

    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    aes_ptr = qtest_readl(qts, buffer + 0x30);
    adat_ptr = qtest_readl(qts, buffer + 0x28);
    g_assert_cmphex(aes_ptr, ==, aes + count * 8 % 0x1000);
    g_assert_cmphex(adat_ptr, ==, adat + count * 32 % 0x4000);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x38), ==, 0);

    /* Disable holds the count and the pointer; other bits are kept. */
    qtest_writel(qts, RAD_BAR0 + 0x54, 0x4000000c);
    qtest_writel(qts, RAD_BAR0 + 0x50, 0x60000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x54), ==, 0x4000000c);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x24) >> 18, ==, count);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x1c) >> 18, ==, count);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x30), ==, aes_ptr);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x28), ==, adat_ptr);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }

    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x24), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4f0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x444), ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x50 "
                                 "value 0x60000001"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x54 "
                                 "value 0x40000001"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x4f0 "
                                 "value 0xa000b000"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x444 "
                                 "value 0xfffff028"));
    g_assert_null(strstr(log, "at 0x520"));
    g_assert_null(strstr(log, "at 0x51c"));
    g_assert_null(strstr(log, "DMA at"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * The AES3 and ADAT outputs migrate while running: the destination keeps
 * their rings, their phase and their positions, goes on walking the rings
 * and still refuses a rewrite of a running ring. The source stops after
 * 1 ms, 44 frames in; frame n is due at the first ns where
 * floor(t * 44100 / 1e9) reaches n, so the 45th follows 20409 ns later.
 */
static void test_rad_digital_outputs_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("octane-rad-digital-XXXXXX",
                                               &error);
    g_autofree char *socket = g_build_filename(directory, "mig.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = octane_start_args_fresh_64("");
    QTestState *to = octane_start_args_fresh_64("-incoming defer");
    const uint64_t buffer = RAM + 0x8000;
    const uint32_t aes = 0xa000a000, adat = 0xa000c000;
    uint32_t count;

    g_assert_no_error(error);
    octane_rad_map(from);
    qtest_writel(from, CFG(3) + 4, 6);
    qtest_writel(from, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(from, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(from, RAD_BAR0 + 0x40, 0x0a);
    octane_rad_digital_out_program(from, false, aes, 0xfffff018);
    octane_rad_digital_out_program(from, true, adat, 0xffffc028);
    qtest_writel(from, RAD_BAR0 + 0x54, 0x40000001);
    qtest_writel(from, RAD_BAR0 + 0x50, 0x60000001);
    qtest_clock_step(from, 1000000);
    g_assert_cmpuint(qtest_readl(from, RAD_BAR0 + 0x24) >> 18, ==, 44);
    g_assert_cmpuint(qtest_readl(from, RAD_BAR0 + 0x1c) >> 18, ==, 44);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    /* The saved state: enables, rings and positions. */
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x54), ==, 0x40000001);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x50), ==, 0x60000001);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x4f0), ==, aes);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x4e8), ==, adat);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x4f4), ==, 0xfffff018);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x4ec), ==, 0xffffc028);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, 44);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x1c) >> 18, ==, 44);

    /* Both keep their phase: the next frame is due 20409 ns on. */
    qtest_clock_step(to, 20408);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, 44);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x1c) >> 18, ==, 44);
    qtest_clock_step(to, 1);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, 45);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x1c) >> 18, ==, 45);

    /* The destination still treats both rings as running. */
    qtest_writel(to, RAD_BAR0 + 0x4f0, 0xa000b000);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x4f0), ==, aes);
    qtest_writel(to, RAD_BAR0 + 0x444, 0xfffff028);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x444), ==, 0xffffc028);

    /* Past a lap of each 512-frame ring the walk wraps and goes on. */
    qtest_clock_step(to, 23979591);
    count = 1102;
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, count);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x1c) >> 18, ==, count);
    octane_rad_status_program(to, 0xa0008000, 0xfffffffc);
    qtest_writel(to, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(to, buffer + 0x30), ==,
                    aes + count * 8 % 0x1000);
    g_assert_cmphex(qtest_readl(to, buffer + 0x28), ==,
                    adat + count * 32 % 0x4000);
    qtest_clock_step(to, 22675);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, count + 1);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x1c) >> 18, ==, count + 1);

    /* Stopping on the destination holds the count. */
    qtest_writel(to, RAD_BAR0 + 0x54, 0x40000000);
    qtest_writel(to, RAD_BAR0 + 0x50, 0x60000000);
    qtest_clock_step(to, 1000000);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, count + 1);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x1c) >> 18, ==, count + 1);
    qtest_quit(from);
    qtest_quit(to);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

/*
 * Clock generator words IRIX 6.5.30 writes for each rate, measured on another
 * emulator's RAD1 model (iris, github.com/jamesbraid/iris, commit 4ec2939's
 * rad1/tests.rs): 0xa0, 0xa4 and, in every case, 1 in the master-select word
 * 0xb0.
 * The layout is the public Linux driver's, where generator 1 is the analog
 * output; the 0xa0 words select generator 1 with bit 29.
 */
static const struct {
    uint32_t rate;
    uint32_t ctl;
    uint32_t rem;
} octane_rad_irix_clocks[] = {
    { 44100, 0x20000603, 0x0034ff6d },
    { 22050, 0x20000207, 0x0068ff6d },
    { 11025, 0x20000610, 0x003dff6d },
    { 8000, 0x20000617, 0x0000ffff },
    { 16000, 0x2000060b, 0x0000ffff },
    { 32000, 0x20000605, 0x0000ffff },
    { 48000, 0x20000603, 0x0000ffff },
};

#define RAD_CG_IN_SELECT    0x10000000u
#define RAD_CG_OUT_SELECT   0x20000000u
#define RAD_CG_IN_MUX       0xb4
#define RAD_CG_OUT_MUX      0xb0

static void octane_rad_cg_load(QTestState *qts, unsigned mux, uint32_t ctl,
                               uint32_t rem, uint32_t select)
{
    qtest_writel(qts, RAD_BAR0 + mux, 1);
    qtest_writel(qts, RAD_BAR0 + 0xa4, rem);
    qtest_writel(qts, RAD_BAR0 + 0xa0, ctl | select);
}

static void octane_rad_clock_map(QTestState *qts)
{
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
}

/* Map the card and run the analog output and input on 4 KiB rings. */
static void octane_rad_clock_start(QTestState *qts, bool output, bool input)
{
    octane_rad_clock_map(qts);
    if (output) {
        octane_rad_output_program(qts, 0xa000a000);
        qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    }
    if (input) {
        octane_rad_input_program(qts, 0xa000b000, 0xfffff000);
        qtest_writel(qts, RAD_BAR0 + 0x4c, 0x03000001);
    }
}

static uint32_t octane_rad_out_frames(QTestState *qts)
{
    return qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18;
}

static uint32_t octane_rad_in_frames(QTestState *qts)
{
    return qtest_readl(qts, RAD_BAR0 + 0x14) >> 18;
}

static uint32_t octane_rad_frames_in(uint32_t rate, uint64_t ns)
{
    return (uint64_t)rate * ns / 1000000000;
}

/* Each IRIX word paces the output at exactly its rate. */
static void test_rad_clock_irix_words(void)
{
    QTestState *qts = octane_start();

    for (unsigned i = 0; i < ARRAY_SIZE(octane_rad_irix_clocks); i++) {
        uint32_t rate = octane_rad_irix_clocks[i].rate;

        qtest_system_reset(qts);
        octane_rad_clock_map(qts);
        octane_rad_cg_load(qts, RAD_CG_OUT_MUX, octane_rad_irix_clocks[i].ctl,
                           octane_rad_irix_clocks[i].rem, 0);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0xa0), ==,
                        octane_rad_irix_clocks[i].ctl);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0xa4), ==,
                        octane_rad_irix_clocks[i].rem);
        octane_rad_clock_start(qts, true, false);
        qtest_clock_step(qts, 250000000);
        g_test_message("rate %u", rate);
        g_assert_cmpuint(octane_rad_out_frames(qts), ==,
                         octane_rad_frames_in(rate, 250000000));
    }
    octane_finish(qts);
}

/* The master select picks 176.4 or 192 kHz, whichever order it arrives in. */
static void test_rad_clock_master(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("octane-rad-master-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_start_args_fresh_64(extra);

    /* Divisor 8 of the 176.4 kHz master: 22050 Hz. */
    octane_rad_clock_map(qts);
    qtest_writel(qts, RAD_BAR0 + RAD_CG_OUT_MUX, 0);
    qtest_writel(qts, RAD_BAR0 + 0xa4, 0x0000ffff);
    qtest_writel(qts, RAD_BAR0 + 0xa0, RAD_CG_OUT_SELECT | 7);
    octane_rad_clock_start(qts, true, false);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 2205);

    /* Selecting the 192 kHz master retunes the running channel: 24000 Hz. */
    qtest_writel(qts, RAD_BAR0 + RAD_CG_OUT_MUX, 1);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 2205 + 2400);

    /* Bits above bit 0 do not change the master, but are logged. */
    qtest_writel(qts, RAD_BAR0 + RAD_CG_OUT_MUX, 5);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 2205 + 2400 + 2400);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "master select 0x00000005 at 0xb0"));
    g_assert_null(strstr(log, "master select 0x00000001"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/* Generator 0 clocks the input alone, generator 1 the output alone. */
static void test_rad_clock_generators(void)
{
    QTestState *qts = octane_start();
    uint32_t in = 0, out = 0;

    octane_rad_clock_start(qts, true, true);
    qtest_clock_step(qts, 50000000);
    in += 2205;
    out += 2205;
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, in);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);

    /* Generator 0, 48 kHz: the output stays at its own rate. */
    octane_rad_cg_load(qts, RAD_CG_IN_MUX, 0x603, 0x0000ffff,
                       RAD_CG_IN_SELECT);
    qtest_clock_step(qts, 50000000);
    in += 2400;
    out += 2205;
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, in);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);

    /* Generator 1, 32 kHz: the input keeps 48 kHz. */
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x605, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    qtest_clock_step(qts, 50000000);
    in += 2400;
    out += 1600;
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, in);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);

    /* Generators 2 and 3 clock neither analog channel. */
    octane_rad_cg_load(qts, 0xac, 0x607, 0x0000ffff, 0x40000000);
    octane_rad_cg_load(qts, 0xa8, 0x607, 0x0000ffff, 0x80000000);
    qtest_clock_step(qts, 50000000);
    in += 2400;
    out += 1600;
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, in);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);
    octane_finish(qts);
}

/* A write that selects no generator, and a bare 0xa4, change no rate. */
static void test_rad_clock_no_select(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("octane-rad-clock-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_start_args_fresh_64(extra);
    octane_rad_clock_start(qts, true, false);

    /* Before any load: the 44.1 kHz stand-in for the unknown power-on rate. */
    qtest_writel(qts, RAD_BAR0 + 0xa0, 0x02000007);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0xa0), ==, 0x02000007);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 4410);

    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x617, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 4410 + 800);

    /* The IRIX flag-only words and a new remainder alone leave 8 kHz. */
    qtest_writel(qts, RAD_BAR0 + 0xa0, 0x0200000b);
    qtest_writel(qts, RAD_BAR0 + 0xa4, 0x0034ff6d);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 4410 + 800 + 800);

    /* Flag bits 9 and 10 are ignored: 8 kHz with them clear, too. */
    qtest_writel(qts, RAD_BAR0 + 0xa4, 0x0000ffff);
    qtest_writel(qts, RAD_BAR0 + 0xa0, RAD_CG_OUT_SELECT | 0x17);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==,
                     4410 + 800 + 800 + 800);

    /* A select-less word with unknown bits loads nothing but is logged. */
    qtest_writel(qts, RAD_BAR0 + 0xa0, 0x00800007);

    /* Bits outside the known fields are still loaded, but observable. */
    qtest_writel(qts, RAD_BAR0 + 0xa0, RAD_CG_OUT_SELECT | 0x02000603);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "clock generator load 0x22000603"));
    g_assert_null(strstr(log, "clock generator load 0x02000007"));
    g_assert_nonnull(strstr(log, "clock generator load 0x00800007"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/* A rate change keeps what was already played and continues from there. */
static void test_rad_clock_midstream(void)
{
    QTestState *qts = octane_start();

    octane_rad_clock_map(qts);
    octane_rad_digital_out_program(qts, false, 0xa000c000, 0xfffff018);
    qtest_writel(qts, RAD_BAR0 + 0x54, 0x40000001);
    octane_rad_clock_start(qts, true, true);
    qtest_clock_step(qts, 100000000);

    /* No read between the steps: the write itself catches both channels up. */
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x617, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    octane_rad_cg_load(qts, RAD_CG_IN_MUX, 0x20b, 0x0000ffff,
                       RAD_CG_IN_SELECT);
    qtest_clock_step(qts, 250000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 4410 + 2000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x24) >> 18, ==, 4410 + 2000);
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, 4410 + 4000);

    /* The ring pointer follows the frames moved, not the clock's start. */
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8038), ==,
                    0xa000a000 + ((4410 + 2000) * 8) % 4096);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8010), ==,
                    0xa000b000 + ((4410 + 4000) * 8) % 4096);
    octane_finish(qts);
}

/* Reset puts the 44.1 kHz stand-in back and clears the generator words. */
static void test_rad_clock_reset(void)
{
    QTestState *qts = octane_start();

    octane_rad_clock_map(qts);
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x617, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    octane_rad_cg_load(qts, RAD_CG_IN_MUX, 0x617, 0x0000ffff,
                       RAD_CG_IN_SELECT);
    octane_rad_clock_start(qts, true, true);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 800);
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, 800);

    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0xa0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + RAD_CG_OUT_MUX), ==, 0);
    octane_rad_clock_start(qts, true, true);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 4410);
    g_assert_cmpuint(octane_rad_in_frames(qts), ==, 4410);
    octane_finish(qts);
}

/*
 * A running channel keeps its generator's rate across migration, and the AES3
 * output the analog output's.
 */
static void test_rad_clock_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("octane-rad-clock-XXXXXX",
                                               &error);
    g_autofree char *socket = g_build_filename(directory, "mig.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = octane_start_args_fresh_64("");
    QTestState *to = octane_start_args_fresh_64("-incoming defer");

    g_assert_no_error(error);
    octane_rad_clock_map(from);
    octane_rad_cg_load(from, RAD_CG_OUT_MUX, 0x617, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    octane_rad_cg_load(from, RAD_CG_IN_MUX, 0x605, 0x0000ffff,
                       RAD_CG_IN_SELECT);
    octane_rad_digital_out_program(from, false, 0xa000c000, 0xfffff018);
    qtest_writel(from, RAD_BAR0 + 0x54, 0x40000001);
    octane_rad_clock_start(from, true, true);
    qtest_clock_step(from, 100000000);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0xa0), ==,
                    RAD_CG_IN_SELECT | 0x605);
    g_assert_cmpuint(octane_rad_out_frames(to), ==, 800);
    g_assert_cmpuint(octane_rad_in_frames(to), ==, 3200);
    qtest_clock_step(to, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(to), ==, 1600);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x24) >> 18, ==, 1600);
    g_assert_cmpuint(octane_rad_in_frames(to), ==, 6400);
    qtest_quit(from);
    qtest_quit(to);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

/*
 * The sweep a guest tone player would make, at the card: 2.0 s of a square
 * wave at each IRIX rate, captured through the wav backend. The capture is
 * always 44.1 kHz, so a card that paced its frames at the programmed rate but
 * handed the host voice the wrong rate would show in the capture's length, and
 * one that played at 44.1 kHz whatever was programmed would show in its pitch.
 * The ring is IRIX's 512 frames and holds 16 cycles, so the pitch is the
 * programmed rate over 32.
 */
static void octane_rad_tone_capture(uint32_t rate, uint32_t ctl, uint32_t rem)
{
    g_autofree char *path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *wav = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-tone-XXXXXX.wav", &path, NULL);
    unsigned frames, crossings = 0;
    double seconds, pitch;

    uint8_t wave[512 * 8];

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(path);
    extra = g_strdup_printf("-audiodev wav,id=radwav,path=%s,"
                            "out.frequency=44100,out.channels=2,"
                            "out.format=s16 "
                            "-global sgi-rad1-octane.audiodev=radwav", quoted);
    qts = octane_start_args_fresh_64(extra);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    octane_rad_clock_map(qts);
    for (unsigned i = 0; i < 512; i++) {
        uint32_t level = (i / 16) % 2 ? 0x4000 : 0xc000;

        stl_be_p(wave + i * 8, level << 8);
        stl_be_p(wave + i * 8 + 4, level << 8);
    }
    qtest_memwrite(qts, RAM + 0xa000, wave, sizeof(wave));
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, ctl, rem, 0);
    octane_rad_clock_start(qts, true, false);
    qtest_clock_step(qts, 2000000000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    /* Give accepted host samples time to drain. */
    qtest_clock_step(qts, 100000000);
    octane_finish(qts);

    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(length, >, 44);
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, 44100);
    frames = (length - 44) / 4;
    for (unsigned i = 1; i < frames; i++) {
        bool negative = (int16_t)lduw_le_p(wav + 44 + i * 4) < 0;
        bool was_negative = (int16_t)lduw_le_p(wav + 44 + (i - 1) * 4) < 0;

        crossings += negative != was_negative;
    }
    seconds = frames / 44100.0;
    pitch = crossings / 2.0 / seconds;
    g_test_message("rate %u: %.3f s, %.1f Hz", rate, seconds, pitch);
    g_assert_cmpfloat(seconds, >, 1.9);
    g_assert_cmpfloat(seconds, <, 2.1);
    g_assert_cmpfloat(pitch, >, rate / 32.0 * 0.97);
    g_assert_cmpfloat(pitch, <, rate / 32.0 * 1.03);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_rad_tone_sweep(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(octane_rad_irix_clocks); i++) {
        uint32_t rate = octane_rad_irix_clocks[i].rate;

        if (!g_test_slow() && rate != 44100 && rate != 8000 && rate != 48000) {
            continue;
        }
        octane_rad_tone_capture(rate,
                                octane_rad_irix_clocks[i].ctl,
                                octane_rad_irix_clocks[i].rem);
    }
}

static void octane_rad_aes_subcode_program(QTestState *qts, uint64_t base,
                                           uint32_t ctrl)
{
    qtest_writel(qts, RAD_BAR0 + 0x4e0, base);
    qtest_writel(qts, RAD_BAR0 + 0x518, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x4e4, ctrl);
    qtest_writel(qts, RAD_BAR0 + 0x448, base);
    qtest_writel(qts, RAD_BAR0 + 0x44c, base >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x450, ctrl);
}

/*
 * audiostate asks for the AES3 input's channel status: IRIX starts the
 * AES3-input subcode channel alone and sleeps until its status servicer
 * has unpacked a 256-byte record. With no AES3 source connected the
 * channel delivers empty records, one per 192-frame block at 48 kHz.
 */
static void test_rad_aes_subcode(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    const uint64_t buffer = RAM + 0x8000;
    const uint64_t ring = RAM + 0xa000;
    int fd = g_file_open_tmp("octane-rad-subcode-XXXXXX", &log_path, NULL);
    uint8_t memory[0x1000];

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", quoted);
    qts = octane_start_args_fresh_64(extra);
    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_memset(qts, ring, 0xa5, sizeof(memory));

    /* Without the subcode tag the sets name no subcode ring. */
    octane_rad_aes_subcode_program(qts, 0xa000a000, 0xfffff000);
    qtest_writel(qts, RAD_BAR0 + 0x48, 0x14);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x48), ==, 0);

    /* The logged IRIX ring: tag 6, 4 KiB, sixteen records. */
    octane_rad_aes_subcode_program(qts, 0xa000a000, 0xfffff030);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4e4), ==, 0xfffff030);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x450), ==, 0xfffff030);
    /* Running the AES3 input too needs its own ring, which is not set up. */
    qtest_writel(qts, RAD_BAR0 + 0x48, 0x15);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x48), ==, 0);
    qtest_writel(qts, RAD_BAR0 + 0x48, 0x14);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x48), ==, 0x14);
    qtest_clock_step(qts, 3999999);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x10), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x10), ==, 1u << 4);
    qtest_memread(qts, ring, memory, sizeof(memory));
    for (unsigned i = 0; i < sizeof(memory); i++) {
        g_assert_cmphex(memory[i], ==, i < 0x100 ? 0 : 0xa5);
    }

    /* A running ring cannot be reprogrammed. */
    qtest_writel(qts, RAD_BAR0 + 0x448, 0xa000b000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x448), ==, 0xa000a000);

    qtest_clock_step(qts, 76000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x10), ==, 20u << 4);
    qtest_memread(qts, ring, memory, sizeof(memory));
    for (unsigned i = 0; i < sizeof(memory); i++) {
        g_assert_cmphex(memory[i], ==, 0);
    }
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x20), ==,
                    0xa000a000 + 20 * 0x100 % 0x1000);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x50), ==, 20u << 4);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0x80080000);

    /* Clearing bit 2 stops the records and keeps the other bits. */
    qtest_writel(qts, RAD_BAR0 + 0x48, 0x10);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x48), ==, 0x10);
    qtest_clock_step(qts, 100000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x10), ==, 20u << 4);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }

    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x48), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4e0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x450), ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x48 "
                                 "value 0x14"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x48 "
                                 "value 0x15"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x448 "
                                 "value 0xa000b000"));
    g_assert_null(strstr(log, "at 0x518"));
    g_assert_null(strstr(log, "at 0x4e4"));
    g_assert_null(strstr(log, "at 0x450"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

static void test_rad_status_continuous(void)
{
    QTestState *qts = octane_start();
    const uint64_t buffer = RAM + 0x10000;
    const uint32_t ctrl = 0x40003 | (330 << 2);

    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_memset(qts, buffer, 0xa5, 128 * 0x80);
    for (unsigned i = 0; i < 3; i++) {
        octane_rad_status_program(qts, 0xa0010000, 0xffffc078);
        qtest_writel(qts, RAD_BAR0 + 0x4b4 + 4 * i, 1);
        qtest_writel(qts, RAD_BAR0 + 0x5c, ctrl);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, 0);
        qtest_clock_step(qts, 10000);
        g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0xa5a5a5a5);
    }
    octane_rad_status_program(qts, 0xa0010000, 0xffffc078);
    qtest_writel(qts, RAD_BAR0 + 0x5c, ctrl);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, ctrl);
    qtest_clock_step(qts, 9999);
    g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0xa5a5a5a5);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0x80080000);
    g_assert_cmphex(qtest_readl(qts, buffer + 0x7c), ==, 0xa5a5a5a5);
    qtest_writel(qts, RAD_BAR0 + 0x500, 0xa0020000);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x500), ==, 0xa0010000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, ctrl);
    for (unsigned i = 2; i <= 260; i++) {
        unsigned cursor = i % 128;
        qtest_writel(qts, buffer + cursor * 0x80 + 0x7c, 0);
        qtest_clock_step(qts, 10000);
        g_assert_cmphex(qtest_readl(qts, buffer + cursor * 0x80 + 0x7c), ==,
                        0x80080000);
    }
    octane_rad_output_program(qts, 0xa0020000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x1fffc);
    qtest_writel(qts, buffer + 5 * 0x80 + 0x7c, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, buffer + 5 * 0x80 + 0x7c), ==, 0);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, 44);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_writel(qts, RAD_BAR0 + 0x5c, ctrl);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0x80080000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, 44);
    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x500), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, 0);
    octane_finish(qts);
}

static void test_rad_status_overrun(void)
{
    QTestState *qts = octane_start();
    const uint64_t buffer = RAM + 0x10000;
    unsigned completed = 0;

    octane_rad_map(qts);
    qtest_memset(qts, buffer, 0, 128 * 0x80);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    octane_rad_status_program(qts, 0xa0010000, 0xffffc078);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40003 | (330 << 2));
    /* A stopped VM lets the clock pass a ring without running callbacks. */
    qtest_clock_step(qts, 2000000);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_clock_step(qts, 1);
    for (unsigned i = 0; i < 128; i++) {
        completed += qtest_readl(qts, buffer + i * 0x80 + 0x7c) == 0x80080000;
    }
    g_assert_cmpuint(completed, ==, 1);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x1fffc);
    qtest_memset(qts, buffer, 0, 128 * 0x80);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40007);
    qtest_clock_step(qts, 29);
    g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0x80080000);
    octane_finish(qts);
}

/* A guest access completes the slots a batched wake left due. */
static void test_rad_status_batched_catch_up(void)
{
    QTestState *qts = octane_start_args(
        "-global sgi-rad1-octane.status-batch-ns=1000000");
    const uint64_t buffer = RAM + 0x10000;

    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_memset(qts, buffer, 0xa5, 128 * 0x80);
    octane_rad_status_program(qts, 0xa0010000, 0xffffc078);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40003 | (330 << 2));
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, buffer + 0xfc), ==, 0x80080000);
    qtest_clock_step(qts, 20000);
    g_assert_cmphex(qtest_readl(qts, buffer + 2 * 0x80 + 0x7c), ==,
                    0xa5a5a5a5);
    qtest_readl(qts, RAD_BAR0 + 0x5c);
    g_assert_cmphex(qtest_readl(qts, buffer + 2 * 0x80 + 0x7c), ==,
                    0x80080000);
    g_assert_cmphex(qtest_readl(qts, buffer + 3 * 0x80 + 0x7c), ==,
                    0x80080000);
    g_assert_cmphex(qtest_readl(qts, buffer + 4 * 0x80 + 0x7c), ==,
                    0xa5a5a5a5);
    octane_finish(qts);
}

static void test_rad_startup_unsupported(void)
{
    g_autofree char *path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *args = NULL;
    g_autofree char *log = NULL;
    int fd = g_file_open_tmp("octane-rad-startup-XXXXXX", &path, NULL);
    QTestState *qts;
    const uint64_t buffer = RAM + 0x8000;
    const unsigned enables[] = { 0x44, 0x48, 0x4c, 0x50, 0x54 };
    const unsigned holes[] = { 0x1078, 0x107c, 0x10f8, 0x10fc, 0x1220 };
    const unsigned descriptors[] = { 0x4dc, 0x514 };
    uint8_t memory[0x100];

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(path);
    args = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_start_args_fresh_64(args);
    octane_rad_map(qts);
    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    qtest_memset(qts, buffer, 0xa5, sizeof(memory));
    octane_rad_startup_program(qts);
    for (unsigned i = 0; i < ARRAY_SIZE(enables); i++) {
        uint32_t before = qtest_readl(qts, RAD_BAR0 + enables[i]);

        qtest_writel(qts, RAD_BAR0 + enables[i], before | 1);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enables[i]), ==, before);
        if (enables[i] == 0x44 || enables[i] == 0x48) {
            qtest_writel(qts, RAD_BAR0 + enables[i], before | 4);
            g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + enables[i]), ==,
                            before);
        }
    }
    /* Narrow CPU addresses are corrected back to the aligned BAR word. */
    qtest_writeb(qts, RAD_BAR0 + 0x83, 0x12);
    qtest_writew(qts, RAD_BAR0 + 0x82, 0x1234);
    qtest_readb(qts, RAD_BAR0 + 0x83);
    qtest_readw(qts, RAD_BAR0 + 0x82);
    qtest_writeb(qts, RAD_BAR0 + 0x1103, 0x12);
    qtest_writew(qts, RAD_BAR0 + 0x1102, 0x1234);
    qtest_readb(qts, RAD_BAR0 + 0x1103);
    qtest_readw(qts, RAD_BAR0 + 0x1102);
    for (unsigned i = 0; i < ARRAY_SIZE(holes); i++) {
        qtest_writel(qts, RAD_BAR0 + holes[i], 0x12345678);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + holes[i]), ==, 0);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(descriptors); i++) {
        qtest_writel(qts, RAD_BAR0 + descriptors[i], 0x12345678);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + descriptors[i]), ==, 0);
    }
    qtest_writel(qts, BRIDGE_REG(0x218), 0x1130 | (1u << 22));
    qtest_writeq(qts, RAD_BAR0 + 0x80, UINT64_C(0x123456789abcdef0));
    qtest_readq(qts, RAD_BAR0 + 0x80);
    qtest_writeq(qts, RAD_BAR0 + 0x1078, UINT64_MAX);
    qtest_readq(qts, RAD_BAR0 + 0x1078);
    qtest_writeq(qts, RAD_BAR0 + 0x10f8, UINT64_MAX);
    qtest_readq(qts, RAD_BAR0 + 0x10f8);
    qtest_writeq(qts, RAD_BAR0 + 0x1220, UINT64_MAX);
    qtest_readq(qts, RAD_BAR0 + 0x1220);
    /* This unaligned CPU word is rejected before reaching RAD. */
    memtx_writel(qts, RAD_BAR0 + 0x81, 0x12345678);
    qtest_writel(qts, BRIDGE_REG(0x218), 0x1130);
    octane_rad_startup_check(qts, false);
    /*
     * An unaligned CPU doubleword becomes accepted aligned BAR halves. Each
     * split puts the more significant half at the lower address (Bridge
     * Tables 68 and 76), so a word read finds the halves of the doubleword
     * stored around it in address order.
     */
    qtest_writeq(qts, RAD_BAR0 + 0x1104, UINT64_MAX);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1104), ==, UINT32_MAX);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1108), ==, UINT32_MAX);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x1100), ==,
                    octane_rad_subcode_pattern(0x1100) >> 32);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x110c), ==,
                    (uint32_t)octane_rad_subcode_pattern(0x1108));
    /* Split cycles commit separately, even when either half is rejected. */
    qtest_writeq(qts, RAD_BAR0 + 0x90, UINT64_C(0x1234567889abcdef));
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x90), ==, 0x12345678);
    qtest_writeq(qts, RAD_BAR0 + 0x48, UINT64_C(0x0000001103000002));
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x48), ==, 0x10);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4c), ==, 0x03000002);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0);
    qtest_memread(qts, buffer, memory, sizeof(memory));
    for (unsigned i = 0; i < sizeof(memory); i++) {
        g_assert_cmphex(memory[i], ==, 0xa5);
    }
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 1-byte BAR0 write at 0x80"));
    g_assert_nonnull(strstr(log, "unsupported 2-byte BAR0 write at 0x80"));
    g_assert_nonnull(strstr(log, "unsupported 1-byte BAR0 read at 0x80"));
    g_assert_nonnull(strstr(log, "unsupported 2-byte BAR0 read at 0x80"));
    g_assert_nonnull(strstr(log, "unsupported 1-byte BAR0 write at 0x1100"));
    g_assert_nonnull(strstr(log, "unsupported 2-byte BAR0 write at 0x1100"));
    g_assert_nonnull(strstr(log, "unsupported 8-byte BAR0 write at 0x80"));
    g_assert_nonnull(strstr(log, "unsupported 8-byte BAR0 read at 0x80"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x94"));
    for (unsigned i = 0; i < ARRAY_SIZE(enables); i++) {
        g_autofree char *needle = g_strdup_printf(
            "unsupported 4-byte BAR0 write at 0x%x", enables[i]);
        g_assert_nonnull(strstr(log, needle));
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_rad_startup_running(void)
{
    QTestState *qts = octane_start_args_fresh_64("");
    const uint64_t buffer = RAM + 0x10000;
    const uint32_t ctrl = 0x40003 | (330 << 2);
    uint32_t position, ust;

    octane_rad_map(qts);
    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_memset(qts, buffer, 0xa5, 128 * 0x80);
    octane_rad_output_program(qts, 0xa0020000);
    octane_rad_status_program(qts, 0xa0010000, 0xffffc078);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_writel(qts, RAD_BAR0 + 0x5c, ctrl);
    qtest_clock_step(qts, 25000);
    position = qtest_readl(qts, RAD_BAR0 + 0x2c);
    ust = qtest_readl(qts, RAD_BAR0 + 0x30);
    octane_rad_startup_program(qts);
    qtest_writel(qts, RAD_BAR0 + 0x70, 0x1540);
    qtest_writel(qts, RAD_BAR0 + 0x7c, 0);
    qtest_writel(qts, RAD_BAR0 + 0x88, 0);
    qtest_writel(qts, RAD_BAR0 + 0x4c, 1);
    qtest_writel(qts, RAD_BAR0 + 0x44, 4);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, position);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, ust);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x20000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, ctrl);
    qtest_clock_step(qts, 4999);
    g_assert_cmphex(qtest_readl(qts, buffer + 3 * 0x80 + 0x7c), ==, 0xa5a5a5a5);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, buffer + 3 * 0x80 + 0x7c), ==, 0x80080000);
    g_assert_cmphex(qtest_readl(qts, buffer + 3 * 0x80 + 0x38), ==, 0xa0020008);
    g_assert_cmphex(qtest_readl(qts, buffer + 3 * 0x80 + 0x70), ==, 31);
    qtest_clock_step(qts, 15351);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, 1);
    qtest_clock_step(qts, 1);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, 2);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x1fffc);
    position = qtest_readl(qts, RAD_BAR0 + 0x2c);
    qtest_memset(qts, buffer, 0xa5, 128 * 0x80);
    octane_rad_startup_program(qts);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, position);
    for (unsigned i = 0; i < 128; i++) {
        g_assert_cmphex(qtest_readl(qts, buffer + i * 0x80 + 0x7c), ==,
                        0xa5a5a5a5);
    }
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_false(qtest_get_irq(qts, i));
    }
    qtest_system_reset(qts);
    octane_rad_map(qts);
    octane_rad_startup_check(qts, true);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    qtest_quit(qts);
}

static void test_rad_transfer_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("octane-rad-transfer-XXXXXX",
                                               &error);
    g_autofree char *socket = g_build_filename(directory, "mig.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = octane_start_args_fresh_64("");
    QTestState *to = octane_start_args_fresh_64("-incoming defer");
    const uint64_t buffer = RAM + 0x10000;
    const uint32_t ctrl = 0x40003 | (330 << 2);

    g_assert_no_error(error);
    octane_rad_map(from);
    qtest_writel(from, CFG(3) + 4, 6);
    qtest_writel(from, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(from, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(from, RAD_BAR0 + 0x40, 0x0a);
    octane_rad_status_program(from, 0xa0010000, 0xffffc078);
    qtest_qmp_assert_success(from, "{'execute':'cont'}");
    octane_rad_output_program(from, 0xa0020000);
    qtest_writel(from, RAD_BAR0 + 0x58, 0x20000001);
    qtest_writel(from, RAD_BAR0 + 0x5c, ctrl);
    qtest_clock_step(from, 25000);
    octane_rad_startup_program(from);
    /* Run the input and subcode rings the startup words already point at. */
    qtest_memset(from, RAM + 0xd000, 0xa5, 0x1000);
    qtest_memset(from, RAM + 0xe000, 0xa5, 0x1000);
    octane_rad_input_program(from, 0xa000d000, 0xfffff000);
    octane_rad_aes_subcode_program(from, 0xa000e000, 0xfffff030);
    qtest_writel(from, RAD_BAR0 + 0x4c, 0x03000001);
    qtest_writel(from, RAD_BAR0 + 0x48, 0x14);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x4c), ==, 0x03000001);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x48), ==, 0x14);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x2c) >> 18, ==, 1);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x30), ==, 26);
    qtest_clock_step(to, 4999);
    g_assert_cmphex(qtest_readl(to, buffer + 3 * 0x80 + 0x7c), ==, 0);
    qtest_clock_step(to, 1);
    g_assert_cmphex(qtest_readl(to, buffer + 3 * 0x80 + 0x7c), ==, 0x80080000);
    g_assert_cmphex(qtest_readl(to, buffer + 3 * 0x80 + 0x38), ==, 0xa0020008);
    g_assert_cmphex(qtest_readl(to, buffer + 3 * 0x80 + 0x10), ==, 0xa000d000);
    g_assert_cmphex(qtest_readl(to, buffer + 3 * 0x80 + 0x20), ==, 0xa000e000);
    qtest_clock_step(to, 15351);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x2c) >> 18, ==, 1);
    qtest_clock_step(to, 1);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x2c) >> 18, ==, 2);

    /* Both engines keep their phase: the first record is due 4 ms on. */
    qtest_clock_step(to, 4000000 - 20352 - 1);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x10), ==, 0);
    g_assert_cmphex(qtest_readb(to, RAM + 0xe000), ==, 0xa5);
    qtest_clock_step(to, 1);
    g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x10), ==, 1u << 4);
    g_assert_cmphex(qtest_readb(to, RAM + 0xe0ff), ==, 0);
    g_assert_cmphex(qtest_readb(to, RAM + 0xe100), ==, 0xa5);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x14) >> 18, ==, 176);
    g_assert_cmpuint(qtest_readl(to, RAD_BAR0 + 0x18) >> 18, ==, 176);
    g_assert_cmphex(qtest_readb(to, RAM + 0xd000 + 176 * 8 - 1), ==, 0);
    g_assert_cmphex(qtest_readb(to, RAM + 0xd000 + 176 * 8), ==, 0xa5);
    qtest_writel(to, RAD_BAR0 + 0x4c, 0x03000000);
    qtest_writel(to, RAD_BAR0 + 0x48, 0x10);
    octane_rad_startup_check(to, false);
    qtest_quit(from);
    qtest_quit(to);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void octane_rad_output_samples(uint64_t elapsed_ns,
                                      bool read_before_disable)
{
    g_autofree char *path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *wav = NULL;
    QTestState *qts;
    gsize length;
    const uint32_t frames = elapsed_ns * 44100 / 1000000000;
    const uint32_t pointer = 0xa000a000 + (frames * 8) % 4096;
    uint32_t position_a, position_b;
    int fd = g_file_open_tmp("octane-rad-output-XXXXXX.wav", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(path);
    extra = g_strdup_printf("-audiodev wav,id=radwav,path=%s,"
                             "out.frequency=44100,out.channels=2,out.format=s16 "
                             "-global sgi-rad1-octane.audiodev=radwav "
                             "-global sgi-rad1-octane.output-lead-ns=0",
                             quoted);
    qts = octane_start_args(extra);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    for (unsigned i = 0; i < 512; i++) {
        uint32_t left = 0x1000 + i;
        uint32_t right = -(0x2000 + i);

        qtest_writel(qts, RAM + 0xa000 + i * 8, (left << 8) | 0x5a);
        qtest_writel(qts, RAM + 0xa004 + i * 8, (right << 8) | 0xa5);
    }
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    octane_rad_startup_program(qts);
    /* Startup mute, gain and board storage must leave samples intact. */
    qtest_writel(qts, RAD_BAR0 + 0x70, 0x1540);
    qtest_writel(qts, RAD_BAR0 + 0x7c, 0);
    qtest_writel(qts, RAD_BAR0 + 0x88, 0);
    qtest_clock_step(qts, elapsed_ns);
    if (read_before_disable) {
        g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, frames);
    }
    /* The disable write must transfer frames due since the last timer. */
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    position_a = qtest_readl(qts, RAD_BAR0 + 0x2c);
    position_b = qtest_readl(qts, RAD_BAR0 + 0x18);
    g_assert_cmpuint(position_a >> 18, ==, frames);
    g_assert_cmphex(position_b, ==, frames << 4);
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8038), ==, pointer);

    /* Give accepted host samples time to drain without advancing DMA. */
    qtest_clock_step(qts, 20000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, position_a);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==, position_b);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8038), ==, pointer);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(length, ==, 44 + frames * 4);
    g_assert_cmpmem(wav, 4, "RIFF", 4);
    g_assert_cmpmem(wav + 8, 8, "WAVEfmt ", 8);
    g_assert_cmpmem(wav + 36, 4, "data", 4);
    g_assert_cmpuint(ldl_le_p(wav + 4), ==, length - 8);
    g_assert_cmpuint(ldl_le_p(wav + 40), ==, frames * 4);
    g_assert_cmpuint(lduw_le_p(wav + 20), ==, 1);
    g_assert_cmpuint(lduw_le_p(wav + 22), ==, 2);
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, 44100);
    g_assert_cmpuint(lduw_le_p(wav + 34), ==, 16);
    for (unsigned i = 0; i < frames; i++) {
        int16_t left = lduw_le_p(wav + 44 + i * 4);
        int16_t right = lduw_le_p(wav + 46 + i * 4);

        g_assert_cmpint(left, ==, 0x1000 + i % 512);
        g_assert_cmpint(right, ==, -(int)(0x2000 + i % 512));
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_rad_output_samples(void)
{
    octane_rad_output_samples(50000000, false);
}

static void test_rad_output_tail(gconstpointer data)
{
    /* 44 frames are due at 1 ms, between eight-frame timer callbacks. */
    octane_rad_output_samples(1000000, GPOINTER_TO_INT(data));
}

static void test_rad_transfer_unsupported(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("octane-rad-transfer-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", quoted);
    qts = octane_start_args(extra);
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x40c, 0xa000b000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_writel(qts, RAD_BAR0 + 0x4f8, 0xa000b000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x55);
    qtest_writeb(qts, RAD_BAR0 + 0x58, 0);
    qtest_writew(qts, RAD_BAR0 + 0x58, 0);
    qtest_writel(qts, BRIDGE_REG(0x218), 0x1130 | (1u << 22));
    qtest_writeq(qts, RAD_BAR0 + 0x58, 0);
    qtest_writel(qts, BRIDGE_REG(0x218), 0x1130);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x20000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4f8), ==, 0xa000a000);
    octane_rad_status_program(qts, 0xa0008000, 0xfffff078);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40003 | (330 << 2));
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x5c), ==, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x2c) >> 18, ==, 44);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x58"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x4f8"));
    g_assert_nonnull(strstr(log, "unsupported 1-byte BAR0 write"));
    g_assert_nonnull(strstr(log, "unsupported 2-byte BAR0 write"));
    g_assert_nonnull(strstr(log, "unsupported 8-byte BAR0 write"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x5c"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

static void test_rad_transfer_failures(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;
    uint32_t position;
    int fd = g_file_open_tmp("octane-rad-dma-error-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d guest_errors -D %s", quoted);
    qts = octane_start_args(extra);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    octane_rad_map(qts);
    qtest_writel(qts, CFG(3) + 4, 6);
    qtest_writel(qts, BRIDGE_REG(0x080), 9u << 20);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);

    /* Successful chunks before a later invalid page retain their progress. */
    qtest_writeq(qts, BRIDGE + 0x10000, (RAM + 0xa000) | 0x801);
    qtest_writeq(qts, BRIDGE + 0x10008, 0);
    octane_rad_output_program(qts, 0x40000c00);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 5000000);
    position = qtest_readl(qts, RAD_BAR0 + 0x2c);
    g_assert_cmpuint(position >> 18, ==, 128);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==, 128 << 4);
    qtest_writeq(qts, BRIDGE + 0x10008, (RAM + 0xc000) | 0x801);
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, position);
    octane_rad_status_program(qts, 0xa0008000, 0xfffffffc);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40001);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x8038), ==, 0x40001000);

    qtest_memset(qts, RAM + 0x8000, 0xa5, 0x4000);
    qtest_writeq(qts, BRIDGE + 0x10000, 0);
    octane_rad_status_program(qts, 0x40000000, 0xffffc078);
    qtest_writel(qts, RAD_BAR0 + 0x5c, 0x40003 | (330 << 2));
    qtest_clock_step(qts, 10000);
    qtest_writeq(qts, BRIDGE + 0x10000, (RAM + 0x8000) | 0x801);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x80fc), ==, 0xa5a5a5a5);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "analog output DMA at 0xa000a000 failed"));
    g_assert_nonnull(strstr(log, "analog output DMA at 0x40001000 failed"));
    g_assert_nonnull(strstr(log, "status-DMA slot write"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

#define RAD_CG_ALT_SELECT   0x40000000u
#define RAD_CG_ALT_MUX      0xac

/* Bits 30:29 of 0x58 name the generator that paces the analog output. */
static void test_rad_clock_select(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;
    uint32_t out = 0;
    int lfd = g_file_open_tmp("octane-rad-select-XXXXXX", &log_path, NULL);

    g_assert_cmpint(lfd, >=, 0);
    close(lfd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_start_args(extra);
    octane_rad_clock_map(qts);
    /* Generator 1 at 48 kHz, generator 2 at 32 kHz. */
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x603, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    octane_rad_cg_load(qts, RAD_CG_ALT_MUX, 0x605, 0x0000ffff,
                       RAD_CG_ALT_SELECT);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 50000000);
    out += 2400;
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);

    /* Switching while the ring runs keeps the frames and changes the rate. */
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
    qtest_clock_step(qts, 50000000);
    out += 1600;
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 50000000);
    out += 2400;
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);

    /* Anything else in the select field is not a known clock source. */
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x00000001);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x60000001);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x80000001);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x60000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x20000001);
    qtest_clock_step(qts, 50000000);
    out += 2400;
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, out);

    /* Reset returns the output to generator 1. */
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
    qtest_system_reset(qts);
    octane_rad_clock_map(qts);
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x605, 0x0000ffff,
                       RAD_CG_OUT_SELECT);
    octane_rad_cg_load(qts, RAD_CG_ALT_MUX, 0x603, 0x0000ffff,
                       RAD_CG_ALT_SELECT);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 50000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 1600);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x58 "
                                 "value 0x1"));
    g_assert_nonnull(strstr(log, "value 0x60000001"));
    g_assert_nonnull(strstr(log, "value 0x80000001"));
    g_assert_nonnull(strstr(log, "value 0x60000000"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * The stock PROM's boot tune, as software behaviour: the register order of the
 * Rev 4.17 image, a one-shot descriptor with end of descriptor set (4504 units
 * of 128 bytes, 72,064 frames) and generator 2 loaded for 32 kHz.
 */
#define RAD_TUNE_PCI        0xa1000000ULL
#define RAD_TUNE_CTRL       0xfff73404u
#define RAD_TUNE_FRAMES     72064u
#define RAD_TUNE_RATE       32000u

/* Left and right samples of tune frame i; the low byte of each word is junk. */
static int16_t octane_rad_tune_left(unsigned i)
{
    return (int16_t)(i * 7 + 1);
}

static int16_t octane_rad_tune_right(unsigned i)
{
    return (int16_t)(i * 13 + 2);
}

static void octane_rad_tune_fill(QTestState *qts, uint64_t ram,
                                 unsigned frames)
{
    g_autofree uint8_t *buf = g_malloc(frames * 8);

    for (unsigned i = 0; i < frames; i++) {
        stl_be_p(buf + i * 8, ((uint32_t)(uint16_t)octane_rad_tune_left(i)
                               << 8) | 0x5a);
        stl_be_p(buf + i * 8 + 4,
                 ((uint32_t)(uint16_t)octane_rad_tune_right(i) << 8) | 0xa5);
    }
    qtest_memwrite(qts, ram, buf, frames * 8);
}

/* Steps 1 to 11 of the PROM's sequence, up to the relay unmute. */
static void octane_rad_tune_setup(QTestState *qts, uint64_t pci,
                                  uint32_t ctrl, bool select_first,
                                  bool withhold_select)
{
    octane_rad_clock_map(qts);
    qtest_writel(qts, RAD_BAR0 + 0x7c, 0xc0c0c0c0);
    qtest_writel(qts, RAD_BAR0 + 0x70, 0x480);
    qtest_writel(qts, RAD_BAR0 + 0x80, 0xfffffffe);
    qtest_writel(qts, RAD_BAR0 + 0x78, 0x00fac688);
    qtest_writel(qts, RAD_BAR0 + 0x74, 0x08000010);
    qtest_writel(qts, RAD_BAR0 + 0x80, 0xffffcbfc);
    qtest_writel(qts, RAD_BAR0 + 0xa4, 0x0000ffff);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000000);
    if (select_first && !withhold_select) {
        qtest_writel(qts, RAD_BAR0 + RAD_CG_ALT_MUX, 1);
    }
    qtest_writel(qts, RAD_BAR0 + 0xa0, 0x40000405);
    if (!select_first && !withhold_select) {
        qtest_writel(qts, RAD_BAR0 + RAD_CG_ALT_MUX, 1);
    }
    qtest_clock_step(qts, 1000000);
    qtest_writel(qts, RAD_BAR0 + 0x80, 0xffff8bfc);
    qtest_writel(qts, RAD_BAR0 + 0x8c, 2);
    qtest_writel(qts, RAD_BAR0 + 0x4c, 0x03000000);
    qtest_clock_step(qts, 10000000);
    qtest_writel(qts, RAD_BAR0 + 0x524, pci >> 32);
    qtest_writel(qts, RAD_BAR0 + 0x4f8, pci);
    qtest_writel(qts, RAD_BAR0 + 0x4fc, ctrl);
    qtest_writel(qts, RAD_BAR0 + 0x88, 3);
}

/* The output lead is off: the WAV counts frames, not the lead's silence. */
static QTestState *octane_rad_wav_start(const char *path, uint32_t rate,
                                        const char *extra)
{
    g_autofree char *quoted = g_shell_quote(path);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=radwav,path=%s,out.frequency=%u,out.channels=2,"
        "out.format=s16 -global sgi-rad1-octane.audiodev=radwav "
        "-global sgi-rad1-octane.output-lead-ns=0 %s",
        quoted, rate, extra);
    QTestState *qts = octane_start_args(args);

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    return qts;
}

static unsigned octane_rad_wav_frames(const char *wav, gsize length)
{
    g_assert_cmpuint(length, >=, 44);
    g_assert_cmpuint(ldl_le_p(wav + 40), ==, length - 44);
    return (length - 44) / 4;
}

/* The tune plays once at 32 kHz, then the channel clears its start bit. */
static void test_rad_tune_plays_once(void)
{
    g_autofree char *path = NULL;
    g_autofree char *wav = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-tune-XXXXXX.wav", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = octane_rad_wav_start(path, RAD_TUNE_RATE, "");
    octane_rad_clock_map(qts);
    octane_rad_tune_fill(qts, RAM + (RAD_TUNE_PCI & 0x1fffffff),
                         RAD_TUNE_FRAMES);
    octane_rad_tune_setup(qts, RAD_TUNE_PCI, RAD_TUNE_CTRL, false, false);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);

    /* Frames due at 32 kHz; the position field is 14 bits wide. */
    qtest_clock_step(qts, 250000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 8000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x40000001);

    /*
     * The relay and DAC mute are stored; they silence the host output but
     * leave the transfer alone. No time passes here, so every frame still
     * plays and the sample check below holds.
     */
    qtest_writel(qts, RAD_BAR0 + 0x88, 2);
    qtest_writel(qts, RAD_BAR0 + 0x8c, 3);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x88), ==, 2);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x8c), ==, 3);
    qtest_writel(qts, RAD_BAR0 + 0x88, 3);
    qtest_writel(qts, RAD_BAR0 + 0x8c, 2);

    /* A check at 1 s of tune time still finds the channel busy. */
    qtest_clock_step(qts, 750000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 32000 % 16384);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58) & 1, ==, 1);

    /* The pass is 72,064 frames, 2.252 s: set just before, clear just after. */
    qtest_clock_step(qts, 1250000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58) & 1, ==, 1);
    qtest_clock_step(qts, 3000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x40000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, RAD_TUNE_FRAMES % 16384);

    /* The positions hold once the channel has stopped. */
    qtest_writel(qts, RAD_BAR0 + 0x88, 2);
    qtest_clock_step(qts, 1000000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, RAD_TUNE_FRAMES % 16384);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x18), ==,
                    (RAD_TUNE_FRAMES % 16384) << 4);
    qtest_quit(qts);

    /* Every frame reached the backend, left and right, once and in order. */
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, RAD_TUNE_RATE);
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, RAD_TUNE_FRAMES);
    for (unsigned i = 0; i < RAD_TUNE_FRAMES; i++) {
        g_assert_cmpint((int16_t)lduw_le_p(wav + 44 + i * 4), ==,
                        octane_rad_tune_left(i));
        g_assert_cmpint((int16_t)lduw_le_p(wav + 46 + i * 4), ==,
                        octane_rad_tune_right(i));
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* The rate is 32 kHz in either order, and 29.4 kHz while the select is out. */
static void test_rad_tune_rate(void)
{
    static const struct {
        bool select_first;
        bool withhold;
        unsigned frames;
    } cases[] = {
        { false, false, 8000 },
        { true, false, 8000 },
        { false, true, 7350 },
    };
    QTestState *qts = octane_start();

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        qtest_system_reset(qts);
        octane_rad_tune_setup(qts, 0xa0100000, RAD_TUNE_CTRL,
                              cases[i].select_first, cases[i].withhold);
        qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
        qtest_clock_step(qts, 250000000);
        g_assert_cmpuint(octane_rad_out_frames(qts), ==, cases[i].frames);
    }
    octane_finish(qts);
}

/* The buffer at an unmapped widget address publishes nothing. */
static void test_rad_tune_unmapped(void)
{
    g_autofree char *path = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *wav = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-tune-XXXXXX.wav", &path, NULL);
    int lfd = g_file_open_tmp("octane-rad-tune-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(lfd, >=, 0);
    close(fd);
    close(lfd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d guest_errors -D %s", quoted);
    qts = octane_rad_wav_start(path, RAD_TUNE_RATE, extra);
    octane_rad_tune_setup(qts, 0xa0100000, RAD_TUNE_CTRL, false, false);
    /* The direct window now points at a widget with no memory behind it. */
    qtest_writel(qts, BRIDGE_REG(0x080), 9u << 20);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
    qtest_clock_step(qts, 250000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);

    /* The channel stopped on the error and stays stopped. */
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_clock_step(qts, 250000000);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x2c), ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, 0);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "analog output DMA at 0xa0100000 failed"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * Without end of descriptor the control word links to a descriptor nobody
 * programmed. The first lap plays; the link is reported as unsupported,
 * the channel stops and its start bit is left alone.
 */
static void test_rad_tune_unlinked(void)
{
    g_autofree char *path = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *wav = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-tune-XXXXXX.wav", &path, NULL);
    int lfd = g_file_open_tmp("octane-rad-tune-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(lfd, >=, 0);
    close(fd);
    close(lfd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_rad_wav_start(path, RAD_TUNE_RATE, extra);
    octane_rad_tune_fill(qts, RAM + 0x100000, RAD_TUNE_FRAMES);
    octane_rad_tune_setup(qts, 0xa0100000, RAD_TUNE_CTRL & ~4u, false, false);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
    qtest_clock_step(qts, 2300000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, RAD_TUNE_FRAMES % 16384);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x40000001);
    qtest_clock_step(qts, 1000000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, RAD_TUNE_FRAMES % 16384);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, RAD_TUNE_FRAMES);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "links to descriptor 0, which was never "
                                 "programmed"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/* A nonzero index beside end of descriptor is ignored, and logged. */
static void test_rad_tune_index_ignored(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    g_autofree char *log = NULL;
    QTestState *qts;
    int lfd = g_file_open_tmp("octane-rad-tune-XXXXXX", &log_path, NULL);

    g_assert_cmpint(lfd, >=, 0);
    close(lfd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_start_args(extra);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");

    /* 512 frames at 32 kHz take 16 ms. */
    octane_rad_tune_setup(qts, 0xa0100000, 0xfffff004 | (7 << 3), false,
                          false);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 512);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x40000000);

    /* Index 0 is the form every known writer uses and needs no report. */
    qtest_writel(qts, RAD_BAR0 + 0x4fc, 0xfffff004);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x40000001);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 1024);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x40000000);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "control 0xfffff03c has end of descriptor"));
    g_assert_null(strstr(log, "control 0xfffff004"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/* Fill a 4 KiB output ring, 512 frames, with a ramp to check the wav by. */
static void octane_rad_ramp_fill(QTestState *qts, uint64_t ram)
{
    for (unsigned i = 0; i < 512; i++) {
        uint32_t left = 0x1000 + i;
        uint32_t right = -(0x2000 + i);

        qtest_writel(qts, ram + i * 8, (left << 8) | 0x5a);
        qtest_writel(qts, ram + i * 8 + 4, (right << 8) | 0xa5);
    }
}

/* Whether wav frame i holds ring frame i % 512, or silence. */
static void octane_rad_ramp_check(const char *wav, unsigned i, bool silent)
{
    int16_t left = lduw_le_p(wav + 44 + i * 4);
    int16_t right = lduw_le_p(wav + 46 + i * 4);

    g_assert_cmpint(left, ==, silent ? 0 : 0x1000 + i % 512);
    g_assert_cmpint(right, ==, silent ? 0 : -(int)(0x2000 + i % 512));
}

/*
 * Run the analog output on a 4 KiB ring whose control word links to
 * descriptor RAM entry `entry`, for 100 ms at 44.1 kHz. With `program` 1 the
 * entry holds the same descriptor, the way IRIX (entry 1) and Linux (entry 7)
 * program the entry they link to; with 2 it holds an address and a zero
 * control word, which cannot be played; with 0 it is left alone.
 */
static void octane_rad_link_run(unsigned entry, int program,
                                const char *path, const char *log_path,
                                unsigned *frames, uint32_t *control)
{
    g_autofree char *quoted = g_shell_quote(log_path);
    g_autofree char *extra = g_strdup_printf(
        "-d unimp,guest_errors -D %s", quoted);
    QTestState *qts = octane_rad_wav_start(path, 44100, extra);
    uint32_t ctrl = 0xfffff000 | (entry << 3);
    uint32_t slot = 0x400 + entry * 12;

    octane_rad_clock_map(qts);
    octane_rad_ramp_fill(qts, RAM + 0xa000);
    qtest_writel(qts, RAD_BAR0 + 0x4f8, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x524, 0);
    qtest_writel(qts, RAD_BAR0 + 0x4fc, ctrl);
    if (program) {
        qtest_writel(qts, RAD_BAR0 + slot, 0xa000a000);
        qtest_writel(qts, RAD_BAR0 + slot + 4, 0);
        qtest_writel(qts, RAD_BAR0 + slot + 8, program == 1 ? ctrl : 0);
        g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + slot + 8), ==,
                        program == 1 ? ctrl : 0);
    }
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 100000000);
    *frames = octane_rad_out_frames(qts);
    *control = qtest_readl(qts, RAD_BAR0 + 0x58);
    /* Let the host backend take what it was given before the file closes. */
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_clock_step(qts, 20000000);
    qtest_quit(qts);
}

/*
 * IRIX links entry 1 to itself and Linux entry 7: both keep playing. Entry 15
 * shares its words with the second status-DMA set; that a link to it is
 * followed like any other entry is inferred, the layout being extrapolated.
 */
static void test_rad_link_programmed(gconstpointer data)
{
    const unsigned entry = GPOINTER_TO_UINT(data);
    g_autofree char *path = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *wav = NULL;
    g_autofree char *log = NULL;
    unsigned frames;
    uint32_t control;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-link-XXXXXX.wav", &path, NULL);
    int lfd = g_file_open_tmp("octane-rad-link-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(lfd, >=, 0);
    close(fd);
    close(lfd);
    octane_rad_link_run(entry, 1, path, log_path, &frames, &control);

    /* 4410 frames are 8.6 laps of the 512-frame ring. */
    g_assert_cmpuint(frames, ==, 4410);
    g_assert_cmphex(control, ==, 0x20000001);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, 4410);
    for (unsigned i = 0; i < 4410; i++) {
        octane_rad_ramp_check(wav, i, false);
    }
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_null(strstr(log, "links to descriptor"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * A link to an entry nobody programmed is reported and the channel stops after
 * the lap, its start bit left set (model policy; hardware unknown).
 */
static void test_rad_link_unprogrammed(void)
{
    g_autofree char *path = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *wav = NULL;
    g_autofree char *log = NULL;
    unsigned frames;
    uint32_t control;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-link-XXXXXX.wav", &path, NULL);
    int lfd = g_file_open_tmp("octane-rad-link-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(lfd, >=, 0);
    close(fd);
    close(lfd);
    octane_rad_link_run(7, 0, path, log_path, &frames, &control);

    g_assert_cmpuint(frames, ==, 512);
    g_assert_cmphex(control, ==, 0x20000001);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, 512);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "links to descriptor 7, which was never "
                                 "programmed"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/* A programmed entry that cannot be played is a guest error and stops. */
static void test_rad_link_bad(void)
{
    g_autofree char *path = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *wav = NULL;
    g_autofree char *log = NULL;
    unsigned frames;
    uint32_t control;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-link-XXXXXX.wav", &path, NULL);
    int lfd = g_file_open_tmp("octane-rad-link-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(lfd, >=, 0);
    close(fd);
    close(lfd);
    octane_rad_link_run(3, 2, path, log_path, &frames, &control);

    g_assert_cmpuint(frames, ==, 512);
    g_assert_cmphex(control, ==, 0x20000001);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, 512);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "links to descriptor 3, which cannot be "
                                 "played"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * Entries 3 and 5 are the AES3 and ADAT outputs' set B, so while those run
 * a write to them is refused (model policy; whether the chip gates the
 * entries is unknown). An analog output that links to such an entry needs
 * no write: it loads the digital ring and keeps playing it, while a driver
 * that programmed the entry with its own descriptor is refused and logged.
 */
static void test_rad_digital_entry_link(gconstpointer data)
{
    const unsigned entry = GPOINTER_TO_UINT(data);
    const bool adat = entry == 5;
    const uint32_t digital = 0xa0030000, analog = 0xa000a000;
    const uint32_t dctrl = adat ? 0xffffc028 : 0xfffff018;
    const uint32_t link = 0xfffff000 | (entry << 3);
    const uint32_t slot = 0x400 + entry * 12;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("octane-rad-entry-XXXXXX", &log_path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", quoted);
    qts = octane_start_args(extra);
    octane_rad_clock_map(qts);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    octane_rad_digital_out_program(qts, adat, digital, dctrl);
    qtest_writel(qts, RAD_BAR0 + (adat ? 0x50 : 0x54),
                 adat ? 0x60000001 : 0x40000001);

    /* The analog output's working descriptor links to the digital entry. */
    qtest_writel(qts, RAD_BAR0 + 0x4f8, analog);
    qtest_writel(qts, RAD_BAR0 + 0x524, 0);
    qtest_writel(qts, RAD_BAR0 + 0x4fc, link);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);

    /* The driver's copy of its descriptor cannot replace the running ring. */
    qtest_writel(qts, RAD_BAR0 + slot, analog);
    qtest_writel(qts, RAD_BAR0 + slot + 8, link);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + slot), ==, digital);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + slot + 8), ==, dctrl);

    /* Two laps of the analog ring and more: it follows the link and plays. */
    qtest_clock_step(qts, 30000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 1323);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x20000001);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x4f8), ==, digital);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, adat ?
        "unsupported 4-byte BAR0 write at 0x43c value 0xa000a000" :
        "unsupported 4-byte BAR0 write at 0x424 value 0xa000a000"));
    g_assert_null(strstr(log, "links to descriptor"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

/*
 * The release values IRIX and Linux write (0x88 = 3, 0x8c = 2) leave the
 * output audible, and a mute set between sample-clock timer callbacks still
 * lets the frames due before the write play: 1 ms is 44 frames, not a
 * multiple of the eight-frame step. Spans: 44 audible, 44 relay muted, 44
 * audible (0x88 back to 3).
 */
static void test_rad_output_mute_release(void)
{
    g_autofree char *path = NULL;
    g_autofree char *wav = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-mute-XXXXXX.wav", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = octane_rad_wav_start(path, 44100, "");
    octane_rad_clock_map(qts);
    octane_rad_ramp_fill(qts, RAM + 0xa000);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x88, 3);
    qtest_writel(qts, RAD_BAR0 + 0x8c, 2);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 1000000);
    qtest_writel(qts, RAD_BAR0 + 0x88, 2);
    qtest_clock_step(qts, 1000000);
    qtest_writel(qts, RAD_BAR0 + 0x88, 3);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 132);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_clock_step(qts, 20000000);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, 132);
    for (unsigned i = 0; i < 132; i++) {
        octane_rad_ramp_check(wav, i, i >= 44 && i < 88);
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/*
 * The relay mute (0x88 = 2) and the DAC mute (0x8c = 3) send silence to the
 * host while the transfer runs on (inferred). Four 10 ms spans at 44.1 kHz,
 * 441 frames each: audio, relay muted, DAC muted, audio.
 */
static void test_rad_output_mute(void)
{
    g_autofree char *path = NULL;
    g_autofree char *wav = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-mute-XXXXXX.wav", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = octane_rad_wav_start(path, 44100, "");
    octane_rad_clock_map(qts);
    octane_rad_ramp_fill(qts, RAM + 0xa000);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    qtest_clock_step(qts, 10000000);
    qtest_writel(qts, RAD_BAR0 + 0x88, 2);
    qtest_clock_step(qts, 10000000);
    qtest_writel(qts, RAD_BAR0 + 0x88, 0);
    qtest_writel(qts, RAD_BAR0 + 0x8c, 3);
    qtest_clock_step(qts, 10000000);
    qtest_writel(qts, RAD_BAR0 + 0x8c, 0);
    qtest_clock_step(qts, 10000000);
    /* The transfer never paused: 1764 frames, start bit still set. */
    g_assert_cmpuint(octane_rad_out_frames(qts), ==, 1764);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x58), ==, 0x20000001);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_clock_step(qts, 20000000);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    g_assert_cmpuint(octane_rad_wav_frames(wav, length), ==, 1764);
    for (unsigned i = 0; i < 1764; i++) {
        octane_rad_ramp_check(wav, i, i >= 441 && i < 1323);
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* Write `n` analog frames from ring frame `at`, wrapping: a tone or silence. */
static void octane_rad_ring_put(QTestState *qts, unsigned at, unsigned n,
                                bool tone)
{
    for (unsigned i = 0; i < n; i++) {
        uint64_t frame = RAM + 0xa000 + (at + i) % 512 * 8;

        qtest_writel(qts, frame, tone ? 0x100000 : 0);
        qtest_writel(qts, frame + 4, tone ? 0xf00000 : 0);
    }
}

/*
 * IRIX 6.5.13f's mixer, as observed under Smoke 5.0: every millisecond it
 * writes as many frames into the analog ring as the AES3 output has moved,
 * and zeroes what the analog output has played. With the outputs on one
 * clock the 2 ms lead holds and the host hears no silence; a digital output
 * running slower lets the analog read overtake the writes.
 */
static void test_rad_digital_paces_refill(void)
{
    g_autofree char *path = NULL;
    g_autofree char *wav = NULL;
    QTestState *qts;
    gsize length;
    int fd = g_file_open_tmp("octane-rad-refill-XXXXXX.wav", &path, NULL);
    unsigned played = 0, moved = 0, write = 96, frames, first, holes = 0;
    uint32_t adat;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = octane_rad_wav_start(path, 48000, "");
    octane_rad_clock_map(qts);
    octane_rad_cg_load(qts, RAD_CG_OUT_MUX, 0x20000603, 0x0000ffff, 0);
    octane_rad_ring_put(qts, 0, write, true);
    octane_rad_digital_out_program(qts, false, 0xa000b000, 0xfffff018);
    octane_rad_digital_out_program(qts, true, 0xa000c000, 0xffffc028);
    octane_rad_output_program(qts, 0xa000a000);
    qtest_writel(qts, RAD_BAR0 + 0x54, 0x40000001);
    qtest_writel(qts, RAD_BAR0 + 0x50, 0x60000001);
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000001);
    for (unsigned ms = 0; ms < 100; ms++) {
        unsigned out, aes;

        qtest_clock_step(qts, 1000000);
        out = octane_rad_out_frames(qts);
        aes = qtest_readl(qts, RAD_BAR0 + 0x24) >> 18;
        octane_rad_ring_put(qts, played, out - played, false);
        octane_rad_ring_put(qts, write, aes - moved, true);
        write += aes - moved;
        played = out;
        moved = aes;
    }
    adat = qtest_readl(qts, RAD_BAR0 + 0x1c) >> 18;
    /* Long enough for the host to take the tail. */
    qtest_writel(qts, RAD_BAR0 + 0x58, 0x20000000);
    qtest_clock_step(qts, 60000000);
    qtest_quit(qts);

    /* From the first tone frame, 4800 frames are all tone. */
    g_assert_true(g_file_get_contents(path, &wav, &length, NULL));
    frames = octane_rad_wav_frames(wav, length);
    for (first = 0; first < frames && !lduw_le_p(wav + 44 + first * 4);
         first++) {
    }
    g_assert_cmpuint(frames, >=, first + 4800);
    for (unsigned i = first; i < first + 4800; i++) {
        holes += lduw_le_p(wav + 44 + i * 4) != 0x1000;
    }
    g_assert_cmpuint(holes, ==, 0);
    g_assert_cmpuint(played, ==, 4800);
    g_assert_cmpuint(moved, ==, 4800);
    g_assert_cmpuint(adat, ==, 4800);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_rad_ust_clock(void)
{
    QTestState *qts = octane_start();
    uint32_t before;

    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0);
    qtest_clock_step(qts, 9600);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0);

    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_clock_step(qts, 9600);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, 9600);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 10);
    qtest_clock_step(qts, 959);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 10);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 11);

    qtest_writel(qts, RAD_BAR0 + 0x40, 0x02);
    qtest_clock_step(qts, 9600);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 11);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, 9600);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 11);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    before = qtest_readl(qts, RAD_BAR0 + 0x30);
    qtest_clock_step(qts, 10000);
    g_assert_cmpuint(qtest_readl(qts, RAD_BAR0 + 0x30) - before, >=, 3);
    qtest_system_reset(qts);
    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0);
    octane_finish(qts);
}

static void test_rad_ust_word_and_wrap(void)
{
    QTestState *qts = octane_start();
    const uint64_t device_reg = BRIDGE + 0x200 + 8 * 3 + 4;

    octane_rad_map(qts);
    g_assert_cmphex(qtest_readl(qts, device_reg) & (1u << 13), ==, 0);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, UINT64_C(0x01020304) * 960);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0x01020304);
    qtest_clock_step(qts, (UINT64_C(0xffffffff) - 0x01020304) * 960);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0xffffffff);
    qtest_clock_step(qts, 960);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, 0);
    octane_finish(qts);
}

static void test_rad_ust_unsupported(void)
{
    g_autofree char *log_path = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *args = NULL;
    g_autofree char *log = NULL;
    int fd = g_file_open_tmp("octane-rad-ust-XXXXXX", &log_path, NULL);
    QTestState *qts;
    const uint64_t device_reg = BRIDGE + 0x200 + 8 * 3 + 4;
    uint8_t byte;
    uint16_t half;
    uint32_t count;
    uint64_t wide;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    quoted = g_shell_quote(log_path);
    args = g_strdup_printf("-d unimp -D %s", quoted);
    qts = octane_start_args(args);
    octane_rad_map(qts);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, 960);
    count = qtest_readl(qts, RAD_BAR0 + 0x30);
    g_assert_cmphex(count, ==, 1);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0e);
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x55);
    qtest_writel(qts, RAD_BAR0 + 0x30, 0x12345678);
    /*
     * Bridge posts writes but returns failed reads to the requester. The
     * RAD log and later enable check prove rejection without state changes.
     * Narrow CPU addresses correct back to the same BAR0 offset.
     */
    g_assert_cmpuint(memtx_writeb(qts, RAD_BAR0 + 0x43, 0x0a), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, RAD_BAR0 + 0x43, &byte), ==,
                     MEMTX_ERROR);
    g_assert_cmpuint(memtx_writew(qts, RAD_BAR0 + 0x42, 0x0a), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readw(qts, RAD_BAR0 + 0x42, &half), ==,
                     MEMTX_ERROR);
    qtest_readl(qts, RAD_BAR0 + 0x40);
    /* A 64-bit Bridge cycle reaches RAD whole when Device(3) says 64-bit. */
    qtest_writel(qts, device_reg, qtest_readl(qts, device_reg) | (1u << 22));
    g_assert_cmpuint(memtx_writeq(qts, RAD_BAR0 + 0x40,
                                     UINT64_C(0x1122334455667788)), ==,
                     MEMTX_OK);
    g_assert_cmpuint(memtx_readq(qts, RAD_BAR0 + 0x40, &wide), ==,
                     MEMTX_ERROR);
    qtest_writel(qts, device_reg, qtest_readl(qts, device_reg) & ~(1u << 22));
    qtest_writel(qts, RAD_BAR0 + 0x40, 0x0a);
    qtest_clock_step(qts, 9600);
    g_assert_cmphex(qtest_readl(qts, RAD_BAR0 + 0x30), ==, count + 10);
    octane_finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 write at 0x30"));
    g_assert_nonnull(strstr(log, "unsupported 1-byte BAR0 write at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 1-byte BAR0 read at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 2-byte BAR0 write at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 2-byte BAR0 read at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 4-byte BAR0 read at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 8-byte BAR0 write at 0x40"));
    g_assert_nonnull(strstr(log, "unsupported 8-byte BAR0 read at 0x40"));
    g_assert_cmpint(g_unlink(log_path), ==, 0);
}

static void test_rad_ust_migration(void)
{
    for (unsigned mode = 0; mode < 3; mode++) {
        g_autoptr(GError) error = NULL;
        g_autofree char *directory = g_dir_make_tmp("octane-rad-mig-XXXXXX",
                                                     &error);
        g_autofree char *socket = NULL;
        g_autofree char *uri = NULL;
        QTestState *from, *to;

        g_assert_no_error(error);
        socket = g_build_filename(directory, "migration.sock", NULL);
        uri = g_strdup_printf("unix:%s", socket);
        from = octane_start_args_fresh_64("");
        to = octane_start_args_fresh_64("-incoming defer");
        octane_rad_map(from);
        qtest_writel(from, RAD_BAR0 + 0x40, 0x0e);
        if (mode != 1) {
            qtest_writel(from, RAD_BAR0 + 0x40, 0x0a);
            qtest_clock_step(from, 1234);
        }
        if (mode == 2) {
            qtest_writel(from, RAD_BAR0 + 0x40, 0x02);
        }
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
        sgi_migrate_stopped(from, uri);
        g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x30), ==,
                        mode == 1 ? 0 : 1);
        qtest_clock_step(to, mode == 0 ? 686 : 960);
        g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x30), ==,
                        mode == 0 ? 2 : mode == 1 ? 0 : 1);
        if (mode == 1) {
            qtest_writel(to, RAD_BAR0 + 0x40, 0x0a);
            qtest_clock_step(to, 960);
            g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x30), ==, 1);
        } else if (mode == 2) {
            qtest_writel(to, RAD_BAR0 + 0x40, 0x0e);
            qtest_writel(to, RAD_BAR0 + 0x40, 0x0a);
            qtest_clock_step(to, 686);
            g_assert_cmphex(qtest_readl(to, RAD_BAR0 + 0x30), ==, 2);
        }
        qtest_quit(to);
        qtest_quit(from);
        if (g_file_test(socket, G_FILE_TEST_EXISTS)) {
            g_assert_cmpint(g_unlink(socket), ==, 0);
        }
        g_assert_cmpint(g_rmdir(directory), ==, 0);
    }
}

static void test_firmware_rejections(void)
{
    const char *absent[] = {
        qtest_qemu_binary(NULL), "-M", "octane", "-m", "128M",
        "-display", "none", NULL
    };
    const char *missing[] = {
        qtest_qemu_binary(NULL), "-M", "octane", "-m", "128M",
        "-bios", "/nonexistent/octane-prom", "-display", "none", NULL
    };
    g_autofree char *oversized = NULL;
    g_autofree char *error_output = NULL;
    int status;
    int fd = g_file_open_tmp("octane-oversized-XXXXXX", &oversized, NULL);
    const char *too_large[] = {
        qtest_qemu_binary(NULL), "-M", "octane", "-m", "128M",
        "-bios", oversized, "-display", "none", NULL
    };

    g_assert_true(sgi_spawn_refused((char **)absent, 0, NULL, &error_output,
                                    &status, NULL));
    g_test_message("no firmware: %s", error_output);
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output,
                           "octane: no boot PROM: pass -bios, or bind "
                           "node<N>-flash for every node"));
    g_clear_pointer(&error_output, g_free);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, MiB + 1), ==, 0);
    close(fd);
    g_assert_true(sgi_spawn_refused((char **)missing, 0, NULL, &error_output,
                                    &status, NULL));
    g_test_message("missing firmware: %s", error_output);
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output, "octane: cannot find PROM image "
                            "'/nonexistent/octane-prom'"));
    g_clear_pointer(&error_output, g_free);
    g_assert_true(sgi_spawn_refused((char **)too_large, 0, NULL, &error_output,
                                    &status, NULL));
    g_test_message("oversized firmware: %s", error_output);
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output, "PROM image exceeds flash capacity "
                            "(1048576 bytes)"));
    g_assert_cmpint(unlink(oversized), ==, 0);
}

/*
 * Every Octane offering's -M value starts its machine: a launcher passes
 * the catalogue's string unchanged, so it may name only properties the
 * machine has.
 */
static void test_catalogue_machine_options(void)
{
    QTestState *qts = octane_start();
    QDict *response = qtest_qmp(qts, "{'execute': 'query-sgi-machines'}");
    QDict *machines = qdict_get_qdict(response, "return");
    QList *offerings = qdict_get_qlist(machines, "offerings");
    g_autofree char *quoted = g_shell_quote(flash_path);
    const QListEntry *entry;
    unsigned int started = 0;

    QLIST_FOREACH_ENTRY(offerings, entry) {
        QDict *offering = qobject_to(QDict, qlist_entry_obj(entry));
        const char *product = qdict_get_str(offering, "product");
        bool octane2 = g_str_equal(product, "octane2");
        QTestState *machine;

        if (!octane2 && !g_str_equal(product, "octane")) {
            continue;
        }
        machine = qtest_initf(MEMTX_TEST_DEVICE "-M %s -smp %" PRId64
                              " -m 64M -cpu %s -bios %s -S",
                              qdict_get_str(offering, "machine-options"),
                              qdict_get_int(offering, "smp"),
                              octane2 ? OCTANE2_CPU : "R10000", quoted);
        qtest_quit(machine);
        started++;
    }
    /* One offering per product and supported processor count. */
    g_assert_cmpuint(started, ==, 4);
    qobject_unref(response);
    octane_finish(qts);
}


/*
 * Each product takes only its catalogue processor part, refused with
 * QEMU's own invalid-CPU message as the SN machines refuse theirs.
 */
static void test_cpu_type(void)
{
    g_autofree char *bios = g_strdup_printf("-bios %s -cpu R14000",
                                            flash_path);
    g_autofree char *octane2 = g_strdup_printf("-bios %s -cpu R10000",
                                               flash_path);

    octane_storage_rejected("octane", bios, "Invalid CPU model: R14000");
    octane_storage_rejected("octane2", octane2,
                            "Invalid CPU model: R10000");
}

/* -kernel is refused with the SN machines' wording, not ignored. */
static void test_kernel_refused(void)
{
    g_autofree char *extra = g_strdup_printf("-bios %s -kernel %s",
                                             flash_path, flash_path);

    octane_storage_rejected("octane", extra,
                            "octane: stock-PROM boot only; boot a kernel "
                            "through the PROM's own TFTP netboot or a disk "
                            "image, not -kernel");
}


/*
 * As on the SN machines, -nic with no model reaches the onboard IOC3 and
 * a -drive with no interface lands on the internal SCSI bus.
 */
static void test_default_nic_and_disk(void)
{
    g_autofree char *dir = g_dir_make_tmp("octane-defaults-XXXXXX", NULL);
    g_autofree char *disk = g_build_filename(dir, "disk.raw", NULL);
    g_autofree char *extra = NULL;
    g_autofree char *network = NULL;
    g_autoptr(QDict) blocks = NULL;
    QTestState *qts;
    const QListEntry *entry;
    bool attached = false;

    octane_make_store(disk, MiB, 0, 0);
    extra = g_strdup_printf("-nic user -drive id=disk0,file=%s,format=raw",
                            disk);
    qts = octane_start_args(extra);
    network = qtest_hmp(qts, "info network");
    g_test_message("info network: %s", network);
    g_assert_nonnull(strstr(network, "model=sgi-ioc3-eth"));
    blocks = qtest_qmp(qts, "{'execute': 'query-block'}");
    QLIST_FOREACH_ENTRY(qdict_get_qlist(blocks, "return"), entry) {
        QDict *block = qobject_to(QDict, qlist_entry_obj(entry));

        if (g_str_equal(qdict_get_str(block, "device"), "disk0")) {
            g_test_message("disk0 is on %s", qdict_get_str(block, "qdev"));
            attached = strstr(qdict_get_str(block, "qdev"),
                              "internal-scsi") != NULL;
        }
    }
    g_assert_true(attached);
    octane_finish(qts);
    g_assert_cmpint(g_unlink(disk), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * topology= and nodes= resolve through the shared catalogue resolver, so
 * Octane refuses a node count or topology its catalogue does not list as
 * the SN machines do, and reports the count it builds.
 */
static void test_topology_and_nodes(void)
{
    g_autofree char *bios = g_strdup_printf("-bios %s", flash_path);
    QTestState *qts = octane_start_args("-M octane,topology=octane,nodes=1");
    g_autoptr(QDict) nodes = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': "
        "{'path': '/machine', 'property': 'nodes'}}");

    g_assert_cmpint(qdict_get_int(nodes, "return"), ==, 1);
    octane_finish(qts);
    octane_storage_rejected("octane,nodes=2", bios,
                            "topology 'octane' fits 1 node board, not 2");
    octane_storage_rejected("octane,topology=octane2", bios,
                            "octane: unknown topology 'octane2'; known "
                            "topologies: octane");
}

/*
 * The boot flash's select and strap come from the catalogue, which
 * lists both for each Octane topology; the machine properties start
 * from those values and take only booleans.
 */
static void test_flash_wiring_defaults(void)
{
    QTestState *qts = octane_start();
    QDict *response = qtest_qmp(qts, "{'execute': 'query-sgi-machines'}");
    QList *topologies = qdict_get_qlist(qdict_get_qdict(response, "return"),
                                        "topologies");
    g_autoptr(QDict) select = NULL;
    g_autoptr(QDict) strap = NULL;
    g_autofree char *bios = g_strdup_printf("-bios %s", flash_path);
    const QListEntry *entry;
    unsigned int found = 0;

    QLIST_FOREACH_ENTRY(topologies, entry) {
        QDict *topology = qobject_to(QDict, qlist_entry_obj(entry));
        const char *product = qdict_get_str(topology, "product");
        QDict *node, *flash;

        if (!g_str_equal(product, "octane") &&
            !g_str_equal(product, "octane2")) {
            continue;
        }
        node = qobject_to(QDict, qlist_peek(qdict_get_qlist(topology,
                                                            "nodes")));
        flash = qdict_get_qdict(node, "flash");
        /*
         * The reference Octane2's Bridge strap reads 1, so its boot part
         * on chip select 1 answers at the window base (0xc00000). The
         * Octane's wiring is unknown.
         */
        g_assert_cmpint(qdict_get_bool(flash, "select"), ==,
                        g_str_equal(product, "octane2"));
        g_assert_cmpint(qdict_get_bool(flash, "strap"), ==,
                        g_str_equal(product, "octane2"));
        found++;
    }
    g_assert_cmpuint(found, ==, 2);
    qobject_unref(response);
    select = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                       "{'path': '/machine', 'property': 'flash-select'}}");
    strap = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                      "{'path': '/machine', 'property': 'flash-strap'}}");
    g_assert_false(qdict_get_bool(select, "return"));
    g_assert_false(qdict_get_bool(strap, "return"));
    octane_finish(qts);
    octane_storage_rejected("octane,flash-strap=1", bios,
                            "Parameter 'flash-strap' expects 'on' or 'off'");
}

/* "-blockdev ..." for a raw file node named @node. */
static char *octane_blockdev(const char *node, const char *path)
{
    return g_strdup_printf("driver=raw,node-name=%s,file.driver=file,"
                           "file.filename=%s", node, path);
}

/* A @size-byte store at @path filled with @fill, @mark at offset 0. */
static void octane_make_store(const char *path, size_t size, uint8_t fill,
                              uint16_t mark)
{
    g_autofree char *bytes = g_malloc(size);

    memset(bytes, fill, size);
    if (size >= 2) {
        stw_be_p(bytes, mark);
    }
    g_assert_true(g_file_set_contents(path, bytes, size, NULL));
}

static QTestState *octane_start_node_flash(const char *path)
{
    g_autofree char *node = octane_blockdev("flash", path);

    return qtest_initf(MEMTX_TEST_DEVICE
                       "-vga none -M octane,node0-flash=flash "
                       "-m 64M -cpu R10000 -blockdev %s", node);
}

/*
 * node0-flash backs the boot flash with a block node: it reads the file,
 * and a word the CFI program command writes reaches the file and the
 * next QEMU process.
 */
static void test_storage_node_flash(void)
{
    g_autofree char *dir = g_dir_make_tmp("octane-storage-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "node0-flash.raw", NULL);
    g_autofree char *stored = NULL;
    gsize size;
    QTestState *qts;

    octane_make_store(path, MiB, 0xff, 0x1234);
    qts = octane_start_node_flash(path);
    g_assert_cmphex(qtest_readw(qts, FLASH), ==, 0x1234);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x20), ==, 0xffff);
    qtest_writel(qts, BRIDGE_REG(0x020),
                 qtest_readl(qts, BRIDGE_REG(0x020)) | FLASH_WRITE_EN);
    qtest_writew(qts, FLASH, 0x4040);
    qtest_writew(qts, FLASH + 0x20, 0x1290);
    qtest_writew(qts, FLASH, 0x7070);
    g_assert_cmphex(qtest_readw(qts, FLASH), ==, 0x0080);
    qtest_writew(qts, FLASH, 0xffff);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x20), ==, 0x1290);
    octane_finish(qts);

    g_assert_true(g_file_get_contents(path, &stored, &size, NULL));
    g_assert_cmpuint(size, ==, MiB);
    g_assert_cmphex(lduw_be_p(stored + 0x20), ==, 0x1290);
    qts = octane_start_node_flash(path);
    g_assert_cmphex(qtest_readw(qts, FLASH), ==, 0x1234);
    g_assert_cmphex(qtest_readw(qts, FLASH + 0x20), ==, 0x1290);
    octane_finish(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void octane_rtc_map(QTestState *qts)
{
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
}

/*
 * nvram0 and nvram0-clock back the DS1685, as the older sgi-nvram0 and
 * sgi-nvram0-clock drives still do; its RAM reaches the file.
 */
static void test_storage_nvram(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data) & 1;
    bool legacy = GPOINTER_TO_INT(data) & 2;
    g_autofree char *dir = g_dir_make_tmp("octane-nvram-XXXXXX", NULL);
    g_autofree char *nvram = g_build_filename(dir, "nvram0.raw", NULL);
    g_autofree char *clock = g_build_filename(dir, "nvram0-clock.raw", NULL);
    g_autofree char *nvram_node = octane_blockdev("nv", nvram);
    g_autofree char *clock_node = octane_blockdev("nvclock", clock);
    g_autofree char *extra = legacy ?
        g_strdup_printf("-drive if=none,id=sgi-nvram0,file=%s,format=raw "
                        "-drive if=none,id=sgi-nvram0-clock,file=%s,"
                        "format=raw", nvram, clock) :
        g_strdup_printf("-machine nvram0=nv,nvram0-clock=nvclock "
                        "-blockdev %s -blockdev %s", nvram_node, clock_node);
    g_autofree char *stored = NULL;
    gsize size;
    QTestState *qts;

    octane_make_store(nvram, 512, 0, 0);
    octane_make_store(clock, 24, 0, 0);
    qts = octane2 ? octane2_start_args(extra) : octane_start_args(extra);
    octane_rtc_map(qts);
    qtest_writeb(qts, RTC_INDEX, 0x0e);
    qtest_writeb(qts, RTC_DATA, 0x5a);
    octane_finish(qts);

    g_assert_true(g_file_get_contents(nvram, &stored, &size, NULL));
    g_assert_cmpuint(size, ==, 512);
    g_assert_cmphex((uint8_t)stored[0x0e], ==, 0x5a);
    qts = octane2 ? octane2_start_args(extra) : octane_start_args(extra);
    octane_rtc_map(qts);
    qtest_writeb(qts, RTC_INDEX, 0x0e);
    g_assert_cmphex(qtest_readb(qts, RTC_DATA), ==, 0x5a);
    octane_finish(qts);
    g_assert_cmpint(g_unlink(nvram), ==, 0);
    g_assert_cmpint(g_unlink(clock), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void octane_storage_rejected(const char *machine, const char *extra,
                                    const char *message)
{
    g_auto(GStrv) words = g_strsplit(extra, " ", -1);
    GPtrArray *args = g_ptr_array_new();

    g_ptr_array_add(args, (gpointer)qtest_qemu_binary(NULL));
    g_ptr_array_add(args, (gpointer)"-M");
    g_ptr_array_add(args, (gpointer)machine);
    g_ptr_array_add(args, (gpointer)"-m");
    g_ptr_array_add(args, (gpointer)"64M");
    g_ptr_array_add(args, (gpointer)"-display");
    g_ptr_array_add(args, (gpointer)"none");
    g_ptr_array_add(args, (gpointer)"-S");
    g_ptr_array_add(args, (gpointer)"-qmp");
    g_ptr_array_add(args, (gpointer)"stdio");
    for (char **word = words; *word; word++) {
        g_ptr_array_add(args, *word);
    }
    g_ptr_array_add(args, NULL);
    assert_qtest_launch_rejected((const char *const *)args->pdata, message);
    g_ptr_array_free(args, true);
}

static void test_storage_refusals(void)
{
    g_autofree char *dir = g_dir_make_tmp("octane-refusals-XXXXXX", NULL);
    g_autofree char *small = g_build_filename(dir, "small.raw", NULL);
    g_autofree char *right = g_build_filename(dir, "right.raw", NULL);
    g_autofree char *nvram = g_build_filename(dir, "nvram.raw", NULL);
    g_autofree char *clock = g_build_filename(dir, "clock.raw", NULL);
    g_autofree char *small_node = octane_blockdev("flash", small);
    g_autofree char *right_node = octane_blockdev("flash", right);
    g_autofree char *large = g_build_filename(dir, "large.raw", NULL);
    g_autofree char *large_nvram = octane_blockdev("nv", large);
    g_autofree char *nvram_node = octane_blockdev("nv", nvram);
    g_autofree char *clock_node = octane_blockdev("nvclock", clock);
    g_autofree char *extra = NULL;

    /* Sizes in whole sectors: the block layer rounds a length up. */
    octane_make_store(small, 512 * KiB, 0xff, 0x1234);
    octane_make_store(large, 1024, 0, 0);
    octane_make_store(right, MiB, 0xff, 0x1234);
    octane_make_store(nvram, 512, 0, 0);
    octane_make_store(clock, 24, 0, 0);

    extra = g_strdup_printf("-blockdev %s", small_node);
    octane_storage_rejected("octane,node0-flash=flash", extra,
                            "octane: node0-flash is 524288 bytes; it must "
                            "be exactly 1048576");
    g_free(extra);
    extra = g_strdup_printf("-blockdev %s", right_node);
    octane_storage_rejected("octane,node0-flash=missing", extra,
                            "octane: node0-flash names 'missing', which is "
                            "no block node or drive");
    g_free(extra);
    extra = g_strdup_printf("-blockdev %s -drive if=none,id=flash0,file=%s,"
                            "format=raw", right_node, small);
    /* The Octane-only flash-drive spelling of node0-flash is gone. */
    octane_storage_rejected("octane,flash-drive=flash0", extra,
                            "Property 'octane-machine.flash-drive' not "
                            "found");
    g_free(extra);
    extra = g_strdup_printf("-blockdev %s -bios %s", right_node, flash_path);
    octane_storage_rejected("octane,node0-flash=flash", extra,
                            "octane: -bios has no unbound boot flash to "
                            "fill; the bound boot flash already holds the "
                            "PROM");
    g_free(extra);
    extra = g_strdup_printf("-bios %s -blockdev %s", flash_path, large_nvram);
    octane_storage_rejected("octane,nvram0=nv", extra,
                            "octane: nvram0 is 1024 bytes; it must be exactly "
                            "512");
    g_free(extra);
    extra = g_strdup_printf("-bios %s -blockdev %s", flash_path, clock_node);
    octane_storage_rejected("octane,nvram0-clock=nvclock", extra,
                            "octane: nvram0-clock needs nvram0");
    g_free(extra);
    extra = g_strdup_printf("-bios %s -blockdev %s -drive if=none,"
                            "id=sgi-nvram0,file=%s,format=raw", flash_path,
                            nvram_node, small);
    octane_storage_rejected("octane,nvram0=nv", extra,
                            "octane: nvram0 and -drive id=sgi-nvram0 both "
                            "back the same Timekeeper NVRAM");
    g_free(extra);
    /*
     * A drive the SCSI controller has already claimed cannot also back
     * the NVRAM or its clock record: a clean refusal, not an abort.
     */
    extra = g_strdup_printf("-bios %s -drive if=scsi,id=claimed,bus=0,"
                            "unit=1,file=%s,format=raw", flash_path, nvram);
    octane_storage_rejected("octane,nvram0=claimed", extra,
                            "Drive 'claimed' is already in use");
    g_free(extra);
    extra = g_strdup_printf("-bios %s -blockdev %s -drive if=scsi,"
                            "id=claimed,bus=0,unit=1,file=%s,format=raw",
                            flash_path, nvram_node, clock);
    octane_storage_rejected("octane,nvram0=nv,nvram0-clock=claimed", extra,
                            "Drive 'claimed' is already in use");
    g_free(extra);
    /* The same holds for the boot flash. */
    extra = g_strdup_printf("-drive if=scsi,id=claimed,bus=0,unit=1,"
                            "file=%s,format=raw", right);
    octane_storage_rejected("octane,node0-flash=claimed", extra,
                            "Drive 'claimed' is already in use");
    g_free(extra);
    extra = g_strdup_printf("-bios %s -blockdev %s", flash_path, nvram_node);
    octane_storage_rejected("octane,nvram1=nv", extra,
                            "Property 'octane-machine.nvram1' not found");
    for (const char *const *path = (const char *const[]) {
             small, large, right, nvram, clock, NULL }; *path; path++) {
        g_assert_cmpint(g_unlink(*path), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_pci_bar_separation(void)
{
    QTestState *qts = octane_start();
    const uint64_t scsi0 = BRIDGE + 0x200000;
    const uint64_t scsi1 = BRIDGE + 0x400000;

    qtest_writel(qts, CFG(0) + 0x10, 0xffffffff);
    qtest_writel(qts, CFG(1) + 0x10, 0xffffffff);
    qtest_writel(qts, CFG(0) + 0x14, 0xffffffff);
    qtest_writel(qts, CFG(1) + 0x14, 0xffffffff);
    qtest_writel(qts, CFG(2) + 0x10, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, CFG(0) + 0x10), ==, 0xffffff01);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x10), ==, 0xffffff01);
    g_assert_cmphex(qtest_readl(qts, CFG(0) + 0x14), ==, 0xffffff00);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x14), ==, 0xffffff00);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x10), ==, 0xfff00000);

    qtest_writel(qts, CFG(0) + 0x10, 0x00001001);
    qtest_writel(qts, CFG(1) + 0x10, 0x00002001);
    qtest_writel(qts, CFG(0) + 0x14, 0x10000000);
    qtest_writel(qts, CFG(1) + 0x14, 0x11000000);
    qtest_writel(qts, CFG(2) + 0x10, 0x12000000);
    for (unsigned slot = 0; slot < 3; slot++) {
        qtest_writel(qts, CFG(slot) + 0x04, 0x00000003);
        qtest_writel(qts, BRIDGE + 0x200 + 8 * slot + 4,
                     0x1100 + 0x10 * slot);
    }
    g_assert_cmphex(qtest_readl(qts, CFG(0) + 0x10), ==, 0x00001001);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x10), ==, 0x00002001);
    g_assert_cmphex(qtest_readl(qts, CFG(0) + 0x14), ==, 0x10000000);
    g_assert_cmphex(qtest_readl(qts, CFG(1) + 0x14), ==, 0x11000000);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x10), ==, 0x12000000);

    qtest_writew(qts, scsi0 + 0x0c, 1);
    g_assert_cmphex(qtest_readw(qts, scsi0 + 0x0c), ==, 1);
    g_assert_cmphex(qtest_readw(qts, scsi1 + 0x0c), ==, 0);
    qtest_writew(qts, scsi1 + 0x0c, 1);
    g_assert_cmphex(qtest_readw(qts, scsi1 + 0x0c), ==, 1);
    qtest_writeb(qts, UART_A + 7, 0x5a);
    g_assert_cmphex(qtest_readb(qts, UART_A + 7), ==, 0x5a);
    g_assert_cmphex(qtest_readw(qts, scsi0 + 0x0c), ==, 1);
    g_assert_cmphex(qtest_readw(qts, scsi1 + 0x0c), ==, 1);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    octane_finish(qts);
}

static uint16_t octane_isp_ram_transfer(QTestState *qts, uint16_t command,
                                        uint32_t pci_address)
{
    uint16_t result;

    qtest_writew(qts, ISP_MAILBOX(4), 4);
    qtest_writew(qts, ISP_MAILBOX(6), 0);
    qtest_writew(qts, ISP_MAILBOX(7), 0);
    qtest_writew(qts, ISP_MAILBOX(0), command);
    qtest_writew(qts, ISP_MAILBOX(1), 0x2000);
    qtest_writew(qts, ISP_MAILBOX(2), pci_address >> 16);
    qtest_writew(qts, ISP_MAILBOX(3), pci_address);
    qtest_writew(qts, ISP_HOST_CMD, 0x5000);
    result = qtest_readw(qts, ISP_MAILBOX(0));
    qtest_writew(qts, ISP_HOST_CMD, 0x7000);
    qtest_writew(qts, SCSI0_WINDOW + 0x0e, 0);
    return result;
}

static void test_scsi_dma_to_heart_ram(void)
{
    QTestState *qts = octane_start();
    const uint8_t pattern[8] = { 0x10, 0x21, 0x32, 0x43,
                                 0x54, 0x65, 0x76, 0x87 };
    const uint8_t sentinel[8] = { 0xbb, 0xbb, 0xbb, 0xbb,
                                  0xbb, 0xbb, 0xbb, 0xbb };
    uint8_t seen[sizeof(pattern)];

    qtest_writel(qts, CFG(0) + 0x14, 0x10000000);
    qtest_writel(qts, CFG(0) + 0x04, 0x00000006);
    qtest_writel(qts, BRIDGE + 0x200 + 4, 0x1100);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    qtest_memwrite(qts, RAM + 0x5000, pattern, sizeof(pattern));
    memset(seen, 0, sizeof(seen));
    qtest_memwrite(qts, RAM + 0x6000, seen, sizeof(seen));
    qtest_memwrite(qts, RAM + 0x7000, sentinel, sizeof(sentinel));

    g_assert_cmphex(octane_isp_ram_transfer(qts, 1, 0xa0005000), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(octane_isp_ram_transfer(qts, 3, 0xa0006000), ==,
                    ISP_MBOX_COMPLETE);
    qtest_memread(qts, RAM + 0x6000, seen, sizeof(seen));
    g_assert_cmpmem(seen, sizeof(seen), pattern, sizeof(pattern));

    qtest_writel(qts, BRIDGE_REG(0x080), 9u << 20);
    g_assert_cmphex(octane_isp_ram_transfer(qts, 3, 0xa0007000), ==,
                    ISP_MBOX_HOST_ERROR);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);
    g_assert_cmphex(octane_isp_ram_transfer(qts, 1, 0xa8005000), ==,
                    ISP_MBOX_HOST_ERROR);
    qtest_memread(qts, RAM + 0x7000, seen, sizeof(seen));
    g_assert_cmpmem(seen, sizeof(seen), sentinel, sizeof(sentinel));
    octane_finish(qts);
}

/*
 * The window's bytes are the first 16 KiB of SDRAM: a bus master that
 * addresses SDRAM at 0x20000000 sees what the processor stored at zero,
 * and the processor sees what the bus master stored. What a physical bus
 * master reaches there is unknown; this checks the model's path only.
 */
static void test_low_window_shares_sdram_base(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    const uint8_t pattern[8] = { 0x10, 0x21, 0x32, 0x43,
                                 0x54, 0x65, 0x76, 0x87 };
    const uint8_t clear[8] = { 0 };
    uint8_t seen[sizeof(pattern)];

    qtest_writel(qts, CFG(0) + 0x14, 0x10000000);
    qtest_writel(qts, CFG(0) + 0x04, 0x00000006);
    qtest_writel(qts, BRIDGE + 0x200 + 4, 0x1100);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);

    /* Processor store at 0x3ff8, bus master read of SDRAM offset 0x3ff8. */
    qtest_memwrite(qts, 0x3ff8, pattern, sizeof(pattern));
    qtest_memwrite(qts, 0x100, clear, sizeof(clear));
    g_assert_cmphex(octane_isp_ram_transfer(qts, 1, 0xa0003ff8), ==,
                    ISP_MBOX_COMPLETE);
    /* Bus master store at SDRAM offset 0x100, processor read at 0x100. */
    g_assert_cmphex(octane_isp_ram_transfer(qts, 3, 0xa0000100), ==,
                    ISP_MBOX_COMPLETE);
    qtest_memread(qts, 0x100, seen, sizeof(seen));
    g_assert_cmpmem(seen, sizeof(seen), pattern, sizeof(pattern));
    /*
     * Unchanged and unmeasured: the DMA view's guard around the bank edge
     * sends the first eight bytes through the processor view, which faults.
     */
    g_assert_cmphex(octane_isp_ram_transfer(qts, 1, 0xa0000000), ==,
                    ISP_MBOX_HOST_ERROR);
    octane_finish(qts);
}

/* The window is whatever SDRAM sits at 0x20000000, not a fixed bank. */
static void test_low_window_follows_bank_descriptor(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint8_t byte;

    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==,
                    octane2 ? OCTANE2_BANK0 : BANK0);
    g_assert_cmpuint(memtx_writeb(qts, 0x10, 0x5c), ==, MEMTX_OK);
    qtest_writel(qts, HEART + 0x20, (octane2 ? OCTANE2_BANK0 : BANK0) + 1);
    g_assert_cmpuint(memtx_readb(qts, 0x10, &byte), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, 0x3fff, &byte), !=, MEMTX_OK);
    qtest_writel(qts, HEART + 0x20, octane2 ? OCTANE2_BANK0 : BANK0);
    g_assert_cmpuint(memtx_readb(qts, 0x10, &byte), ==, MEMTX_OK);
    g_assert_cmphex(byte, ==, 0x5c);
    octane_finish(qts);
}

/*
 * ECC generation checks processor accesses to SDRAM at 0x20000000 and up.
 * The low window aliases the bank views below those checks, so it sees none
 * of them. Whether the hardware's window is checked is unknown.
 */
static void test_low_window_skips_ecc_generation(gconstpointer data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    QTestState *qts = octane2 ? octane2_start_args("") : octane_start();
    uint8_t byte;

    qtest_writeq(qts, HEART, (1ULL << 15) | 1 | (1ULL << 19) | (1ULL << 20));
    g_assert_cmpuint(memtx_writeb(qts, HIGH_RAM, 0xff), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_writeb(qts, 0x10, 0x6d), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, 0x10, &byte), ==, MEMTX_OK);
    g_assert_cmphex(byte, ==, 0x6d);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    octane_finish(qts);
}

/* An ECC mode adds overlays at 0x20000000 that must not unhide the guard. */
static void test_high_guard_survives_ecc_generation(void)
{
    QTestState *qts = octane_start();
    uint8_t byte;

    qtest_writeq(qts, HEART, (1ULL << 15) | 1 | (1ULL << 19) | (1ULL << 20));
    g_assert_cmpuint(memtx_writeb(qts, HIGH_RAM, 0xff), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, HIGH_GUARD, &byte), !=, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(qts, HIGH_GUARD + 0x3fff, &byte), !=,
                     MEMTX_OK);
    octane_finish(qts);
}

static uint16_t octane_isp_init_queue(QTestState *qts, uint16_t command,
                                      uint32_t pci_address)
{
    uint16_t result;

    qtest_writew(qts, ISP_MAILBOX(1), 4);
    qtest_writew(qts, ISP_MAILBOX(2), pci_address >> 16);
    qtest_writew(qts, ISP_MAILBOX(3), pci_address);
    qtest_writew(qts, ISP_MAILBOX(6), 0);
    qtest_writew(qts, ISP_MAILBOX(7), 0);
    qtest_writew(qts, ISP_MAILBOX(0), command);
    qtest_writew(qts, ISP_HOST_CMD, 0x5000);
    result = qtest_readw(qts, ISP_MAILBOX(0));
    qtest_writew(qts, ISP_HOST_CMD, 0x7000);
    qtest_writew(qts, SCSI0_WINDOW + 0x0e, 0);
    return result;
}

static void test_octane2_scsi_target1_read(void)
{
    g_autofree char *disk_path = g_strdup("octane-scsi-XXXXXX");
    g_autofree char *quoted_path;
    g_autofree char *args;
    QTestState *qts;
    const uint32_t request = 0xa0008000;
    const uint32_t response = 0xa0009000;
    const uint32_t buffer = 0xa000a000;
    const uint64_t before = RAM + 0x9e00;
    const uint64_t after = RAM + 0xa200;
    uint8_t entry[64] = { 0 };
    uint8_t status[64];
    uint8_t data[512];
    uint8_t sector[sizeof(data)];
    uint8_t untouched[sizeof(data)];
    int fd;
    SgiWait w;

    for (size_t i = 0; i < sizeof(sector); i++) {
        sector[i] = i * 73 + 19;
    }
    fd = g_mkstemp(disk_path);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, sector, sizeof(sector)), ==, sizeof(sector));
    g_assert_cmpint(ftruncate(fd, 1024 * 1024), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    quoted_path = g_shell_quote(disk_path);
    args = g_strdup_printf(
        "-drive id=disk0,if=none,file=%s,format=raw "
        "-device scsi-hd,bus=scsi.0,scsi-id=1,lun=0,drive=disk0",
        quoted_path);
    qts = octane2_start_args(args);

    qtest_writel(qts, CFG(0) + 0x14, 0x10000000);
    qtest_writel(qts, CFG(0) + 0x04, 0x00000006);
    /* Keep the PCI descriptors in their little-endian byte order. */
    qtest_writel(qts, BRIDGE + 0x200 + 4,
                 0x1100 | BRIDGE_SWAP_DIRECT);
    qtest_writel(qts, BRIDGE_REG(0x080), 8u << 20);

    memset(data, 0xa5, sizeof(data));
    memset(untouched, 0x5a, sizeof(untouched));
    qtest_memwrite(qts, RAM + 0xa000, data, sizeof(data));
    qtest_memwrite(qts, before, untouched, sizeof(untouched));
    qtest_memwrite(qts, after, untouched, sizeof(untouched));

    g_assert_cmphex(octane_isp_init_queue(qts, 0x0010, request), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(octane_isp_init_queue(qts, 0x0011, response), ==,
                    ISP_MBOX_COMPLETE);

    entry[0] = 0x01; /* Command entry, with no continuation. */
    entry[1] = 1;
    stl_le_p(entry + 4, 0x12345678);
    stw_le_p(entry + 8, 1 << 8); /* Bus 0, target 1, LUN 0. */
    stw_le_p(entry + 10, 6);
    qtest_memwrite(qts, RAM + 0x8000, entry, sizeof(entry));
    qtest_writew(qts, ISP_MAILBOX(4), 1);
    g_assert_cmphex(qtest_readw(qts, ISP_MAILBOX(5)), ==, 1);
    qtest_writew(qts, ISP_HOST_CMD, 0x7000);

    memset(entry, 0, sizeof(entry));
    entry[0] = 0x01;
    entry[1] = 1;
    stl_le_p(entry + 4, 0x07654321);
    stw_le_p(entry + 8, 1 << 8);
    stw_le_p(entry + 10, 10);
    stw_le_p(entry + 18, 1);
    entry[20] = 0x28; /* READ(10), LBA 0, one 512-byte block. */
    entry[28] = 1;
    stl_le_p(entry + 32, buffer);
    stl_le_p(entry + 36, sizeof(data));
    qtest_memwrite(qts, RAM + 0x8040, entry, sizeof(entry));
    qtest_writew(qts, ISP_MAILBOX(4), 2);

    /* File-backed READ(10) can complete after the request doorbell. */
    sgi_wait_start(&w, "READ(10) response");
    while (qtest_readw(qts, ISP_MAILBOX(5)) != 2) {
        qtest_clock_step(qts, 1000);
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readw(qts, ISP_MAILBOX(5)), ==, 2);
    qtest_memread(qts, RAM + 0x9040, status, sizeof(status));
    g_assert_cmphex(status[0], ==, 0x03);
    g_assert_cmphex(ldl_le_p(status + 4), ==, 0x07654321);
    g_assert_cmphex(lduw_le_p(status + 8), ==, 0); /* SCSI GOOD. */
    g_assert_cmphex(lduw_le_p(status + 10), ==, 0); /* IOCB complete. */
    qtest_memread(qts, RAM + 0xa000, data, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), sector, sizeof(sector));
    qtest_memread(qts, before, data, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), untouched, sizeof(untouched));
    qtest_memread(qts, after, data, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), untouched, sizeof(untouched));
    octane_finish(qts);
    g_assert_cmpint(unlink(disk_path), ==, 0);
}

static void test_uncached_attribute_zero(void)
{
    static const uint32_t code[] = {
        0x400a6000, 0x354a0080, 0x408a6000, /* Status.KX = 1 */
        0, 0, 0, 0,
        0x3c089000, 0x0008403c,             /* t0 = 0x9000000000000000 */
        0x3c091f60, 0x35290028, 0x01094025, /* t0 |= IOC3 + 0x28 */
        0x8d0b0000,                         /* lw t3, 0(t0) */
        0x3c0c9600, 0x000c603c,             /* attr 3, ordinary RAM */
        0x3c0d2000, 0x35ad4000, 0x018d6025,
        0xad8b0000,                         /* RAM[0x4000] = t3 */
        0x3c089000, 0x0008403c,
        0x3c091800, 0x35290004, 0x01094025,
        0x8d0b0000,                         /* lw t3, HEART widget ID */
        0xad8b0004,                         /* RAM[0x4004] = t3 */
        0x1000ffff, 0,
    };
    static const uint32_t handler[] = {
        0x3c0c9600, 0x000c603c, 0x3c0d2000, 0x35ad4000,
        0x018d6025, 0x340bdead, 0xad8b0000, 0xad8b0004,
        0x1000ffff, 0,
    };
    uint8_t image[0x400];
    g_autofree char *path = NULL;
    g_autoptr(GError) error = NULL;
    QTestState *qts;
    uint32_t result;
    uint32_t missing;
    int fd;
    SgiWait w;

    memset(image, 0xff, sizeof(image));
    for (unsigned i = 0; i < G_N_ELEMENTS(code); i++) {
        stl_be_p(image + 4 * i, code[i]);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(handler); i++) {
        stl_be_p(image + 0x380 + 4 * i, handler[i]);
    }
    fd = g_file_open_tmp("octane-xkphys-XXXXXX", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_assert_true(g_file_set_contents(path, (const char *)image,
                                      sizeof(image), &error));
    g_assert_no_error(error);
    qts = qtest_initf(MEMTX_TEST_DEVICE
                       "-vga none -M octane -m 128M -cpu R10000 -bios %s "
                      "-accel tcg,thread=single -S", path);
    g_assert_cmpint(unlink(path), ==, 0);

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x28), ==, 0x00400000);
    qtest_writel(qts, RAM + 0x4000, 0xdeadbeef);
    qtest_writel(qts, RAM + 0x4004, 0xdeadbeef);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&w, "guest store at 0x4000");
    for (;;) {
        result = qtest_readl(qts, RAM + 0x4000);
        if (result != 0xdeadbeef) {
            break;
        }
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(result, ==, 0x00400000);
    sgi_wait_start(&w, "guest store at 0x4004");
    for (;;) {
        result = qtest_readl(qts, RAM + 0x4004);
        if (result != 0xdeadbeef) {
            break;
        }
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(result & 0x0fffffff, ==, 0x0c00106d);
    g_assert_cmphex(qtest_readl(qts, ATTR0 + IOC3 + 0x28), ==,
                    qtest_readl(qts, IOC3 + 0x28));
    g_assert_cmphex(qtest_readl(qts, ATTR0 + FLASH), ==,
                    qtest_readl(qts, FLASH));
    qtest_writel(qts, ATTR0 + RAM + 0x5000, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, RAM + 0x5000), ==, 0x12345678);
    g_assert_cmpuint(memtx_readl(qts, ATTR0 + 0x30000000, &missing), !=,
                     MEMTX_OK);
    qtest_quit(qts);
}

static void test_rtc_bytebus(void)
{
    QTestState *qts = octane_start();

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);

    qtest_writeb(qts, RTC_INDEX, 0x0d);
    g_assert_cmphex(qtest_readb(qts, RTC_DATA) & 0x80, ==, 0x80);
    qtest_writeb(qts, RTC_INDEX, 0x0e);
    qtest_writeb(qts, RTC_DATA, 0x5a);
    g_assert_cmphex(qtest_readb(qts, RTC_DATA), ==, 0x5a);
    qtest_writeb(qts, RTC_INDEX, 0x0f);
    qtest_writeb(qts, RTC_DATA, 0xa5);
    qtest_writeb(qts, RTC_INDEX, 0x0e);
    g_assert_cmphex(qtest_readb(qts, RTC_DATA), ==, 0x5a);
    qtest_writeb(qts, ATTR0 + RTC_INDEX, 0x0e);
    g_assert_cmphex(qtest_readb(qts, ATTR0 + RTC_DATA), ==, 0x5a);
    qtest_system_reset(qts);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writeb(qts, RTC_INDEX, 0x0e);
    g_assert_cmphex(qtest_readb(qts, RTC_DATA), ==, 0x5a);
    octane_finish(qts);
}

static void test_heart_interrupt_levels(void)
{
    QTestState *qts = octane_start_args_fresh_64("");
    const uint64_t level0 = 1;
    const uint64_t level1 = 1ULL << 16;
    const uint64_t level2 = 1ULL << 32;

    qtest_irq_intercept_out_named(qts, "/machine/heart", "processor");
    qtest_writeq(qts, HEART + 0x10020, level0 | level1 | level2);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==,
                    level0 | level1 | level2);
    g_assert_false(qtest_get_irq(qts, 0));
    g_assert_false(qtest_get_irq(qts, 1));
    g_assert_false(qtest_get_irq(qts, 2));
    qtest_writeq(qts, HEART + 0x10000, level0 | level1 | level2);
    g_assert_true(qtest_get_irq(qts, 0));
    g_assert_true(qtest_get_irq(qts, 1));
    g_assert_true(qtest_get_irq(qts, 2));
    qtest_writeq(qts, HEART + 0x10028, level1);
    g_assert_true(qtest_get_irq(qts, 0));
    g_assert_false(qtest_get_irq(qts, 1));
    g_assert_true(qtest_get_irq(qts, 2));
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==,
                    level0 | level2);
    qtest_writeq(qts, HEART + 0x10028, level0);
    g_assert_false(qtest_get_irq(qts, 0));
    g_assert_true(qtest_get_irq(qts, 2));
    qtest_writeq(qts, HEART + 0x10000, 0);
    g_assert_false(qtest_get_irq(qts, 2));
    qtest_quit(qts);
}

static void test_serial_a_loopback(void)
{
    QTestState *qts = octane_start();
    const uint64_t uart = BRIDGE + 0x600000 + 0x20178;

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writeb(qts, uart + 4, 0x10);
    qtest_writeb(qts, uart, 0x5a);
    g_assert_cmphex(qtest_readb(qts, uart), ==, 0x5a);
    octane_finish(qts);
}

static void test_serial_a_chardev(void)
{
    int sock;
    QTestState *qts = octane_start_serial(&sock);
    const uint8_t sent = 'I';
    uint8_t received;
    struct timeval deadline = { .tv_sec = SGI_WAIT_S };
    SgiWait w;

    g_assert_cmpint(setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                               &deadline, sizeof(deadline)), ==, 0);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writeb(qts, UART_A + 3, 0x03);
    qtest_writeb(qts, UART_A + 1, 0x01);
    g_assert_cmpint(write(sock, &sent, 1), ==, 1);

    sgi_wait_start(&w, "UART status");
    while (!(qtest_readb(qts, UART_A + 5) & 1)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==,
                    IOC3_SERIAL_IRQ);
    qtest_writel(qts, IOC3 + 0x20, IOC3_SERIAL_IRQ);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x20) & IOC3_SERIAL_IRQ, ==,
                    IOC3_SERIAL_IRQ);

    g_assert_cmphex(qtest_readb(qts, UART_A), ==, sent);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==, 0);

    qtest_writeb(qts, UART_A, 'O');
    g_assert_cmpint(read(sock, &received, 1), ==, 1);
    g_assert_cmphex(received, ==, 'O');
    close(sock);
    octane_finish(qts);
}

static void test_serial_b(const void *data)
{
    bool octane2 = GPOINTER_TO_INT(data);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    socklen_t addrlen = sizeof(addr);
    struct timeval deadline = { .tv_sec = SGI_WAIT_S };
    g_autofree char *quoted = g_shell_quote(flash_path);
    g_autofree char *args = NULL;
    QTestState *qts;
    uint8_t received;
    int listener, sock;

    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    g_assert_cmpint(listener, >=, 0);
    g_assert_cmpint(bind(listener, (struct sockaddr *)&addr, sizeof(addr)),
                    ==, 0);
    g_assert_cmpint(getsockname(listener, (struct sockaddr *)&addr,
                                &addrlen), ==, 0);
    g_assert_cmpint(listen(listener, 1), ==, 0);
    args = g_strdup_printf(
        MEMTX_TEST_DEVICE "-M %s -m 64M -cpu %s -bios %s -S -serial none "
        "-chardev socket,id=portb,host=127.0.0.1,port=%u "
        "-serial chardev:portb",
        octane2 ? "octane2" : "octane",
        octane2 ? OCTANE2_CPU : "R10000", quoted, ntohs(addr.sin_port));
    qts = qtest_init(args);

    g_assert_cmpint(setsockopt(listener, SOL_SOCKET, SO_RCVTIMEO,
                               &deadline, sizeof(deadline)), ==, 0);
    sock = accept(listener, NULL, NULL);
    g_assert_cmpint(sock, >=, 0);
    g_assert_cmpint(setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                               &deadline, sizeof(deadline)), ==, 0);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writeb(qts, UART_B + 4, 0x10);
    qtest_writeb(qts, UART_B, 0x5a);
    g_assert_cmphex(qtest_readb(qts, UART_B), ==, 0x5a);
    qtest_writeb(qts, UART_B + 4, 0);
    qtest_writeb(qts, UART_B + 3, 3);
    qtest_writeb(qts, UART_B, 'B');
    g_assert_cmpint(read(sock, &received, 1), ==, 1);
    g_assert_cmphex(received, ==, 'B');
    close(sock);
    close(listener);
    qtest_quit(qts);
}

static void test_serial_a_interrupt_route(void)
{
    int sock;
    QTestState *qts = octane_start_serial(&sock);
    const uint8_t sent = 'R';
    struct timeval deadline = { .tv_sec = SGI_WAIT_S };
    SgiWait w;

    g_assert_cmpint(setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                               &deadline, sizeof(deadline)), ==, 0);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, BRIDGE_REG(0x030), 8u << 16);
    qtest_writel(qts, BRIDGE_REG(0x038), 0x80);
    qtest_writel(qts, BRIDGE_REG(0x130 + 8 * 4), 16);
    qtest_writel(qts, BRIDGE_REG(0x118), SUPERIO_PIN);
    qtest_writeb(qts, UART_A + 3, 0x03);
    qtest_writeb(qts, UART_A + 1, 0x01);
    g_assert_cmpint(write(sock, &sent, 1), ==, 1);

    sgi_wait_start(&w, "UART status");
    while (!(qtest_readb(qts, UART_A + 5) & 1)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==,
                    IOC3_SERIAL_IRQ);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==, 0);
    qtest_writel(qts, IOC3 + 0x20, IOC3_SERIAL_IRQ);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==,
                    SUPERIO_PIN);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    qtest_writel(qts, IOC3 + 0x24, IOC3_SERIAL_IRQ);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==, 0);
    qtest_writel(qts, IOC3 + 0x20, IOC3_SERIAL_IRQ);
    qtest_writel(qts, BRIDGE_REG(0x108), SUPERIO_PIN);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030) & SUPERIO_VECTOR, ==,
                    SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==, 0);
    qtest_writeq(qts, HEART + 0x10000, SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);
    qtest_writeq(qts, HEART + 0x10000, 0);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030) & SUPERIO_VECTOR, ==,
                    SUPERIO_VECTOR);
    qtest_writeq(qts, HEART + 0x10000, SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);
    qtest_writeq(qts, HEART + 0x10020, 1u << 3);

    g_assert_cmphex(qtest_readb(qts, UART_A), ==, sent);
    g_assert_cmphex(qtest_readl(qts, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==, 0);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 1u << 3);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==, 0);
    close(sock);
    octane_finish(qts);
}

static void test_keyboard_interrupt_route(void)
{
    QTestState *qts = octane_start();
    g_autoptr(QDict) reply = NULL;
    g_autoptr(GString) reply_text = NULL;
    uint32_t receive;

    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, BRIDGE_REG(0x030), 8u << 16);
    qtest_writel(qts, BRIDGE_REG(0x038), 0x80);
    qtest_writel(qts, BRIDGE_REG(0x130 + 8 * 4), 16);
    qtest_writel(qts, BRIDGE_REG(0x118), SUPERIO_PIN);
    qtest_writeq(qts, HEART + 0x10000, UINT64_MAX);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");

    reply = qtest_qmp(qts,
        "{'execute':'input-send-event','arguments':{'events':["
        " {'type':'key','data':{'down':true,'key':"
        " {'type':'qcode','data':'a'}}}]}}");
    if (!qdict_haskey(reply, "return")) {
        reply_text = qobject_to_json(QOBJECT(reply));
        g_error("input-send-event failed: %s", reply_text->str);
    }

    g_assert_cmphex(qtest_readl(qts, IOC3_INT_STATUS) & IOC3_INT_KEYBOARD,
                    ==, IOC3_INT_KEYBOARD);
    receive = qtest_readl(qts, IOC3_KBC_KBD_RECEIVE);
    g_assert_cmphex(receive & IOC3_KBC_RX_VALID_2, ==,
                    IOC3_KBC_RX_VALID_2);
    g_assert_cmphex((receive >> 16) & 0xff, ==, 0x1c);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==, 0);

    qtest_writel(qts, IOC3_INT_ENABLE_SET, IOC3_INT_KEYBOARD);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==,
                    SUPERIO_PIN);
    qtest_writel(qts, BRIDGE_REG(0x108), SUPERIO_PIN);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030) & SUPERIO_VECTOR, ==,
                    SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);

    qtest_writel(qts, IOC3_INT_STATUS, IOC3_INT_KEYBOARD);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==, 0);
    qtest_writel(qts, BRIDGE_REG(0x108), SUPERIO_PIN);
    qtest_writeq(qts, HEART + 0x10000, 0);
    octane_finish(qts);
}

static void test_reset_state(void)
{
    QTestState *qts = octane_start();

    qtest_writel(qts, HEART + 0x20, WIDE);
    qtest_writel(qts, HEART_WIDGET + 0x24, 0x3ca596f0);
    qtest_writeq(qts, HEART + 0x10000, SUPERIO_VECTOR);
    qtest_writeq(qts, HEART + 0x10020, SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(qts, CFG(3) + 0x10, RAD_PCI_BAR0);
    qtest_writel(qts, CFG(3) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 3 + 4, 0x1130);
    qtest_writeb(qts, UART_A + 7, 0x5a);
    g_assert_cmphex(qtest_readb(qts, UART_A + 7), ==, 0x5a);

    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, HEART + 0x20), ==, BANK0);
    g_assert_cmphex(qtest_readl(qts, HEART_WIDGET + 0x24), ==, 0);
    g_assert_cmphex(qtest_readl(qts, ATTR0 + HEART + 0x20), ==, BANK0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10000), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HEART + 0x10030), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x108)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(2) + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CFG(3)), ==, RAD_PCI_ID);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 8) & 0xff, ==, RAD_REVISION);
    g_assert_cmphex(qtest_readl(qts, CFG(3) + 0x10), ==, 0);
    g_assert_cmphex(qtest_readl(qts, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    qtest_writel(qts, CFG(2) + 0x10, 0x10000000);
    qtest_writel(qts, CFG(2) + 0x04, 0x00000002);
    qtest_writel(qts, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    g_assert_cmphex(qtest_readb(qts, UART_A + 7), ==, 0);
    g_assert_cmphex(qtest_readb(qts, ATTR0 + UART_A + 7), ==, 0);
    g_assert_cmphex(qtest_readl(qts, FLASH), ==, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, ATTR0 + FLASH), ==, 0x12345678);
    g_assert_cmphex(octane_cpu_pc(qts), ==, 0xffffffffbfc00000ULL);
    g_assert_cmphex(octane_cpu_cause(qts) & SUPERIO_CAUSE, ==, 0);
    octane_finish(qts);
}

static void test_migration_state(void)
{
    uint8_t low_pattern[LOW_RAM_SIZE];
    uint8_t low_seen[LOW_RAM_SIZE];
    g_autofree char *directory = NULL;
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *other_flash = NULL;
    GError *error = NULL;
    QTestState *from, *to;
    int flash_fd;

    directory = g_dir_make_tmp("octane-migration-XXXXXX", &error);
    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    other_flash = g_build_filename(directory, "other-flash", NULL);
    flash_fd = g_open(other_flash, O_WRONLY | O_CREAT | O_EXCL, 0600);
    g_assert_cmpint(flash_fd, >=, 0);
    g_assert_cmpint(write(flash_fd, "\xaa\xbb\xcc\xdd", 4), ==, 4);
    close(flash_fd);
    from = octane_start_fresh();
    to = octane_start_image_args(other_flash, "-incoming defer");
    g_assert_cmphex(qtest_readl(to, FLASH), ==, 0xaabbccdd);

    for (unsigned i = 0; i < LOW_RAM_SIZE; i++) {
        low_pattern[i] = (i * 37 + (i >> 8) * 13) % 255 + 1;
    }
    qtest_memwrite(from, 0, low_pattern, sizeof(low_pattern));
    g_assert_cmpuint(memtx_writew(from, MPCONF + 0x14, 0xa5b6),
                     ==, MEMTX_OK);
    low_pattern[MPCONF + 0x14] = 0xa5;
    low_pattern[MPCONF + 0x15] = 0xb6;
    qtest_memread(from, 0, low_seen, sizeof(low_seen));
    g_assert_cmpmem(low_seen, sizeof(low_seen), low_pattern,
                    sizeof(low_pattern));

    qtest_writel(from, HEART + 0x20, WIDE);
    qtest_writel(from, HEART_WIDGET + 0x24, 0x3ca596f0);
    qtest_writel(from, HEART_WIDGET + 0x2c, 0x12345678);
    qtest_writeq(from, HEART_WIDGET + 0x28, 0x991b2837a5c37e19ULL);
    qtest_writeq(from, HEART_WIDGET + 0x68, 0x3ff62c07);
    qtest_writeq(from, HEART + 0x50, 0xe524351324f105a7ULL);
    qtest_writeq(from, HEART + 0x58, 0x1adbc29db3c7e85aULL);
    qtest_writeq(from, HEART + 0xb0, 0x71938f76a5c37f7fULL);
    qtest_writeq(from, HEART + 0x30000, 0xfedcba9800246aceULL);
    qtest_writeq(from, HEART + 0x10008, 0x1234567887654321ULL);
    qtest_writeq(from, HIGH_RAM, 0x0123456789abcdefULL);
    qtest_writeq(from, HIGH_RAM + 8, 0xfedcba9876543210ULL);
    qtest_writel(from, CFG(2) + 0x10, 0x10000000);
    qtest_writel(from, CFG(2) + 0x04, 0x00000002);
    qtest_writel(from, BRIDGE + 0x200 + 8 * 2 + 4, 0x1100);
    qtest_writel(from, CFG(3) + 0x10, RAD_PCI_BAR0);
    qtest_writel(from, CFG(3) + 0x04, 0x00000002);
    qtest_writel(from, BRIDGE + 0x200 + 8 * 3 + 4, 0x1130);
    qtest_writeb(from, UART_A + 7, 0x5a);
    qtest_writel(from, BRIDGE_REG(0x030), 8u << 16);
    qtest_writel(from, BRIDGE_REG(0x038), 0x80);
    qtest_writel(from, BRIDGE_REG(0x130 + 8 * 4), 16);
    qtest_writel(from, BRIDGE_REG(0x118), SUPERIO_PIN);
    qtest_writel(from, IOC3 + 0x20, IOC3_SERIAL_IRQ);
    qtest_writel(from, BRIDGE_REG(0x108), SUPERIO_PIN);
    qtest_writeq(from, HEART + 0x10000, SUPERIO_VECTOR);
    qtest_writeb(from, UART_A + 3, 0x03);
    qtest_writeb(from, UART_A + 1, 0x01);
    qtest_writeb(from, UART_A + 4, 0x10);
    qtest_writeb(from, UART_A, 0xa5);
    g_assert_cmphex(qtest_readb(from, UART_A + 5) & 1, ==, 1);
    g_assert_cmphex(qtest_readl(from, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==,
                    IOC3_SERIAL_IRQ);
    g_assert_cmphex(octane_cpu_cause(from) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    qtest_memread(to, 0, low_seen, sizeof(low_seen));
    g_assert_cmpmem(low_seen, sizeof(low_seen), low_pattern,
                    sizeof(low_pattern));
    g_assert_cmphex(qtest_readw(to, MPCONF + 0x14), ==, 0xa5b6);

    g_assert_cmphex(qtest_readl(to, HEART + 0x20), ==, WIDE);
    g_assert_cmphex(qtest_readl(to, HEART_WIDGET + 0x24), ==, 0x3ca592f0);
    g_assert_cmphex(qtest_readq(to, HEART_WIDGET + 0x28), ==, 0xa5c37e19);
    g_assert_cmphex(qtest_readl(to, HEART_WIDGET + 0x2c), ==, 0xa5c37e19);
    g_assert_cmphex(qtest_readl(to, HEART_WIDGET + 0x44), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART_WIDGET + 0x68), ==, 0x3ff62c07);
    g_assert_cmphex(qtest_readq(to, HEART + 0x50), ==,
                    0xe524351324f105a7ULL);
    g_assert_cmphex(qtest_readq(to, HEART + 0x58), ==,
                    0x1adbc29db3c7e85aULL);
    g_assert_cmphex(qtest_readq(to, HEART + 0xb0), ==,
                    0x71938f76a5c37f7fULL);
    g_assert_cmphex(qtest_readq(to, HEART + 0x30000), ==, 0x246ace);
    g_assert_cmphex(qtest_readq(to, HEART + 0x10008), ==,
                    0x1234567887654321ULL);
    g_assert_cmphex(qtest_readq(to, HIGH_RAM), ==, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(to, ATTR0 + HIGH_RAM), ==,
                    0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(to, HIGH_RAM + 4 * UNIT + 8), ==,
                    0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(to, HEART + 0x10000), ==, SUPERIO_VECTOR);
    g_assert_cmphex(qtest_readq(to, HEART + 0x10030) & SUPERIO_VECTOR, ==,
                    SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(to) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);
    qtest_writeq(to, HEART + 0x10000, 0);
    g_assert_cmphex(octane_cpu_cause(to) & SUPERIO_CAUSE, ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART + 0x10030) & SUPERIO_VECTOR, ==,
                    SUPERIO_VECTOR);
    qtest_writeq(to, HEART + 0x10000, SUPERIO_VECTOR);
    g_assert_cmphex(octane_cpu_cause(to) & SUPERIO_CAUSE, ==,
                    SUPERIO_CAUSE);
    g_assert_cmphex(qtest_readl(to, CFG(2) + 0x10), ==, 0x10000000);
    g_assert_cmphex(qtest_readl(to, CFG(3)), ==, RAD_PCI_ID);
    g_assert_cmphex(qtest_readl(to, CFG(3) + 8) & 0xff, ==, RAD_REVISION);
    g_assert_cmphex(qtest_readl(to, CFG(3) + 0x10), ==, RAD_PCI_BAR0);
    g_assert_cmphex(qtest_readl(to, BRIDGE_REG(0x100)) & RAD_PIN, ==, 0);
    g_assert_cmphex(qtest_readb(to, UART_A + 7), ==, 0x5a);
    g_assert_cmphex(qtest_readb(to, ATTR0 + UART_A + 7), ==, 0x5a);
    g_assert_cmphex(qtest_readb(to, UART_A + 5) & 1, ==, 1);
    g_assert_cmphex(qtest_readl(to, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==,
                    IOC3_SERIAL_IRQ);
    g_assert_cmphex(qtest_readl(to, BRIDGE_REG(0x100)) & SUPERIO_PIN, ==,
                    SUPERIO_PIN);
    g_assert_cmphex(qtest_readb(to, UART_A), ==, 0xa5);
    g_assert_cmphex(qtest_readl(to, IOC3 + 0x1c) & IOC3_SERIAL_IRQ, ==, 0);
    g_assert_cmphex(octane_cpu_cause(to) & SUPERIO_CAUSE, ==, 0);
    g_assert_cmphex(qtest_readl(to, FLASH), ==, 0x12345678);

    qtest_system_reset(to);
    g_assert_cmphex(qtest_readl(to, HEART_WIDGET + 0x24), ==, 0);
    g_assert_cmphex(qtest_readl(to, HEART_WIDGET + 0x2c), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART_WIDGET + 0x28), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART_WIDGET + 0x68), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART + 0x50), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART + 0x58), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART + 0xb0), ==, 0);
    g_assert_cmphex(qtest_readq(to, HEART + 0x30000), ==, 0);
    qtest_memread(to, 0, low_seen, sizeof(low_seen));
    /* The window is SDRAM, so a reset keeps the migrated bytes. */
    g_assert_cmpmem(low_seen, sizeof(low_seen), low_pattern,
                    sizeof(low_pattern));

    qtest_quit(to);
    qtest_quit(from);
    if (g_file_test(socket, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(socket), ==, 0);
    }
    g_assert_cmpint(g_unlink(other_flash), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void test_octane2_low_ram_migration(void)
{
    uint8_t pattern[LOW_RAM_SIZE];
    uint8_t seen[LOW_RAM_SIZE];
    g_autofree char *directory = NULL;
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    GError *error = NULL;
    QTestState *from, *to;
    uint8_t byte;

    directory = g_dir_make_tmp("octane2-low-ram-migration-XXXXXX", &error);
    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = octane2_start_args_mem("64M", "");
    to = octane2_start_args_mem("64M", "-incoming defer");

    for (unsigned i = 0; i < LOW_RAM_SIZE; i++) {
        pattern[i] = (i * 37 + (i >> 8) * 13) % 255 + 1;
    }
    qtest_memwrite(from, 0, pattern, sizeof(pattern));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    qtest_memread(to, 0, seen, sizeof(seen));
    g_assert_cmpmem(seen, sizeof(seen), pattern, sizeof(pattern));
    g_assert_cmpuint(memtx_readb(to, LOW_RAM_SIZE - 1, &byte), ==,
                     MEMTX_OK);
    g_assert_cmphex(byte, ==, pattern[LOW_RAM_SIZE - 1]);
    /* The window is SDRAM, so a reset keeps the migrated bytes. */
    qtest_system_reset(to);
    qtest_memread(to, 0, seen, sizeof(seen));
    g_assert_cmpmem(seen, sizeof(seen), pattern, sizeof(pattern));
    qtest_quit(to);
    qtest_quit(from);
    if (g_file_test(socket, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(socket), ==, 0);
    }
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

int main(int argc, char **argv)
{
    int fd;
    const uint8_t bytes[] = { 0x12, 0x34, 0x56, 0x78 };

    g_test_init(&argc, &argv, NULL);
    fd = g_file_open_tmp("octane-flash-XXXXXX", &flash_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, bytes, sizeof(bytes)), ==, sizeof(bytes));
    close(fd);
    qtest_add_func("/octane/widgets-and-memory", test_widgets_and_memory);
    qtest_add_data_func("/octane/heart-bank-wrap/off", GINT_TO_POINTER(0),
                        test_heart_bank_wrap);
    qtest_add_data_func("/octane/heart-bank-wrap/on", GINT_TO_POINTER(1),
                        test_heart_bank_wrap);
    qtest_add_func("/octane/heart-bank-wrap/alias", test_heart_bank_wrap_alias);
    qtest_add_func("/octane/bridge-identity", test_octane_bridge_identity);
    qtest_add_func("/octane/bridge-link-reset", test_octane_bridge_link_reset);
    qtest_add_func("/octane/xbow-fence-lock-errors",
                   test_octane_fence_lock_errors);
    qtest_add_data_func("/octane/cpu-clock", GINT_TO_POINTER(0),
                        test_cpu_clock);
    qtest_add_data_func("/octane2/cpu-clock", GINT_TO_POINTER(1),
                        test_cpu_clock);
    qtest_add_func("/octane2/population", test_octane2_population);
    qtest_add_func("/octane2/xbow-fences-and-lock",
                   test_octane2_fences_and_lock);
    qtest_add_data_func("/octane/board-identities", GINT_TO_POINTER(0),
                        test_board_identities);
    qtest_add_data_func("/octane2/board-identities", GINT_TO_POINTER(1),
                        test_board_identities);
    qtest_add_data_func("/octane/dual-module-identity", GINT_TO_POINTER(0),
                        test_dual_module_identity);
    qtest_add_data_func("/octane2/dual-module-identity", GINT_TO_POINTER(1),
                        test_dual_module_identity);
    qtest_add_data_func("/octane/board-identity-migration", GINT_TO_POINTER(0),
                        test_board_identity_migration);
    qtest_add_data_func("/octane2/board-identity-migration", GINT_TO_POINTER(1),
                        test_board_identity_migration);
    qtest_add_func("/octane/memory-populations", test_memory_populations);
    qtest_add_func("/octane/memory-population-rejections",
                   test_memory_population_rejections);
    qtest_add_func("/octane2/ioc3-config-repeats",
                   test_octane2_ioc3_config_repeats);
    qtest_add_data_func("/octane/ioc3-board-inputs", GINT_TO_POINTER(0),
                        test_ioc3_board_inputs);
    qtest_add_data_func("/octane2/ioc3-board-inputs", GINT_TO_POINTER(1),
                        test_ioc3_board_inputs);
    qtest_add_func("/octane2/ioc3-register-header",
                   test_octane2_ioc3_register_header);
    qtest_add_func("/octane2/ioc3-ethernet", test_octane2_ethernet);
    qtest_add_func("/octane/ioc3-ethernet", test_octane_ethernet);
    qtest_add_data_func("/octane/mac", GINT_TO_POINTER(0), test_octane_mac);
    qtest_add_data_func("/octane2/mac", GINT_TO_POINTER(1), test_octane_mac);
    qtest_add_data_func("/octane/system-id", GINT_TO_POINTER(0),
                        test_octane_system_id);
    qtest_add_data_func("/octane2/system-id", GINT_TO_POINTER(1),
                        test_octane_system_id);
    qtest_add_data_func("/octane/identity-refusals", GINT_TO_POINTER(0),
                        test_octane_identity_refusals);
    qtest_add_data_func("/octane2/identity-refusals", GINT_TO_POINTER(1),
                        test_octane_identity_refusals);
    qtest_add_data_func("/octane/mac-ignores-disk", GINT_TO_POINTER(0),
                        test_octane_mac_ignores_disk);
    qtest_add_data_func("/octane2/mac-ignores-disk", GINT_TO_POINTER(1),
                        test_octane_mac_ignores_disk);
    qtest_add_data_func("/octane/ioc3-parallel", GINT_TO_POINTER(0),
                        test_ioc3_parallel);
    qtest_add_data_func("/octane2/ioc3-parallel", GINT_TO_POINTER(1),
                        test_ioc3_parallel);
    qtest_add_data_func("/octane/ioc3-parallel-chardev", GINT_TO_POINTER(0),
                        test_ioc3_parallel_chardev);
    qtest_add_data_func("/octane2/ioc3-parallel-chardev", GINT_TO_POINTER(1),
                        test_ioc3_parallel_chardev);
    for (unsigned i = 0; i < 2; i++) {
        const char *machine = i ? "octane2" : "octane";
        g_autofree char *path = NULL;

        path = g_strdup_printf("/%s/ioc3-parallel-status-empty", machine);
        qtest_add_data_func(path, GINT_TO_POINTER(i),
                            test_ioc3_parallel_status_empty);
        path = g_strdup_printf("/%s/ioc3-parallel-status-peripheral", machine);
        qtest_add_data_func(path, GINT_TO_POINTER(i),
                            test_ioc3_parallel_status_peripheral);
        path = g_strdup_printf("/%s/no-text-console", machine);
        qtest_add_data_func(path, GINT_TO_POINTER(i), test_no_text_console);
    }
    qtest_add_func("/octane/ioc3-record-lines", test_ioc3_record_lines);
    qtest_add_data_func("/octane/ioc3-keyboard", GINT_TO_POINTER(0),
                        test_ioc3_keyboard);
    qtest_add_data_func("/octane2/ioc3-keyboard", GINT_TO_POINTER(1),
                        test_ioc3_keyboard);
    qtest_add_data_func("/octane/ioc3-parallel-fifo", GINT_TO_POINTER(0),
                        test_ioc3_parallel_fifo);
    qtest_add_data_func("/octane2/ioc3-parallel-fifo", GINT_TO_POINTER(1),
                        test_ioc3_parallel_fifo);
    qtest_add_func("/octane/ioc3-ethernet-polled",
                   test_octane_ethernet_polled);
    qtest_add_func("/octane2/ioc3-ethernet-polled",
                   test_octane2_ethernet_polled);
    qtest_add_func("/octane/ioc3-ethernet-dma-and-interrupt",
                   test_octane_ethernet_dma_and_interrupt);
    qtest_add_func("/octane2/ioc3-ethernet-dma-and-interrupt",
                   test_octane2_ethernet_dma_and_interrupt);
    qtest_add_data_func("/octane/ioc3-lightbar", GINT_TO_POINTER(0),
                        test_ioc3_lightbar);
    qtest_add_data_func("/octane2/ioc3-lightbar", GINT_TO_POINTER(1),
                        test_ioc3_lightbar);
    qtest_add_func("/octane2/serial", test_octane2_serial);
    qtest_add_func("/octane/heart-widget-control", test_heart_widget_control);
    qtest_add_func("/octane/heart-widget-errors", test_heart_widget_errors);
    qtest_add_data_func("/octane/heart-dropped-requests", GUINT_TO_POINTER(0),
                        test_heart_dropped_requests);
    qtest_add_data_func("/octane2/heart-dropped-requests", GUINT_TO_POINTER(1),
                        test_heart_dropped_requests);
    qtest_add_data_func("/octane/heart-diagnostic-storage", GINT_TO_POINTER(0),
                        test_heart_diagnostic_storage);
    qtest_add_data_func("/octane2/heart-diagnostic-storage", GINT_TO_POINTER(1),
                        test_heart_diagnostic_storage);
    qtest_add_func("/octane/heart-divider-onewire-time",
                   test_heart_divider_onewire_time);
    qtest_add_data_func("/octane/low-ram", GINT_TO_POINTER(0), test_low_ram);
    qtest_add_data_func("/octane2/low-ram", GINT_TO_POINTER(1), test_low_ram);
    qtest_add_data_func("/octane/heart-identity", GINT_TO_POINTER(0),
                        test_heart_identity);
    qtest_add_data_func("/octane2/heart-identity", GINT_TO_POINTER(1),
                        test_heart_identity);
    qtest_add_func("/octane/heart-widget-status", test_heart_widget_status);
    qtest_add_func("/octane/flash-and-pci", test_flash_and_pci);
    qtest_add_data_func("/octane/bridge-status-strap", GINT_TO_POINTER(0),
                        test_bridge_status_strap);
    qtest_add_data_func("/octane2/bridge-status-strap", GINT_TO_POINTER(1),
                        test_bridge_status_strap);
    qtest_add_data_func("/octane/heart-measured-words", GINT_TO_POINTER(0),
                        test_heart_measured_words);
    qtest_add_data_func("/octane2/heart-measured-words", GINT_TO_POINTER(1),
                        test_heart_measured_words);
    qtest_add_data_func("/octane/heart-cold-reset", GINT_TO_POINTER(0),
                        test_heart_cold_reset);
    qtest_add_data_func("/octane2/heart-cold-reset", GINT_TO_POINTER(1),
                        test_heart_cold_reset);
    qtest_add_data_func("/octane/crossbow-measured-links",
                        GINT_TO_POINTER(0), test_crossbow_measured_links);
    qtest_add_data_func("/octane2/crossbow-measured-links",
                        GINT_TO_POINTER(1), test_crossbow_measured_links);
    qtest_add_data_func("/octane/alternate-flash", GINT_TO_POINTER(0),
                        test_alternate_flash);
    qtest_add_data_func("/octane2/alternate-flash", GINT_TO_POINTER(1),
                        test_alternate_flash);
    qtest_add_func("/octane/flash-bios-strap", test_flash_bios_strap);
    qtest_add_func("/octane/flash-wiring-defaults",
                   test_flash_wiring_defaults);
    qtest_add_data_func("/octane/flash-select0-strap0", GUINT_TO_POINTER(0),
                        test_flash);
    qtest_add_data_func("/octane/flash-select0-strap1", GUINT_TO_POINTER(1),
                        test_flash);
    qtest_add_data_func("/octane/flash-select1-strap0", GUINT_TO_POINTER(2),
                        test_flash);
    qtest_add_data_func("/octane/flash-select1-strap1", GUINT_TO_POINTER(3),
                        test_flash);
    qtest_add_func("/octane/flash-persistent-migration",
                   test_flash_migration);
    qtest_add_func("/octane/flash-execute", test_flash_execute);
    qtest_add_func("/octane/flash-cpu-program-benchmark-cross-sector",
                   test_flash_cpu_program_benchmark);
    qtest_add_func("/octane/flash-storage-rejections",
                   test_flash_storage_rejections);
    qtest_add_func("/octane/flash-backend-write-error",
                   test_flash_backend_error);
    qtest_add_func("/octane/rad-pci", test_rad_pci);
    qtest_add_data_func("/octane/rad-pci-identity", GINT_TO_POINTER(0),
                        test_rad_pci_identity);
    qtest_add_data_func("/octane2/rad-pci-identity", GINT_TO_POINTER(1),
                        test_rad_pci_identity);
    qtest_add_func("/octane/rad-startup-storage", test_rad_startup_storage);
    qtest_add_func("/octane/rad-startup-unsupported",
                   test_rad_startup_unsupported);
    qtest_add_func("/octane/rad-startup-running", test_rad_startup_running);
    qtest_add_func("/octane/rad-subcode-width-swap",
                   test_rad_subcode_width_swap);
    qtest_add_func("/octane/rad-status-direct", test_rad_status_direct);
    qtest_add_data_func("/octane/rad-status-primary-only", GINT_TO_POINTER(0),
                        test_rad_status_primary_only);
    qtest_add_data_func("/octane/rad-status-unrelated-secondary",
                        GINT_TO_POINTER(1), test_rad_status_primary_only);
    qtest_add_func("/octane/rad-status-routes", test_rad_status_routes);
    qtest_add_func("/octane/rad-output-clock", test_rad_output_clock);
    qtest_add_func("/octane/rad-input-clock", test_rad_input_clock);
    qtest_add_data_func("/octane/rad-digital-input/aes3", GINT_TO_POINTER(0),
                        test_rad_digital_input);
    qtest_add_data_func("/octane/rad-digital-input/adat", GINT_TO_POINTER(1),
                        test_rad_digital_input);
    qtest_add_func("/octane/rad-digital-audiodev-refused",
                   test_rad_digital_audiodev_refused);
    qtest_add_func("/octane/rad-digital-outputs", test_rad_digital_outputs);
    qtest_add_data_func("/octane/rad-digital-entry-link/aes3",
                        GINT_TO_POINTER(3), test_rad_digital_entry_link);
    qtest_add_data_func("/octane/rad-digital-entry-link/adat",
                        GINT_TO_POINTER(5), test_rad_digital_entry_link);
    qtest_add_func("/octane/rad-digital-outputs-migration",
                   test_rad_digital_outputs_migration);
    qtest_add_func("/octane/rad-clock-irix-words", test_rad_clock_irix_words);
    qtest_add_func("/octane/rad-clock-master", test_rad_clock_master);
    qtest_add_func("/octane/rad-clock-generators", test_rad_clock_generators);
    qtest_add_func("/octane/rad-clock-no-select", test_rad_clock_no_select);
    qtest_add_func("/octane/rad-clock-midstream", test_rad_clock_midstream);
    qtest_add_func("/octane/rad-clock-reset", test_rad_clock_reset);
    qtest_add_func("/octane/rad-clock-migration", test_rad_clock_migration);
    qtest_add_func("/octane/rad-tone-sweep", test_rad_tone_sweep);
    qtest_add_func("/octane/rad-aes-subcode", test_rad_aes_subcode);
    qtest_add_func("/octane/rad-status-continuous", test_rad_status_continuous);
    qtest_add_func("/octane/rad-status-overrun", test_rad_status_overrun);
    qtest_add_func("/octane/rad-status-batched-catch-up",
                   test_rad_status_batched_catch_up);
    qtest_add_func("/octane/rad-transfer-migration",
                   test_rad_transfer_migration);
    qtest_add_func("/octane/rad-output-samples", test_rad_output_samples);
    qtest_add_data_func("/octane/rad-output-tail", GINT_TO_POINTER(0),
                        test_rad_output_tail);
    qtest_add_data_func("/octane/rad-output-tail-read-position",
                        GINT_TO_POINTER(1), test_rad_output_tail);
    qtest_add_func("/octane/rad-transfer-failures", test_rad_transfer_failures);
    qtest_add_func("/octane/rad-transfer-unsupported",
                   test_rad_transfer_unsupported);
    qtest_add_func("/octane/rad-tune-plays-once", test_rad_tune_plays_once);
    qtest_add_func("/octane/rad-tune-rate", test_rad_tune_rate);
    qtest_add_func("/octane/rad-tune-unmapped", test_rad_tune_unmapped);
    qtest_add_func("/octane/rad-tune-unlinked", test_rad_tune_unlinked);
    qtest_add_func("/octane/rad-tune-index-ignored",
                   test_rad_tune_index_ignored);
    qtest_add_data_func("/octane/rad-link-programmed-irix",
                        GUINT_TO_POINTER(1), test_rad_link_programmed);
    qtest_add_data_func("/octane/rad-link-programmed-linux",
                        GUINT_TO_POINTER(7), test_rad_link_programmed);
    qtest_add_func("/octane/rad-link-unprogrammed", test_rad_link_unprogrammed);
    qtest_add_data_func("/octane/rad-link-programmed-entry15",
                        GUINT_TO_POINTER(15), test_rad_link_programmed);
    qtest_add_func("/octane/rad-link-bad", test_rad_link_bad);
    qtest_add_func("/octane/rad-output-mute", test_rad_output_mute);
    qtest_add_func("/octane/rad-digital-paces-refill",
                   test_rad_digital_paces_refill);
    qtest_add_func("/octane/rad-output-mute-release",
                   test_rad_output_mute_release);
    qtest_add_func("/octane/rad-clock-select", test_rad_clock_select);
    qtest_add_func("/octane/rad-ust-clock", test_rad_ust_clock);
    qtest_add_func("/octane/rad-ust-word-and-wrap",
                   test_rad_ust_word_and_wrap);
    qtest_add_func("/octane/rad-ust-unsupported",
                   test_rad_ust_unsupported);
    qtest_add_func("/octane/rad-ust-migration",
                   test_rad_ust_migration);
    qtest_add_func("/octane/firmware-rejections", test_firmware_rejections);
    qtest_add_func("/octane/storage/node-flash", test_storage_node_flash);
    qtest_add_data_func("/octane/storage/nvram", GINT_TO_POINTER(0),
                        test_storage_nvram);
    qtest_add_data_func("/octane2/storage/nvram", GINT_TO_POINTER(1),
                        test_storage_nvram);
    qtest_add_data_func("/octane/storage/nvram-legacy-drive",
                        GINT_TO_POINTER(2), test_storage_nvram);
    qtest_add_func("/octane/storage/refusals", test_storage_refusals);
    qtest_add_func("/octane/topology-and-nodes", test_topology_and_nodes);
    qtest_add_func("/octane/cpu-type", test_cpu_type);
    qtest_add_func("/octane/kernel-refused", test_kernel_refused);
    qtest_add_func("/octane/default-nic-and-disk", test_default_nic_and_disk);
    qtest_add_func("/octane/catalogue-machine-options",
                   test_catalogue_machine_options);
    qtest_add_func("/octane/pci-bar-separation", test_pci_bar_separation);
    qtest_add_func("/octane/scsi-dma-to-heart-ram",
                   test_scsi_dma_to_heart_ram);
    for (int octane2 = 0; octane2 < 2; octane2++) {
        const char *machine = octane2 ? "/octane2" : "/octane";
        g_autofree char *path;

        path = g_strdup_printf("%s/low-window-shares-sdram-base", machine);
        qtest_add_data_func(path, GINT_TO_POINTER(octane2),
                            test_low_window_shares_sdram_base);
        g_free(path);
        path = g_strdup_printf("%s/low-window-follows-bank-descriptor",
                               machine);
        qtest_add_data_func(path, GINT_TO_POINTER(octane2),
                            test_low_window_follows_bank_descriptor);
        g_free(path);
        path = g_strdup_printf("%s/low-window-skips-ecc-generation", machine);
        qtest_add_data_func(path, GINT_TO_POINTER(octane2),
                            test_low_window_skips_ecc_generation);
    }
    qtest_add_func("/octane/high-guard-survives-ecc-generation",
                   test_high_guard_survives_ecc_generation);
    qtest_add_func("/octane2/scsi-target1-read",
                   test_octane2_scsi_target1_read);
    qtest_add_func("/octane/uncached-attribute-zero",
                   test_uncached_attribute_zero);
    qtest_add_func("/octane/rtc-bytebus", test_rtc_bytebus);
    qtest_add_func("/octane/serial-a-loopback", test_serial_a_loopback);
    qtest_add_func("/octane/serial-a-chardev", test_serial_a_chardev);
    qtest_add_data_func("/octane/serial-b", GINT_TO_POINTER(0), test_serial_b);
    qtest_add_data_func("/octane2/serial-b", GINT_TO_POINTER(1), test_serial_b);
    qtest_add_func("/octane/serial-a-interrupt-route",
                   test_serial_a_interrupt_route);
    qtest_add_func("/octane/keyboard-interrupt-route",
                   test_keyboard_interrupt_route);
    qtest_add_func("/octane/heart-interrupt-levels",
                   test_heart_interrupt_levels);
    qtest_add_func("/octane/reset-state", test_reset_state);
    qtest_add_func("/octane/migration-state", test_migration_state);
    qtest_add_func("/octane2/low-ram-migration",
                   test_octane2_low_ram_migration);
    int result = g_test_run();
    if (shared_octane_qts) {
        qtest_quit(shared_octane_qts);
    }
    if (shared_octane2_qts) {
        qtest_quit(shared_octane2_qts);
    }
    unlink(flash_path);
    g_free(flash_path);
    return result;
}
