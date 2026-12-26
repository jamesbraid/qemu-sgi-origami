/* SPDX-License-Identifier: BSD-3-Clause */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "hw/misc/sgi-dma-word-test.h"
#include "memtx.h"
#include "sgi-migrate.h"
#include <glib/gstdio.h>

#define BASE 0x17000000ULL
#define PATH "/machine/peripheral/vice"

static QTestState *start_options(unsigned hz, bool stable, const char *extra)
{
    QTestState *s = qtest_initf("-M none -m 32M -cpu R10000 "
        "-device sgi-vice,id=vice,part-id=225,device-clock-hz=%u,"
        "msp-clock-hz=66000000,stable-reference=%s " MEMTX_TEST_DEVICE " %s",
        hz, stable ? "on" : "off", extra);

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    return s;
}

static QTestState *start(void)
{
    return start_options(60000000, true, "");
}

static void test_identity(void)
{
    QTestState *s = start();

    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 0xe1);
    g_assert_cmphex(qtest_readb(s, BASE + 15), ==, 0xe1);
    g_assert_cmphex(qtest_readl(s, BASE + 8), ==, 0);
    g_assert_cmphex(qtest_readq(s, BASE + 0x180), ==, 0x10);
    g_assert_cmphex(qtest_readq(s, BASE + 0x188), ==, 0x11);
    qtest_quit(s);
}


/* IRIX names the chip from the word at 0xc: 0xe2 is DX, 0xe3 is TRE. */
static void test_revisions(void)
{
    for (unsigned id = 0xe2; id <= 0xe3; id++) {
        QTestState *s = qtest_initf(
            "-M none -cpu R10000 -device sgi-vice,id=vice,part-id=%u,"
            "device-clock-hz=66666666,msp-clock-hz=66666666", id);

        qtest_sysbus_mmio_map(s, PATH, 0, BASE);
        g_assert_cmphex(qtest_readl(s, BASE + 0xc), ==, id);
        qtest_quit(s);
    }
}

static void reg(QTestState *s, unsigned offset, uint64_t value)
{
    g_assert_cmpint(memtx_store(s, BASE + offset, value, 8), ==, MEMTX_OK);
}

static uint64_t read_reg(QTestState *s, unsigned offset)
{
    return qtest_readq(s, BASE + offset);
}

static void descriptor(QTestState *s, unsigned channel, unsigned index,
                       uint16_t flags, uint32_t system, uint16_t width,
                       uint16_t stride, uint16_t lines, uint16_t local)
{
    uint16_t words[] = { flags, system >> 16, system, width, stride,
                         lines, local, 0 };

    for (unsigned i = 0; i < 8; i++) {
        reg(s, 0x1000 + channel * 0x100 + index * 0x40 + i * 8, words[i]);
    }
}

static void run(QTestState *s, unsigned channel, unsigned index, bool bypass)
{
    reg(s, 0x180 + channel * 0x40,
        3 | (0x10 << index) | (bypass ? 0x100 : 0));
}

static void finish(QTestState *s)
{
    qtest_clock_step(s, 20000);
}

static void check_bytes(QTestState *s, uint64_t address,
                        const uint8_t *expected, unsigned count)
{
    uint8_t bytes[512];

    g_assert_cmpuint(count, <=, sizeof(bytes));
    if (address >= BASE && address < BASE + 0x100000) {
        /* Bulk qtest IO can dispatch a misaligned eight-byte transaction. */
        for (unsigned i = 0; i < count; i++) {
            bytes[i] = qtest_readb(s, address + i);
        }
    } else {
        qtest_memread(s, address, bytes, count);
    }
    for (unsigned i = 0; i < count; i++) {
        if (bytes[i] != expected[i]) {
            g_test_message("address=0x%" PRIx64 " byte=%u got=%02x want=%02x "
                           "status=%" PRIx64 "/%" PRIx64,
                           address, i, bytes[i], expected[i],
                           read_reg(s, 0x188), read_reg(s, 0x1c8));
            break;
        }
    }
    g_assert_cmpmem(bytes, count, expected, count);
}

/* Missing masking, lane preservation or tail decoding corrupts these values. */
static void test_memories(void)
{
    QTestState *s = start();
    const unsigned writable[] = { 0x2000, 0x2ff8, 0x4000, 0x47f8,
                                  0x7000, 0x77f8, 0x7800, 0x7ff8,
                                  0x8000, 0x87f8, 0x8800, 0x8ff8,
                                  0x9000, 0x97f8 };
    const unsigned holes[] = { 0x3000, 0x3ff8, 0x4800, 0x4ff8,
                              0x6400, 0x6ff8, 0x9800, 0xdff8,
                              0x20000, 0xffff8 };
    uint64_t value;

    for (unsigned i = 0; i < G_N_ELEMENTS(writable); i++) {
        unsigned a = writable[i];
        reg(s, a, 0x0123456789abcdefULL);
        g_assert_cmphex(read_reg(s, a), ==, 0x0123456789abcdefULL);
        g_assert_cmphex(qtest_readb(s, BASE + a), ==, 0x01);
        g_assert_cmphex(qtest_readw(s, BASE + a + 2), ==, 0x4567);
    }
    reg(s, 0x5000, 0xffffffff81234567ULL);
    g_assert_cmphex(read_reg(s, 0x5000), ==, 0x003fffff00234567ULL);
    reg(s, 0x63f8, 0x000123450006789aULL);
    g_assert_cmphex(read_reg(s, 0x63f8), ==, 0x000123450006789aULL);
    for (unsigned i = 0; i < G_N_ELEMENTS(holes); i++) {
        reg(s, holes[i], UINT64_MAX);
        g_assert_cmphex(read_reg(s, holes[i]), ==, 0);
    }
    g_assert_cmpint(memtx_store(s, BASE + 0x2000, 0xabcd, 2), ==, MEMTX_OK);
    g_assert_cmpint(memtx_store(s, BASE + 0x4000, 0xab, 1), ==, MEMTX_OK);
    g_assert_cmpint(memtx_store(s, BASE + 0x5000, 0xabcd, 2), ==, MEMTX_OK);
    g_assert_cmpint(memtx_store(s, BASE + 0x1007, 0x12, 1), ==, MEMTX_OK);
    g_assert_cmpint(memtx_store(s, BASE + 0xf006, 0x1234, 2), ==, MEMTX_OK);
    g_assert_cmpint(memtx_store(s, BASE + 0xf004, 0x12340007, 4), ==, MEMTX_OK);
    reg(s, 0xf000, 0x12340003);
    g_assert_cmphex(read_reg(s, 0xf000), ==, 0x12340003);
    g_assert_cmpint(memtx_load(s, BASE + 0x8001, &value, 4), ==, MEMTX_OK);
    g_assert_cmpint(memtx_store(s, BASE + 0x8001, 0x1234, 8), ==, MEMTX_OK);
    reg(s, 0x100, 0x12345678);
    g_assert_cmpint(memtx_store(s, BASE + 0x107, 0xa9, 1), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x100), ==, 0x123456a9);
    /* Reserved bank bits are retained, not DMA permissions. */
    reg(s, 0x100, 0);
    g_assert_cmpint(memtx_store(s, BASE + 0x2004, 0x10293847, 4), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x2000), ==, 0x0123456710293847ULL);
    g_assert_cmpint(memtx_store(s, BASE + 0x4002, 0xbeef, 2), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x4000), ==, 0x0123beef89abcdefULL);
    g_assert_cmpint(memtx_store(s, BASE + 0x5000, 0xffabcdef, 4), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x5000), ==, 0x002bcdef00234567ULL);
    g_assert_cmpint(memtx_store(s, BASE + 0x1006, 0xa000, 2), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x1000), ==, 0xa000);
    g_assert_cmpint(memtx_store(s, BASE + 0x1004, 0x1234beef, 4), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x1000), ==, 0xbeef);
    g_assert_cmpint(memtx_store(s, BASE + 0xf004, 0x450003, 4), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0xf000), ==, 0x450003);
    qtest_quit(s);
}

/*
 * Strobes must latch zero payloads, masks must neither create nor consume
 * events.
 */
static void test_interrupts(void)
{
    QTestState *s = start();

    qtest_irq_intercept_out_named(s, PATH, "sysbus-irq");
    reg(s, 0x80, 0);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0x10);
    g_assert_false(qtest_get_irq(s, 0));
    reg(s, 0xe010, 0x14);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmpint(memtx_store(s, BASE + 0x1bc, 0x12345678, 4), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0x14);
    reg(s, 0xe008, 0);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0x14);
    reg(s, 0xe008, 0x10);
    g_assert_true(qtest_get_irq(s, 0));
    reg(s, 0xe008, 4);
    g_assert_false(qtest_get_irq(s, 0));
    reg(s, 0x1b8, 0);
    g_assert_true(qtest_get_irq(s, 0));
    reg(s, 0xe010, 0);
    g_assert_false(qtest_get_irq(s, 0));
    reg(s, 0x160, UINT64_MAX);
    g_assert_cmphex(read_reg(s, 0x160), ==, 4);
    qtest_quit(s);
}

/* The flush bit and the fields the chip does not implement change nothing. */
static void test_ignored_bits(void)
{
    QTestState *s = start();

    qtest_writeq(s, 0x12300, 0x0123456789abcdefULL);
    reg(s, 0xe000, 2);
    descriptor(s, 0, 0, 0xa37b, 0x12300, 8, 0, 1, 0x8000);
    reg(s, 0x180, 0xfc00 | 0x200 | 0x100 | 0x13);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0x0123456789abcdefULL);
    g_assert_cmphex(read_reg(s, 0x188) & 7, ==, 1);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x312);
    qtest_quit(s);
}

/* A guest reboot resets the chip and must leave it usable. */
static void test_system_reset(void)
{
    QTestState *s = start();

    qtest_system_reset(s);
    qtest_writeq(s, 0x12300, 0x0123456789abcdefULL);
    reg(s, 0xe000, 2);
    descriptor(s, 0, 0, 0xa000, 0x12300, 8, 0, 1, 0x8000);
    run(s, 0, 0, true);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0x0123456789abcdefULL);
    qtest_quit(s);
}

static void test_bsp_registers(void)
{
    static const struct { unsigned offset, reset, ones; } regs[] = {
        { 0x78, 0, 0xffff }, { 0x110, 0x1c5, 0xfff }, { 0x118, 0, 0xfffe },
        { 0x120, 0, 0 }, { 0x128, 0, 0 }, { 0x140, 0, 0xffff },
        { 0x148, 0, 0 }, { 0x150, 2, 7 }, { 0x158, 0, 0 },
        { 0x168, 1, 0x1d }, { 0x170, 0, 0 }, { 0x178, 0, 0 },
    };
    QTestState *s = start();

    /* The empty bits read set before anything touches the BSP. */
    g_assert_cmphex(read_reg(s, 0x110), ==, 0x1c5);
    for (unsigned i = 0; i < G_N_ELEMENTS(regs); i++) {
        g_assert_cmphex(read_reg(s, regs[i].offset), ==, regs[i].reset);
        reg(s, regs[i].offset, 0xffff);
        g_assert_cmphex(read_reg(s, regs[i].offset), ==, regs[i].ones);
    }
    /* Dropping CTL_STAT bit 2 empties both valid-bit counts. */
    reg(s, 0x110, 0);
    g_assert_cmphex(read_reg(s, 0x170), ==, 0);
    g_assert_cmphex(read_reg(s, 0x178), ==, 0);
    qtest_system_reset(s);
    g_assert_cmphex(read_reg(s, 0x140), ==, 0);
    qtest_quit(s);
}

/* A write signals, the mailbox read takes it, the shadow read does not. */
static void test_mailboxes(void)
{
    QTestState *s = start();

    reg(s, 0x1f8, 0x1234);
    g_assert_cmphex(read_reg(s, 0x30), ==, 0x9234);
    g_assert_cmphex(read_reg(s, 0x30), ==, 0x9234);
    g_assert_cmphex(qtest_readb(s, BASE + 0x1fc), ==, 0);
    g_assert_cmphex(read_reg(s, 0x30), ==, 0x9234);
    g_assert_cmphex(read_reg(s, 0x1f8), ==, 0x9234);
    g_assert_cmphex(read_reg(s, 0x1f8), ==, 0x1234);
    reg(s, 0x1f0, 0x7777);
    reg(s, 0x30, 0x7777);
    g_assert_cmphex(read_reg(s, 0x1f0), ==, 0);
    g_assert_cmphex(read_reg(s, 0x30), ==, 0x1234);
    qtest_quit(s);
}

/*
 * Byte patterns catch reversed direction, fixed values and hidden whole-copy
 * behavior.
 */
static void test_transfer(void)
{
    QTestState *s = start();
    uint8_t pattern[64], expected[64];

    for (unsigned i = 0; i < sizeof(pattern); i++) {
        pattern[i] = i * 37 + 11;
    }
    qtest_memwrite(s, 0x12300, pattern, 64);
    reg(s, 0xe000, 2);
    descriptor(s, 0, 0, 0xa000, 0x12300, 32, 0, 1, 0x87f0);
    run(s, 0, 0, true);
    g_assert_cmphex(read_reg(s, 0x188) & 4, ==, 4);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 0);
    finish(s);
    check_bytes(s, BASE + 0x87f0, pattern, 32);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x219);
    g_assert_cmphex(read_reg(s, 0x160), ==, 1);
    descriptor(s, 1, 3, 0x8000, 0x24000, 16, 24, 2, 0x87f0);
    run(s, 1, 3, true);
    finish(s);
    check_bytes(s, 0x24000, pattern, 16);
    check_bytes(s, 0x24018, pattern + 16, 16);
    g_assert_cmphex(read_reg(s, 0x1c8), ==, 0x281);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0x81);
    reg(s, 0x190, 0xa35c);
    descriptor(s, 0, 1, 0xb000, 0xdeadbeef, 16, 0, 2, 0x9000);
    run(s, 0, 1, false);
    finish(s);
    for (unsigned i = 0; i < 32; i++) {
        expected[i] = i & 1 ? 0x5c : 0xa3;
    }
    check_bytes(s, BASE + 0x9000, expected, 32);
    qtest_quit(s);
}

/*
 * Literal noncontiguous mappings catch page-index, tiling and permission
 * mistakes.
 */
static void test_translation(void)
{
    QTestState *s = start();
    uint8_t a[16], b[16];

    memset(a, 0xa7, sizeof(a));
    memset(b, 0x39, sizeof(b));
    qtest_memwrite(s, 0x2fff8, a, 8);
    qtest_memwrite(s, 0x50000, b, 8);
    reg(s, 0xf000, 0x20003);
    reg(s, 0xf008, 0x50003);
    descriptor(s, 0, 0, 0xa000, 0x80fff8, 16, 0, 1, 0x8000);
    run(s, 0, 0, true); /* Host permission absent: mapping still applies. */
    finish(s);
    check_bytes(s, BASE + 0x8000, a, 8);
    check_bytes(s, BASE + 0x8008, b, 8);
    qtest_memwrite(s, 0x201f8, a, 8);
    qtest_memwrite(s, 0x50000, b, 8);
    descriptor(s, 1, 0, 0xa000, 0x108001f8, 16, 0, 1, 0x8800);
    run(s, 1, 0, false);
    finish(s);
    check_bytes(s, BASE + 0x8800, a, 8);
    check_bytes(s, BASE + 0x8808, b, 8);
    reg(s, 0xf008, 0x50001);
    descriptor(s, 0, 0, 0x8000, 0x810000, 8, 0, 1, 0x8000);
    run(s, 0, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x812);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
    g_assert_cmphex(read_reg(s, 0x160) & 2, ==, 2);
    qtest_quit(s);
}

/* The DV program names the buffer at entry 0 as address 0. */
static void test_translation_low(void)
{
    QTestState *s = start();

    reg(s, 0xf000, 0x20003);
    qtest_writeq(s, 0x20100, 0x0011223344556677ULL);
    descriptor(s, 0, 0, 0xa000, 0x100, 8, 0, 1, 0x8000);
    run(s, 0, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x188) & 7, ==, 1);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0x0011223344556677ULL);
    /* The PAL transfer ends in entry 2; past it the model only refuses. */
    reg(s, 0xf010, 0x20003);
    descriptor(s, 0, 0, 0xa000, 0x20100, 8, 0, 1, 0x8008);
    run(s, 0, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x8008), ==, 0x0011223344556677ULL);
    reg(s, 0xf018, 0x20003);
    descriptor(s, 0, 0, 0xa000, 0x30100, 8, 0, 1, 0x8010);
    run(s, 0, 0, false);
    finish(s);
    /* Busy, with no status code and no DMA error. */
    g_assert_cmphex(read_reg(s, 0x188) & 7, ==, 4);
    g_assert_cmphex(read_reg(s, 0x160) & 2, ==, 0);
    g_assert_cmphex(read_reg(s, 0x8010), ==, 0);
    qtest_quit(s);
}

/* Four descriptors must chain, wrap and skip without inventing a completion. */
static void test_chain(void)
{
    QTestState *s = start();

    reg(s, 0x190, 0x1234);
    descriptor(s, 0, 2, 0x4000, 0, 0, 0, 0, 0);
    descriptor(s, 0, 3, 0x3000, 0, 8, 0, 1, 0x8000);
    descriptor(s, 0, 0, 0xb000, 0, 8, 0, 1, 0x8008);
    run(s, 0, 2, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0x1234123412341234ULL);
    g_assert_cmphex(read_reg(s, 0x8008), ==, 0x1234123412341234ULL);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x219);
    for (unsigned d = 0; d < 4; d++) {
        descriptor(s, 1, d, 0x4000, 0, 0, 0, 0, 0);
    }
    run(s, 1, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 4);
    qtest_quit(s);
}

/* Polling makes no progress; STOP drains only staging; reset discards it. */
static void test_boundaries(void)
{
    QTestState *s = start();
    uint8_t pattern[32];

    memset(pattern, 0x96, sizeof(pattern));
    qtest_memwrite(s, 0x12300, pattern, sizeof(pattern));
    reg(s, 0xe000, 2);
    descriptor(s, 0, 0, 0xa000, 0x12300, 32, 0, 1, 0x8000);
    run(s, 0, 0, true);
    for (unsigned i = 0; i < 20; i++) {
        g_assert_cmphex(read_reg(s, 0x8000), ==, 0);
    }
    qtest_clock_step(s, 17); /* First source fetch. */
    g_assert_cmphex(read_reg(s, 0x198), ==, 0x12300);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 32);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0);
    reg(s, 0x180, 0x117); /* STOP plus pending GO, unchanged fields. */
    finish(s);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0x9696969696969696ULL);
    g_assert_cmphex(read_reg(s, 0x8008), ==, 0);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x119);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 24);
    reg(s, 0x180, 8);
    qtest_clock_step(s, 267);
    reg(s, 0x180, 0);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x10);
    descriptor(s, 0, 0, 0xa000, 0x12300, 32, 0, 1, 0x8800);
    run(s, 0, 0, true);
    qtest_clock_step(s, 17);
    reg(s, 0x180, 8);
    finish(s);
    reg(s, 0x180, 0);
    g_assert_cmphex(read_reg(s, 0x8800), ==, 0);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x11);
    qtest_quit(s);
}

/* A short pulse must remain held, including fractional 60 MHz periods. */
static void test_reset_duration(void)
{
    QTestState *s = start();

    reg(s, 0x190, 0x5678);
    reg(s, 0x180, 8);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x18);
    /* A release with no time between is admitted. */
    reg(s, 0x180, 0);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x10);
    g_assert_cmphex(read_reg(s, 0x190), ==, 0x5678);
    qtest_set_irq_in(s, PATH, "external-reset", 0, 1);
    qtest_clock_step(s, 266);
    qtest_set_irq_in(s, PATH, "external-reset", 0, 0);
    g_assert_cmpint(memtx_store(s, BASE + 0x180, 0x11, 8), ==, MEMTX_OK);
    qtest_clock_step(s, 1);
    qtest_set_irq_in(s, PATH, "external-reset", 0, 0);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x11);
    g_assert_cmphex(read_reg(s, 0x190), ==, 0);
    qtest_quit(s);
}

static void assert_running(QTestState *s)
{
    g_autoptr(QDict) response = qtest_qmp_assert_success_ref(s,
        "{'execute':'query-status'}");

    g_assert_cmpstr(qdict_get_str(response, "status"), !=, "internal-error");
}

/* A transfer the model lacks hangs its channel, not the machine. */
static void assert_stalled(QTestState *s)
{
    assert_running(s);
    g_assert_cmphex(read_reg(s, 0x188) & 7, ==, 4);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0);
}

/* Accesses the chip would swallow read zero and stop nothing. */
static void test_unsupported(void)
{
    QTestState *s = start();
    const unsigned ports[] = { 0x10, 0x38, 0x130, 0x138, 0x1b0, 0x1200 };
    uint64_t value;

    for (unsigned i = 0; i < G_N_ELEMENTS(ports); i++) {
        g_assert_cmpint(memtx_store(s, BASE + ports[i], 1, 8), ==, MEMTX_OK);
        g_assert_cmpint(memtx_load(s, BASE + ports[i], &value, 8),
                       ==, MEMTX_OK);
        g_assert_cmphex(value, ==, 0);
    }
    reg(s, 8, 0xe2);
    g_assert_cmphex(read_reg(s, 8), ==, 0xe1);
    g_assert_cmphex(read_reg(s, 0x80), ==, 0);
    g_assert_cmpint(memtx_store(s, BASE + 0x87, 0, 1), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0);
    reg(s, 0x180, 1);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x11);
    reg(s, 0xe000, 0xfffe);
    g_assert_cmphex(read_reg(s, 0xe000), ==, 2);
    reg(s, 0xf000, 0x1234fffd);
    g_assert_cmphex(read_reg(s, 0xf000), ==, 0x12340001);
    descriptor(s, 0, 0, 0xa000, 0x800000, 0, 0, 1, 0x8000);
    run(s, 0, 0, false);
    finish(s);
    assert_stalled(s);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0);
    /* The other channel still works. */
    reg(s, 0xf008, 0x10003);
    descriptor(s, 1, 0, 0xa000, 0x810000, 8, 0, 1, 0x8008);
    qtest_writeq(s, 0x10000, 0x1122334455667788ULL);
    run(s, 1, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x8008), ==, 0x1122334455667788ULL);
    qtest_quit(s);
}


/* The first fault must preserve the committed prefix and unfinished count. */
static void test_late_fault(void)
{
    QTestState *s = start();
    const uint8_t prefix[] = { 0x2d, 0xa1, 0x17, 0x89, 0x36, 0xc2, 0x44, 0xff };
    const uint8_t zeros[8] = { 0 };

    qtest_memwrite(s, 0x2fff8, prefix, 8);
    reg(s, 0xf000, 0x20003);
    descriptor(s, 0, 0, 0xa000, 0x80fff8, 16, 0, 1, 0x8000);
    run(s, 0, 0, false);
    finish(s);
    check_bytes(s, BASE + 0x8000, prefix, 8);
    check_bytes(s, BASE + 0x8008, zeros, 8);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x71a);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
    g_assert_cmphex(read_reg(s, 0x198), ==, 0x2fff8);
    g_assert_cmphex(read_reg(s, 0x1a0), ==, 0x8000);
    g_assert_cmphex(read_reg(s, 0x160), ==, 2);
    g_assert_cmpint(memtx_store(s, BASE + 0x180, 0x11, 8), ==, MEMTX_OK);
    qtest_quit(s);
}

/*
 * Concurrent fetches must observe ordered traffic, not two snapshots/memmove.
 */
static void test_concurrent(void)
{
    QTestState *s = start();
    const uint8_t first[] = { 0x19, 0x28, 0x37, 0x46, 0x55, 0x64, 0x73, 0x82 };
    const uint8_t old[] = { 0xab, 0xcd, 0xef, 0x01, 0x23, 0x45, 0x67, 0x89 };

    qtest_memwrite(s, 0x12300, first, 8);
    qtest_memwrite(s, BASE + 0x8000, old, 8);
    reg(s, 0xe000, 2);
    descriptor(s, 0, 0, 0xa000, 0x12300, 8, 0, 1, 0x8000);
    descriptor(s, 1, 0, 0x8000, 0x12400, 8, 0, 1, 0x8000);
    run(s, 0, 0, true);
    run(s, 1, 0, true);
    qtest_clock_step(s, 17);
    g_assert_cmphex(read_reg(s, 0x198), ==, 0x12300);
    g_assert_cmphex(read_reg(s, 0x1d8), ==, 0);
    qtest_clock_step(s, 17);
    g_assert_cmphex(read_reg(s, 0x1e0), ==, 0x8000);
    check_bytes(s, BASE + 0x8000, old, 8);
    finish(s);
    check_bytes(s, BASE + 0x8000, first, 8);
    check_bytes(s, 0x12400, old, 8);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0x81);
    qtest_quit(s);
}

/* Every linear index and tiled column/group selects independent backing. */
static void test_translation_indices(void)
{
    QTestState *s = start();

    reg(s, 0xe000, 2);
    for (unsigned i = 0; i < 128; i++) {
        reg(s, 0xf000 + i * 8, ((i + 1) << 16) | 3);
        qtest_writeq(s, ((i + 1) << 16) + 0x2400,
                     0xa718293a4b5c6d00ULL | i);
    }
    for (unsigned i = 0; i < 128; i++) {
        descriptor(s, 0, 0, 0xa000, 0x802400 + (i << 16),
                   8, 0, 1, 0x8000);
        run(s, 0, 0, false);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x8000), ==, 0xa718293a4b5c6d00ULL | i);
        if (i >= 64) {
            continue; /* The tile window reaches the first 64. */
        }
        /*
         * Bits 18:12 = 0x12 give a fixed, independently selected offset
         * 0x2400.
         */
        descriptor(s, 1, 0, 0xa000,
                   0x10812000 + ((i / 8) << 19) + ((i % 8) << 9),
                   8, 0, 1, 0x8800);
        run(s, 1, 0, false);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x8800), ==, 0xa718293a4b5c6d00ULL | i);
    }
    qtest_quit(s);
}

/* Clock-dependent admission must not reduce to a fixed nanosecond delay. */
static void test_other_clocks(void)
{
    const unsigned hz[] = { 50000000, 125000000, 70000000 };

    for (unsigned i = 0; i < G_N_ELEMENTS(hz); i++) {
        QTestState *s = start_options(hz[i], true, "");

        reg(s, 0x180, 8);
        reg(s, 0x180, 0);
        g_assert_cmphex(read_reg(s, 0x180), ==, 0x10);
        qtest_quit(s);
    }
    QTestState *s = start_options(60000000, false, "");
    reg(s, 0x180, 8);
    qtest_clock_step(s, 1000000000);
    g_assert_cmpint(memtx_store(s, BASE + 0x180, 0, 8), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x18);
    qtest_quit(s);
}

/*
 * Two CbYCrY rows split into luma at 0x8000 and chroma at 0x8800.  4:2:0
 * keeps the second row's chroma; luma only leaves the chroma block alone.
 */
static void test_split(void)
{
    static const struct {
        uint16_t flags;
        bool luma;
        int chroma_rows;
    } mode[] = {
        { 0xa800, true, 2 }, { 0xa400, true, 1 },
        { 0xac00, true, 0 }, { 0xa804, false, 2 },
    };
    uint8_t memory[64], luma[32], chroma[32], back[64];

    for (unsigned i = 0; i < 64; i++) {
        memory[i] = 0x40 + i;
    }
    for (unsigned n = 0; n < G_N_ELEMENTS(mode); n++) {
        QTestState *s = start();

        qtest_memwrite(s, 0x10000, memory, sizeof(memory));
        reg(s, 0xe000, 2);
        descriptor(s, 0, 0, mode[n].flags, 0x10000, 32, 32, 2, 0x8000);
        reg(s, 0x1000 + 7 * 8, 0x8800);
        run(s, 0, 0, true);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x160), ==, BIT(0));
        for (unsigned i = 0; i < 32; i++) {
            unsigned row = mode[n].chroma_rows == 1 ? 1 : i / 16;

            luma[i] = mode[n].luma ? memory[i / 16 * 32 + i % 16 * 2 + 1] : 0;
            chroma[i] = i / 16 < mode[n].chroma_rows ?
                        memory[row * 32 + i % 16 * 2] : 0;
        }
        check_bytes(s, BASE + 0x8000, luma, 32);
        check_bytes(s, BASE + 0x8800, chroma, 32);

        /* Writing the blocks back interleaves them again. */
        descriptor(s, 1, 0, mode[n].flags & ~0x2000, 0x20000, 32, 32, 2,
                   0x8000);
        reg(s, 0x1100 + 7 * 8, 0x8800);
        run(s, 1, 0, true);
        finish(s);
        for (unsigned i = 0; i < 64; i++) {
            unsigned row = mode[n].chroma_rows == 1 ? 1 : i / 32;

            if (i & 1) {
                back[i] = mode[n].luma ? memory[i] : 0;
            } else {
                back[i] = mode[n].chroma_rows ? memory[row * 32 + i % 32] : 0;
            }
        }
        check_bytes(s, 0x20000, back, 64);
        qtest_quit(s);
    }
}

static void bsp_program(QTestState *s, const uint16_t *words, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        g_assert_cmpint(memtx_store(s, BASE + 0x4000 + 2 * i, words[i], 2),
                        ==, MEMTX_OK);
    }
}

#define BSP_A(op, r, imm) (0x8000 | (op) << 11 | (r) << 8 | (uint8_t)(imm))
#define BSP_C(op, rd, rs, rt) \
    (0x4000 | (op) << 10 | (rd) << 6 | (rs) << 3 | (rt))
#define BSP_TO(alt, rs)   (0x4000 | 12 << 10 | (alt) << 6 | (rs) << 3)
#define BSP_STOREH(r, n)  BSP_A(3, r, n)
#define BSP_B(op, r, imm) ((op) << 11 | (r) << 8 | (uint8_t)(imm))
#define BSP_GET(r, bits)  (0xc000 | (r) << 6 | ((bits) - 1))
#define BSP_PACK(r, bits) (0xf000 | ((bits) - 1) << 4 | (r))
#define BSP_ALIGN         0xf800
#define BSP_BREAK         BSP_B(4, 0, 0)
/* After a reset the first two 16-bit gets are not stream data. */
#define BSP_SKIP16        (BSP_GET(7, 16) | 0x200)

/* Bits come in through DMA channel 2 and leave through channel 1. */
static void test_bsp_stream(void)
{
    const uint16_t words[] = {
        BSP_GET(1, 16), BSP_GET(2, 8),
        BSP_A(3, 1, 0), BSP_A(3, 2, 1),     /* StoreH r1, r2 */
        BSP_PACK(1, 16), BSP_PACK(1, 4), BSP_ALIGN,
        BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_PACK(0, 8), BSP_BREAK,
    };
    const uint8_t input[8] = { 0x12, 0x34, 0x56, 0x78 };
    const uint8_t output[8] = { 0x12, 0x34, 0x10 };
    QTestState *s = start();

    qtest_memwrite(s, 0x10000, input, sizeof(input));
    reg(s, 0xe000, 2);
    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x78, 0x8000);
    reg(s, 0x150, 0);
    descriptor(s, 1, 0, 0xa060, 0x10000, 8, 0, 1, 0x7800);
    run(s, 1, 0, true);
    descriptor(s, 0, 0, 0x8060, 0x20000, 8, 0, 1, 0x7000);
    run(s, 0, 0, true);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    g_assert_cmphex(read_reg(s, 0x150) & 2, ==, 2);
    g_assert_cmphex(read_reg(s, 0x160) & BIT(5), ==, BIT(5));
    g_assert_cmphex(qtest_readl(s, BASE + 0x8000), ==, 0x12340056);
    /* Flush ends the output transfer once the FIFO has drained. */
    reg(s, 0x180, 0x301);
    finish(s);
    check_bytes(s, 0x20000, output, sizeof(output));
    qtest_quit(s);
}

/* IRIX's drain: a capacity far past the data, ended by a bare flush. */
static void test_flush_drain(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 0x34), BSP_A(7, 1, 0x12),
        BSP_PACK(1, 16), BSP_PACK(1, 16), BSP_PACK(1, 16), BSP_PACK(1, 16),
        BSP_PACK(1, 16), BSP_BREAK,   /* the fifth is still inside */
    };
    const uint8_t output[10] = { 0x12, 0x34, 0x12, 0x34, 0x12,
                                 0x34, 0x12, 0x34, 0x12, 0x34 };
    static const uint16_t flags[] = { 0x8060, 0x0060 };

    for (unsigned i = 0; i < G_N_ELEMENTS(flags); i++) {
        QTestState *s = start();

        reg(s, 0xe000, 2);
        reg(s, 0xf000, 0x20003);
        bsp_program(s, words, G_N_ELEMENTS(words));
        qtest_memset(s, 0x2000a, 0xaa, 6);
        descriptor(s, 1, 0, flags[i], 0x800000, 0, 0, 3, 0x7000);
        reg(s, 0x1c0, 0x11);
        reg(s, 0x150, 0);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 4);
        reg(s, 0x1c0, 0x200);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 1);
        g_assert_cmphex(read_reg(s, 0x1c0), ==, 0x210);
        check_bytes(s, 0x20000, output, sizeof(output));
        /* Nothing is written past the last packed halfword. */
        g_assert_cmphex(qtest_readw(s, 0x2000a), ==, 0xaaaa);
        g_assert_cmphex(qtest_readl(s, 0x2000c), ==, 0xaaaaaaaa);
        qtest_quit(s);
    }
}

/* A count down loop: the branch has one delay slot. */
static void test_bsp_branch(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 3), BSP_A(7, 1, 0), BSP_A(6, 2, 0), BSP_A(7, 2, 0),
        BSP_A(6, 3, 1), BSP_A(7, 3, 0),
        /* SUB r1, r1, r3 */
        BSP_B(5, 2, 1), 0x4000 | 1 << 10 | 1 << 6 | 1 << 3 | 3,
        BSP_B(3, 1, -3), BSP_B(0, 0, 0),
        BSP_A(3, 2, 0), BSP_BREAK,
    };
    QTestState *s = start();

    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x78, 0x8000);
    reg(s, 0x150, 0);
    finish(s);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 3);
    g_assert_cmphex(read_reg(s, 0x148), ==, 22);
    qtest_quit(s);
}

/* dvcntsc.bex steps its block pointer with ADDI 0x80. */
static void test_bsp_addi(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 0), BSP_A(7, 1, 0x88), BSP_B(5, 1, 0x80),
        BSP_A(3, 1, 0), BSP_BREAK,
    };
    QTestState *s = start();

    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x78, 0x8000);
    reg(s, 0x150, 0);
    finish(s);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 0x8880);
    qtest_quit(s);
}

static void bsp_run(QTestState *s, const uint16_t *words, unsigned count,
                    uint16_t rpage, uint16_t pc)
{
    reg(s, 0x150, 1);
    bsp_program(s, words, count);
    reg(s, 0x78, rpage);
    reg(s, 0x140, pc);
    reg(s, 0xe008, 0x1ff);
    reg(s, 0x150, 0);
    finish(s);
}

/*
 * mpeg1dec takes a start code below 0xb0 as a slice, and tests the parity of
 * its macroblock count with ANDI before using the count.
 */
static void test_bsp_compare(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 1), BSP_A(7, 1, 0),
        /* 1 is below 0xb0: the branch skips the LDI. */
        BSP_B(1, 1, 0xb0), BSP_B(3, 3, 2), 0, BSP_A(6, 1, 0x55),
        BSP_A(3, 1, 0),
        BSP_A(6, 2, 0x90), BSP_A(7, 2, 0),
        /* 0x90 is not below 0x10: our approximation, not the chip's. */
        BSP_B(1, 2, 0x10), BSP_B(3, 2, 2), 0, BSP_A(6, 2, 0x55),
        BSP_A(3, 2, 1),
        BSP_A(6, 3, 0x85), BSP_A(7, 3, 1),
        /* 0x85 & 2 is zero, and r3 keeps its value. */
        BSP_B(2, 3, 2), BSP_B(3, 0, 2), 0, BSP_A(6, 3, 0x55),
        BSP_A(3, 3, 2),
        /* The immediate is not sign-extended: 0xc0 is not below 0xb0. */
        BSP_A(6, 4, 0xc0), BSP_A(7, 4, 0),
        BSP_B(1, 4, 0xb0), BSP_B(3, 3, 2), 0, BSP_A(6, 4, 0x55),
        BSP_A(3, 4, 3), BSP_BREAK,
    };
    QTestState *s = start();

    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 1);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8002), ==, 0x90);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8004), ==, 0x185);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8006), ==, 0x55);
    qtest_quit(s);
}

/* Bit 9 is EXT2, condition 6; bit 11 is EXT0, condition 4. */
static void test_bsp_conditions(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 0), BSP_A(7, 1, 2), BSP_TO(15, 1),
        BSP_A(6, 4, 0), BSP_A(7, 4, 0), BSP_A(6, 5, 0), BSP_A(7, 5, 0),
        BSP_B(3, 6, 2), 0, BSP_A(6, 4, 1),
        BSP_B(3, 4, 2), 0, BSP_A(6, 5, 1),
        BSP_STOREH(4, 0), BSP_STOREH(5, 1), BSP_BREAK,
    };
    QTestState *s = start();

    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 0);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8002), ==, 1);
    qtest_quit(s);
}

static void test_bsp_external_reset(void)
{
    QTestState *s = start();

    qtest_set_irq_in(s, PATH, "external-reset", 0, 1);
    reg(s, 0x150, 0);
    qtest_clock_step(s, 1000);
    qtest_set_irq_in(s, PATH, "external-reset", 0, 0);
    g_assert_cmphex(read_reg(s, 0x150), ==, 2);
    qtest_quit(s);
}

static void test_bsp_abs_flags(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 5), BSP_A(7, 1, 0), BSP_A(6, 4, 0), BSP_A(7, 4, 0),
        /* Set Z, then ABS of 5 must clear it. */
        BSP_C(1, 2, 1, 1), BSP_C(10, 3, 0, 1),
        BSP_B(3, 0, 2), 0, BSP_A(6, 4, 1),
        BSP_STOREH(4, 0), BSP_BREAK,
    };
    QTestState *s = start();

    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 1);
    qtest_quit(s);
}

/* After either BSP reset, 32 bits that are not stream come first. */
static void test_bsp_window(void)
{
    const uint16_t words[] = {
        BSP_GET(1, 16), BSP_A(3, 1, 0), BSP_GET(1, 16), BSP_A(3, 1, 1),
        BSP_GET(1, 16), BSP_A(3, 1, 2), BSP_BREAK,
    };
    const uint8_t input[8] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc };

    /* No reset, the CTL_STAT bit 2 pulse, HALT_RESET. */
    for (unsigned reset = 0; reset < 3; reset++) {
        QTestState *s = start();

        qtest_memwrite(s, 0x10000, input, sizeof(input));
        reg(s, 0xe000, 2);
        bsp_program(s, words, G_N_ELEMENTS(words));
        reg(s, 0x78, 0x8000);
        if (reset == 1) {
            reg(s, 0x110, 0x1c4);
            reg(s, 0x110, 0x1c0);
        } else if (reset == 2) {
            reg(s, 0x150, 3);
            reg(s, 0x150, 2);
        }
        g_assert_cmphex(read_reg(s, 0x170), ==, 0);
        reg(s, 0x150, 0);
        descriptor(s, 1, 0, 0xa060, 0x10000, 8, 0, 1, 0x7800);
        run(s, 1, 0, true);
        finish(s);
        g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==,
                        reset ? 0 : 0x1234);
        g_assert_cmphex(qtest_readw(s, BASE + 0x8002), ==,
                        reset ? 0 : 0x5678);
        g_assert_cmphex(qtest_readw(s, BASE + 0x8004), ==,
                        reset ? 0x1234 : 0x9abc);
        qtest_quit(s);
    }
}

/* An instruction the model cannot run holds the BSP, not the machine. */
static void test_bsp_refused(void)
{
    const uint16_t words[] = { 0xc000 | 7 << 10, BSP_BREAK };
    QTestState *s = start();

    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x150, 0);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x140), ==, 0);
    g_assert_cmphex(read_reg(s, 0x160) & BIT(5), ==, 0);
    g_assert_cmphex(read_reg(s, 0x110) & 1, ==, 0);
    reg(s, 0x150, 1);
    reg(s, 0x150, 2);
    g_assert_cmphex(read_reg(s, 0x110) & 1, ==, 1);
    qtest_quit(s);
}

/* Only data and ordinary registers are in reach; the rest changes nothing. */
static void test_bsp_reach(void)
{
    static const uint16_t outside[] = {
        0xe000, 0xf000, 0x4100, 0x5000, 0x2000, 0x1a8,
    };
    const uint16_t words[] = { BSP_A(6, 1, 3), BSP_STOREH(1, 0), BSP_BREAK };
    QTestState *s = start();

    for (unsigned i = 0; i < G_N_ELEMENTS(outside); i++) {
        uint64_t before = read_reg(s, outside[i]);

        bsp_run(s, words, G_N_ELEMENTS(words), outside[i], 0);
        g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
        g_assert_cmphex(read_reg(s, 0x160), ==, BIT(5));
        g_assert_cmphex(read_reg(s, outside[i]), ==, before);
    }
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 3);
    /* A halfword at a register's slot is the register. */
    bsp_run(s, words, G_N_ELEMENTS(words), 0x1f8, 0);
    g_assert_cmphex(read_reg(s, 0x30), ==, 0x8003);
    qtest_quit(s);
}

static void test_bsp_faults(void)
{
    const uint16_t store[] = { BSP_STOREH(1, 0), BSP_BREAK };
    const uint16_t load[] = { BSP_A(0, 1, 0), BSP_BREAK };
    QTestState *s = start();

    bsp_run(s, store, G_N_ELEMENTS(store), 0x8001, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(1));
    bsp_run(s, load, G_N_ELEMENTS(load), 0x8001, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(0));
    /* 0x800 is past the 2 KB of instruction RAM, not its first word. */
    bsp_run(s, store, G_N_ELEMENTS(store), 0x8000, 0x800);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(5));
    g_assert_cmphex(read_reg(s, 0x148), ==, 0x800);
    g_assert_cmphex(read_reg(s, 0x160), ==, BIT(5));
    qtest_quit(s);
}

/*
 * A BSP waiting in a delay slot sets no timer.  A host halt and PC write
 * drop the branch it was about to take.
 */
static void test_bsp_wait(void)
{
    uint16_t words[24] = {
        BSP_SKIP16, BSP_SKIP16, BSP_B(3, 7, 4), BSP_GET(1, 16),
    };
    QTestState *s = start();
    int64_t now;

    words[8] = BSP_BREAK;
    words[16] = BSP_A(6, 2, 7);
    words[17] = BSP_STOREH(2, 0);
    words[18] = BSP_BREAK;
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    now = qtest_clock_step(s, 1000);
    /* A waiting engine leaves no timer of its own a period away. */
    g_assert_cmpint(qtest_clock_step_next(s) - now, >, 1000);
    g_assert_cmphex(read_reg(s, 0x140), ==, 6);

    reg(s, 0x150, 2);
    reg(s, 0x140, 32);
    reg(s, 0x150, 0);
    finish(s);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 7);
    qtest_quit(s);
}

static void test_bsp_alu(void)
{
    static const uint16_t words[] = {
        BSP_A(0, 1, 0x20), BSP_A(0, 2, 0x21),
        BSP_C(0, 3, 1, 2), BSP_STOREH(3, 0),            /* ADD */
        BSP_C(0, 3, 2, 0) | 0x200, BSP_STOREH(3, 1),    /* ADDC */
        BSP_C(1, 3, 2, 1), BSP_STOREH(3, 2),            /* SUB */
        BSP_C(3, 3, 1, 2), BSP_STOREH(3, 3),
        BSP_C(4, 3, 1, 2), BSP_STOREH(3, 4),
        BSP_C(9, 3, 1, 2), BSP_STOREH(3, 5),
        BSP_A(6, 5, 3), BSP_C(5, 3, 1, 5), BSP_STOREH(3, 6),
        BSP_C(6, 3, 1, 0), BSP_STOREH(3, 7),            /* ARSHIFT */
        BSP_C(7, 3, 1, 2), BSP_C(13, 4, 5, 0),          /* MULT, cmp_h */
        BSP_STOREH(3, 8), BSP_STOREH(4, 9),
        BSP_C(10, 3, 0, 1), BSP_STOREH(3, 10),          /* ABS rT */
        BSP_C(11, 3, 0, 2), BSP_STOREH(3, 11),          /* NEG rT */
        BSP_A(1, 6, 0x40), BSP_STOREH(6, 12),           /* LoadBl */
        BSP_A(2, 6, 0x43), BSP_STOREH(6, 13),           /* LoadBh */
        /* CMPI matches r1's low byte, so the LDI is branched over. */
        BSP_B(1, 1, 1), BSP_B(3, 0, 2), 0, BSP_A(6, 6, 0x55),
        BSP_STOREH(6, 14),
        /* JR skips one LDI. */
        BSP_A(6, 7, 80), BSP_B(6, 7, 7), 0, BSP_A(6, 6, 0x66),
        BSP_STOREH(6, 15),
        BSP_A(4, 1, 0x60), BSP_A(5, 2, 0x61),           /* StoreBl, StoreBh */
        /*
         * DV's escape handler, word 0x6c41: r1 = -r1, with a sign in r0.
         * As in every shipped NEG, rD is rT, so this cannot tell them apart.
         */
        BSP_A(6, 0, 1), BSP_A(7, 0, 0), BSP_A(6, 1, 42), BSP_A(7, 1, 0),
        0x6c41, BSP_STOREH(1, 16),
        BSP_BREAK,
    };
    static const uint16_t expected[] = {
        0x0000, 0x8000, 0xfffe, 0x0001, 0xffff, 0xfffe, 0x0008, 0xc000,
        0xffff, 0xc000, 0x7fff, 0x8001, 0x0080, 0xff80, 0xff80, 0xff80,
        0xffd6,
    };
    QTestState *s = start();

    qtest_writew(s, BASE + 0x8040, 0x8001);
    qtest_writew(s, BASE + 0x8042, 0x7fff);
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    for (unsigned i = 0; i < G_N_ELEMENTS(expected); i++) {
        g_assert_cmphex(qtest_readw(s, BASE + 0x8000 + 2 * i), ==,
                        expected[i]);
    }
    g_assert_cmphex(qtest_readb(s, BASE + 0x8060), ==, 0x01);
    g_assert_cmphex(qtest_readb(s, BASE + 0x8061), ==, 0x7f);
    qtest_quit(s);
}

#define BSP_OP(op)        (0xc000 | (op) << 10)
#define BSP_Q             0x200
#define BSP_P             0x100

/* probeBits, ShiftStream and the 0xff stuffing, both ways. */
static void test_bsp_coding(void)
{
    static const uint16_t words[] = {
        BSP_SKIP16, BSP_SKIP16,
        BSP_OP(1) | BSP_Q | 1 << 6 | 7,         /* probeBits r1, 8 */
        BSP_OP(2) | BSP_Q | 7,                  /* ShiftStream 8 */
        BSP_GET(2, 8) | BSP_Q,
        BSP_STOREH(1, 0), BSP_STOREH(2, 1),
        BSP_A(6, 3, 0xff), BSP_A(7, 3, 0xff),
        BSP_PACK(3, 16) | BSP_Q,                /* stuffed */
        BSP_PACK(3, 16),                        /* not */
        BSP_PACK(0, 16),
        /* Four more push those out of the stage, so they are counted. */
        BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_PACK(0, 16),
        BSP_BREAK,
    };
    const uint8_t input[8] = { 0xff, 0x00, 0x12, 0x34 };
    const uint8_t output[8] = { 0xff, 0x00, 0xff, 0x00, 0xff, 0xff };
    QTestState *s = start();

    qtest_memwrite(s, 0x10000, input, sizeof(input));
    reg(s, 0xe000, 2);
    descriptor(s, 1, 0, 0xa060, 0x10000, 8, 0, 1, 0x7800);
    run(s, 1, 0, true);
    finish(s);
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    g_assert_cmphex(qtest_readl(s, BASE + 0x8000), ==, 0x00ff0012);
    g_assert_cmphex(read_reg(s, 0x128), ==, 4);
    descriptor(s, 0, 0, 0x8060, 0x20000, 8, 0, 1, 0x7000);
    run(s, 0, 0, true);
    reg(s, 0x180, 0x301);
    finish(s);
    check_bytes(s, 0x20000, output, sizeof(output));
    qtest_quit(s);
}

/*
 * The shape of cjpeg.bex's ending: align, pad, drop the partial halfword,
 * pad so that FFD9 ends a group of four, then one group of zeros.
 */
static void test_encode_ending(void)
{
    for (unsigned n = 0; n < 16; n++) {
        QTestState *s = start();
        uint16_t words[80] = {
            BSP_A(6, 1, 0), BSP_A(7, 1, 0x5a),
            BSP_A(6, 2, 0xff), BSP_A(7, 2, 0xff),
            BSP_A(6, 3, 4), BSP_A(7, 3, 0),
            BSP_A(6, 4, 0xd9), BSP_A(7, 4, 0xff),
        };
        uint8_t output[64] = { 0 };
        unsigned at = 8, length = 0, count, k;

        for (unsigned i = 0; i < n; i++) {
            words[at++] = BSP_PACK(1, 8);
            output[length++] = 0x5a;
        }
        words[at++] = BSP_ALIGN;
        for (unsigned i = 0; i < 4; i++) {
            words[at++] = BSP_PACK(2, 16) | BSP_Q;
        }
        words[at++] = BSP_TO(15, 3);
        words[at++] = BSP_TO(15, 0);
        words[at++] = BSP_BREAK;
        for (unsigned i = 0; i < 16; i++) {
            output[length++] = i & 1 ? 0 : 0xff;
        }
        /* The last four halfwords are not counted, and bit 2 drops them. */
        length = (length & ~1u) - 8;
        /* The tail, entered so that k halfwords of ones precede FFD9. */
        for (unsigned i = 0; i < 3; i++) {
            words[64 + i] = BSP_PACK(2, 16);
        }
        words[67] = BSP_PACK(4, 16);
        for (unsigned i = 0; i < 4; i++) {
            words[68 + i] = BSP_PACK(0, 16);
        }
        words[72] = BSP_BREAK;

        reg(s, 0xe000, 2);
        reg(s, 0xf000, 0x20003);
        descriptor(s, 1, 0, 0x8060, 0x800000, 0, 0, 3, 0x7000);
        reg(s, 0x1c0, 0x11);
        bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
        count = read_reg(s, 0x128);
        g_assert_cmpuint(count, ==, length / 2);
        k = 3 - count % 4;
        reg(s, 0x150, 2);
        reg(s, 0x140, 128 + 2 * (3 - k));
        reg(s, 0x150, 0);
        finish(s);
        for (unsigned i = 0; i < 2 * k; i++) {
            output[length++] = 0xff;
        }
        output[length++] = 0xff;
        output[length++] = 0xd9;
        /* The size ends at FFD9; the four zero halfwords are not counted. */
        g_assert_cmpuint(length % 8, ==, 0);
        g_assert_cmpuint(read_reg(s, 0x128), ==, length / 2);
        g_assert_cmphex(read_reg(s, 0x110) & 0x100, ==, 0x100);
        reg(s, 0x1c0, 0x200);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 1);
        check_bytes(s, 0x20000, output, length);
        qtest_quit(s);
    }
}

/*
 * load_code_pack's DC difference (p 0) and AC run (p 1) with a ZRL,
 * generic_lookup_pack's left justified code and byte_align's cmp_h padding.
 */
static void test_bsp_encode(void)
{
    static const uint16_t words[] = {
        BSP_A(6, 1, 1), BSP_TO(9, 1),           /* root_tbl_ptr 1 */
        BSP_OP(13) | 0x40,                      /* DC of -3 */
        BSP_A(6, 2, 0), BSP_A(7, 2, 0xfc), BSP_TO(7, 2),  /* mask_h 0xfc00 */
        BSP_A(6, 3, 6), BSP_TO(8, 3),           /* ZRL is 6 bits */
        BSP_A(6, 4, 16), BSP_TO(14, 4),         /* 16 zeros counted */
        BSP_OP(13) | BSP_P | 0x42,              /* AC 1 */
        BSP_OP(13) | BSP_P | 0x44,              /* a zero: counted */
        BSP_A(6, 5, 2), BSP_OP(4) | 5,          /* lookup entry 16 */
        BSP_TO(5, 2), BSP_ALIGN,                /* cmp_h 0xfc00 */
        BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_BREAK,
    };
    /* 011 00, 111111 01 1, 101, then 111111 padding. */
    const uint8_t output[8] = { 0x67, 0xee, 0xfe };
    uint8_t got[8];
    QTestState *s = start();

    reg(s, 0xe000, 2);
    /* DC size 2 at 16 - 1 - 2; AC run 0 size 1 at 16 + 1; lookup at 16. */
    qtest_writel(s, BASE + 0x5000 + 4 * 13, 0x230003);      /* 3 bits 011 */
    qtest_writel(s, BASE + 0x5000 + 4 * 17, 0x220001);      /* 2 bits 01 */
    qtest_writel(s, BASE + 0x5000 + 4 * 16, 0x23a000);      /* 101, left */
    qtest_writew(s, BASE + 0x8040, -3);
    qtest_writew(s, BASE + 0x8042, 1);
    qtest_writew(s, BASE + 0x8044, 0);
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    descriptor(s, 0, 0, 0x8060, 0x20000, 8, 0, 1, 0x7000);
    run(s, 0, 0, true);
    reg(s, 0x180, 0x301);
    finish(s);
    qtest_memread(s, 0x20000, got, sizeof(got));
    g_assert_cmpmem(got, 4, output, 4);
    qtest_quit(s);
}

/*
 * cjpeg.bex ends a chroma block by testing its block counter with ANDI 2 and
 * passing it, still 1 for Cb, to generic_lookup_pack.  JPEG's chrominance AC
 * end of block is 00 (ITU T.81 table K.4); run 0 size 1 is 01.
 */
static void test_bsp_end_of_block(void)
{
    static const uint16_t words[] = {
        BSP_A(6, 1, 18), BSP_A(7, 1, 0), BSP_TO(9, 1), /* chroma AC */
        BSP_A(6, 6, 1), BSP_A(7, 6, 0),         /* Cb */
        BSP_B(2, 6, 2),                         /* ANDI r6, 2 */
        BSP_OP(4) | 6, BSP_OP(4) | 6, BSP_OP(4) | 6, BSP_OP(4) | 6,
        BSP_A(6, 2, 0), BSP_A(7, 2, 0xff), BSP_PACK(2, 8),
        BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_PACK(0, 16), BSP_BREAK,
    };
    const uint8_t output[2] = { 0x00, 0xff };
    QTestState *s = start();

    reg(s, 0xe000, 2);
    qtest_writel(s, BASE + 0x5000 + 4 * 288, 0x220000);
    qtest_writel(s, BASE + 0x5000 + 4 * 289, 0x224000);
    qtest_memset(s, 0x20000, 0xaa, 8);
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    descriptor(s, 0, 0, 0x8060, 0x20000, 8, 0, 1, 0x7000);
    run(s, 0, 0, true);
    reg(s, 0x180, 0x301);
    finish(s);
    check_bytes(s, 0x20000, output, sizeof(output));
    qtest_quit(s);
}

/* Move a stopped VICE to a new machine, which holds its own RAM. */
static QTestState *move_vice(QTestState *s)
{
    g_autofree char *directory = g_strdup("/tmp/vice-bsp-XXXXXX");
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *to = start_options(60000000, true, "-incoming defer");

    g_assert_nonnull(g_mkdtemp(directory));
    socket = g_build_filename(directory, "socket", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
        "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
    sgi_migrate_stopped(s, uri);
    sgi_migrate_resume(to);
    qtest_quit(s);
    g_unlink(socket);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
    return to;
}

/*
 * Decode nodes built from the documented leaf format: bit 15 leaf, 14
 * exception, 13 stop or escape, 12:11 bits consumed less one.
 */
#define LEAF(bits, value)  (0x8000 | ((bits) - 1) << 11 | (value))
#define LEAF_STOP(bits)    (LEAF(bits, 0) | 0x2000)
#define LEAF_ESCAPE(bits)  (LEAF(bits, 0) | 0x6000)
#define LEAF_INVALID(bits) (LEAF(bits, 0) | 0x4000)
#define JPEG_VALUE(run, size) ((size) << 5 | (run))
#define MPEG_VALUE(run, level) ((level) << 5 | (run))

/* Give every index of @node that starts with the @length bits of @code. */
static void table_code(QTestState *s, unsigned node, unsigned code,
                       unsigned length, uint32_t entry)
{
    for (unsigned i = 0; i < 1 << (4 - length); i++) {
        unsigned index = node * 16 + (code << (4 - length)) + i;

        qtest_writel(s, BASE + 0x5000 + 4 * index, entry);
    }
}

/* DMA @count bytes of the stream, a multiple of 8, into the input FIFO. */
static void feed(QTestState *s, const uint8_t *stream, unsigned count)
{
    qtest_memwrite(s, 0x10000, stream, count);
    reg(s, 0xe000, 2);
    descriptor(s, 1, 0, 0xa060, 0x10000, count, 0, 1, 0x7800);
    run(s, 1, 0, true);
    finish(s);
}

#define BSP_LDL(r, value) BSP_A(6, r, (value) & 0xff)
#define BSP_LDH(r, value) BSP_A(7, r, (uint16_t)(value) >> 8)
#define BSP_FROM(rd, alt) \
    (BSP_C(13, rd, (alt) & 7, 0) | ((alt) & 8 ? 0x200 : 0))

static void jpeg_tables(QTestState *s)
{
    table_code(s, 0, 2, 2, LEAF(2, JPEG_VALUE(0, 3)));      /* DC "10" */
    table_code(s, 1, 0, 1, LEAF(1, JPEG_VALUE(1, 2)));      /* AC "0" */
    table_code(s, 1, 2, 2, LEAF(2, JPEG_VALUE(15, 0)));     /* ZRL "10" */
    table_code(s, 1, 6, 3, LEAF(3, 0) | 0x2000);            /* EOB "110" */
    table_code(s, 1, 14, 4, LEAF_INVALID(4));               /* "1110" */
    table_code(s, 1, 15, 4, 2);                             /* to node 2 */
    table_code(s, 2, 0, 1, LEAF(1, JPEG_VALUE(2, 1)));      /* "1111 0" */
}

/* A JPEG block as two calls: DC from node 0, then the AC codes of node 1. */
static const uint16_t jpeg_block[] = {
    BSP_SKIP16, BSP_SKIP16,
    BSP_LDL(1, 0x8100), BSP_LDH(1, 0x8100), BSP_TO(13, 1), BSP_OP(9) | BSP_Q,
    BSP_LDL(2, 1), BSP_LDH(2, 1), BSP_TO(9, 2), BSP_OP(9),
    BSP_GET(4, 5), BSP_STOREH(4, 0),
    BSP_FROM(5, 14), BSP_STOREH(5, 1), BSP_BREAK,
};

/* @raster is the standard's row-major place; the block is column-major. */
static void check_coefficient(QTestState *s, unsigned raster, int value)
{
    unsigned at = (raster & 7) << 3 | raster >> 3;

    g_assert_cmpint((int16_t)qtest_readw(s, BASE + 0x8100 + 2 * at),
                    ==, value);
}

/* DC, AC, ZRL, a two-node code and end of block. */
static void test_bsp_jpeg(void)
{
    /* 10 010 | 0 11 | 10 | 11110 0 | 110, then 10101 to be left over. */
    const uint8_t stream[8] = { 0x93, 0xbc, 0xd5 };
    QTestState *s = start();

    jpeg_tables(s);
    feed(s, stream, sizeof(stream));
    bsp_run(s, jpeg_block, G_N_ELEMENTS(jpeg_block), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    check_coefficient(s, 0, -5);        /* DC */
    check_coefficient(s, 8, 3);         /* zigzag 2 */
    check_coefficient(s, 48, -1);       /* zigzag 21 */
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 0x15);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8002), ==, 21);
    qtest_quit(s);
}

/*
 * The stream ends mid-block: the parse waits, moves to another machine and
 * finishes when the rest arrives.
 */
static void test_bsp_parse_resume(void)
{
    static const unsigned zigzag_even[] = { 8, 9, 3, 17, 32, 18, 4, 12 };
    uint8_t stream[16] = { 0 };
    unsigned bit = 0;
    QTestState *s = start();

    /* DC "10 010", 31 times "0 11", end of block "110". */
    for (const char *c = "10010"; *c; c++, bit++) {
        stream[bit / 8] |= (*c == '1') << (7 - bit % 8);
    }
    for (unsigned i = 0; i < 31 * 3 + 3; i++, bit++) {
        const char *code = i < 31 * 3 ? "011" : "110";

        stream[bit / 8] |= (code[i % 3] == '1') << (7 - bit % 8);
    }
    jpeg_tables(s);
    feed(s, stream, 8);
    bsp_run(s, jpeg_block, G_N_ELEMENTS(jpeg_block), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, 0);
    check_coefficient(s, 8, 3);
    /* Zigzag 62, raster 62, is in the second half. */
    check_coefficient(s, 62, 0);

    s = move_vice(s);
    feed(s, stream + 8, 8);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    check_coefficient(s, 0, -5);
    for (unsigned i = 0; i < G_N_ELEMENTS(zigzag_even); i++) {
        check_coefficient(s, zigzag_even[i], 3);
    }
    check_coefficient(s, 62, 3);
    g_assert_cmphex(qtest_readw(s, BASE + 0x8002), ==, 62);
    qtest_quit(s);
}

/*
 * A non-intra MPEG block: acc_run starts at -1, the escape handler at 0x10
 * stores a coefficient itself and RESUMEs, and a stop leaf ends the block.
 */
static void run_mpeg(QTestState *s, const uint8_t *stream, int acc_run)
{
    const uint16_t words[48] = {
        [0] = BSP_B(3, 7, 23),
        [6] = BSP_BREAK,                                    /* 0x00c */
        [8] = BSP_GET(2, 6), BSP_GET(3, 8),                 /* 0x010 */
        BSP_FROM(4, 14), BSP_C(0, 4, 4, 2), BSP_B(5, 4, 1), BSP_TO(14, 4),
        BSP_C(8, 5, 4, 0), BSP_C(0, 5, 5, 5), BSP_FROM(6, 13),
        BSP_C(0, 6, 6, 5), BSP_C(15, 0, 3, 6), BSP_B(7, 0, 0),
        [24] = BSP_SKIP16, BSP_SKIP16,
        BSP_A(6, 1, acc_run), BSP_A(7, 1, acc_run >> 8), BSP_TO(14, 1),
        BSP_LDL(2, 3), BSP_LDH(2, 3), BSP_TO(9, 2), BSP_LDL(3, 0x8100),
        BSP_LDH(3, 0x8100), BSP_TO(13, 3),
        BSP_OP(6) | BSP_Q, BSP_FROM(7, 14), BSP_STOREH(7, 0), BSP_BREAK,
    };

    table_code(s, 3, 2, 2, LEAF(2, MPEG_VALUE(0, 1)));      /* "10" */
    table_code(s, 3, 3, 2, LEAF(2, MPEG_VALUE(2, 3)));      /* "11" */
    table_code(s, 3, 1, 2, LEAF_STOP(2));                   /* "01" */
    table_code(s, 3, 1, 3, LEAF(3, MPEG_VALUE(0, 40)));     /* "001" */
    table_code(s, 3, 1, 4, LEAF_ESCAPE(4));                 /* "0001" */
    table_code(s, 3, 0, 4, LEAF_INVALID(4));                /* "0000" */
    feed(s, stream, 8);
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
}

static void test_bsp_mpeg(void)
{
    /* 10 0 | 11 1 | 0001 000100 00001001 | 01 */
    const uint8_t stream[8] = { 0x9c, 0x44, 0x09, 0x40 };
    /* An invalid code takes the entry at 0x00c. */
    const uint8_t invalid[8] = { 0 };
    /* 001 0 | 01: level 40 needs the leaf's bit 10. */
    const uint8_t large[8] = { 0x24 };
    /* 11 0 from position 62 would write past the block. */
    const uint8_t past[8] = { 0xc0 };
    QTestState *s = start();

    run_mpeg(s, stream, -1);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    check_coefficient(s, 0, 3);
    check_coefficient(s, 16, -7);       /* zigzag 3 */
    check_coefficient(s, 17, 9);        /* zigzag 8, stored by the handler */
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 8);
    qtest_quit(s);

    s = start();
    run_mpeg(s, large, -1);
    check_coefficient(s, 0, 81);
    qtest_quit(s);

    s = start();
    run_mpeg(s, invalid, -1);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(6) | BIT(2));
    qtest_quit(s);

    s = start();
    run_mpeg(s, past, 62);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    for (unsigned i = 0; i < 64; i++) {
        check_coefficient(s, i, 0);
    }
    g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 62);
    qtest_quit(s);
}

/* generic_leaf_parse, XLATE under both scans and an aligned code_search. */
static void test_bsp_lookups(void)
{
    static const uint16_t words[] = {
        BSP_LDL(1, 4), BSP_LDH(1, 4), BSP_TO(9, 1), BSP_OP(8),
        BSP_FROM(2, 10), BSP_STOREH(2, 0),                  /* tbl_res */
        BSP_LDL(3, 2), BSP_LDH(3, 2), BSP_C(8, 4, 3, 0), BSP_STOREH(4, 1),
        BSP_LDL(5, 0xffd9), BSP_LDH(5, 0xffd9),
        BSP_TO(5, 5),                   /* cmp_h */
        BSP_LDL(5, 0xffff), BSP_LDH(5, 0xffff),
        BSP_TO(7, 5),                   /* mask_h */
        BSP_OP(10) | BSP_Q,
        BSP_GET(6, 16), BSP_STOREH(6, 2),
        BSP_GET(6, 16), BSP_STOREH(6, 3), BSP_BREAK,
    };
    const uint8_t stream[16] = { 0x7f, 0xaa, 0xbb, 0xff, 0xd9, 0x12, 0x34 };
    static const uint16_t block_index[2] = { 1, 2 };

    for (unsigned alternate = 0; alternate < 2; alternate++) {
        QTestState *s = start();

        /* A one-bit code whose value is -2. */
        table_code(s, 4, 0, 1, LEAF(1, 0x7fe));
        reg(s, 0x110, 0x1c4 | alternate << 1);
        feed(s, stream, sizeof(stream));
        bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
        g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
        g_assert_cmphex(qtest_readw(s, BASE + 0x8000), ==, 0xfffe);
        g_assert_cmphex(qtest_readw(s, BASE + 0x8002), ==,
                        block_index[alternate]);
        g_assert_cmphex(qtest_readw(s, BASE + 0x8004), ==, 0xffd9);
        g_assert_cmphex(qtest_readw(s, BASE + 0x8006), ==, 0x1234);
        qtest_quit(s);
    }
}

/* The first scan positions under XLATE, as column-major block indexes. */
static void test_bsp_scan(void)
{
    static const uint16_t expected[2][10] = {
        { 0, 8, 1, 2, 9, 16, 24, 17, 10, 3 },
        { 0, 1, 2, 3, 8, 9, 16, 17, 10, 11 },
    };

    for (unsigned alternate = 0; alternate < 2; alternate++) {
        uint16_t words[41];
        QTestState *s = start();

        for (unsigned i = 0; i < 10; i++) {
            words[4 * i] = BSP_LDL(3, i);
            words[4 * i + 1] = BSP_LDH(3, i);
            words[4 * i + 2] = BSP_C(8, 4, 3, 0);
            words[4 * i + 3] = BSP_STOREH(4, i);
        }
        words[40] = BSP_BREAK;
        reg(s, 0x110, 0x1c4 | alternate << 1);
        bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
        for (unsigned i = 0; i < 10; i++) {
            g_assert_cmpuint(qtest_readw(s, BASE + 0x8000 + 2 * i), ==,
                             expected[alternate][i]);
        }
        qtest_quit(s);
    }
}

/* An ALU, load and COPYFROM result read by the next instruction. */
static void test_bsp_early_reads(void)
{
    const uint16_t words[] = {
        BSP_LDL(1, 5), BSP_LDH(1, 0), BSP_C(0, 2, 1, 1), BSP_STOREH(2, 0),
        BSP_A(0, 3, 8), BSP_C(0, 4, 3, 3), BSP_STOREH(4, 1),
        BSP_TO(5, 1), BSP_FROM(5, 5), BSP_C(0, 6, 5, 5), BSP_STOREH(6, 2),
        BSP_BREAK,
    };
    QTestState *s = start();

    qtest_writew(s, BASE + 0x8010, 7);
    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x158), ==, BIT(2));
    g_assert_cmpuint(qtest_readw(s, BASE + 0x8000), ==, 10);
    g_assert_cmpuint(qtest_readw(s, BASE + 0x8002), ==, 14);
    g_assert_cmpuint(qtest_readw(s, BASE + 0x8004), ==, 10);
    qtest_quit(s);
}

/* COPYTO status_cntl drops the pipeline as a host store to 0x110 does. */
static void test_bsp_copyto(void)
{
    const uint16_t words[] = {
        BSP_PACK(1, 4), BSP_TO(15, 0), BSP_BREAK,
    };
    QTestState *s = start();

    bsp_run(s, words, G_N_ELEMENTS(words), 0x8000, 0);
    g_assert_cmphex(read_reg(s, 0x178), ==, 0);
    qtest_quit(s);
}

/* One transfer of 65536 bytes, into a FIFO nothing drains. */
static void test_long_descriptor(void)
{
    QTestState *s = start();

    reg(s, 0xe000, 2);
    descriptor(s, 1, 0, 0xa060, 0x10000, 0x8000, 0, 2, 0x7800);
    run(s, 1, 0, true);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x1e8), ==, 0xffc0);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0);
    qtest_quit(s);
}

/*
 * The CPU unmaps the buffer as soon as it sees the BSP's interrupt: the
 * output the program started just before must already be there.
 */
static void test_interrupt_after_dma(void)
{
    static const uint16_t words[] = {
        BSP_A(6, 1, 0x11), BSP_A(7, 1, 0), BSP_A(6, 7, 0x80),
        BSP_A(7, 7, 0x01), BSP_C(15, 0, 1, 7), BSP_BREAK,
    };
    QTestState *s = start();

    qtest_irq_intercept_out_named(s, PATH, "sysbus-irq");
    for (unsigned i = 0; i < 64; i++) {
        qtest_writeq(s, BASE + 0x8000 + 8 * i, 0x123456789abcdef0ULL);
    }
    descriptor(s, 0, 0, 0x8000, 0x800000, 512, 0, 1, 0x8000);
    reg(s, 0xf000, 0x10003);
    reg(s, 0xe010, 0x20);
    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x150, 0);
    for (unsigned i = 0; i < 1000 && !qtest_get_irq(s, 0); i++) {
        qtest_clock_step(s, 20);
    }
    g_assert_true(qtest_get_irq(s, 0));
    reg(s, 0xf000, 0);
    qtest_clock_step(s, 20000);
    g_assert_cmphex(qtest_readq(s, 0x10000 + 504), ==, 0x123456789abcdef0ULL);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0x20);
    qtest_quit(s);
}

/*
 * Save with the BSP waiting in a delay slot and bytes in its output FIFO,
 * and with bytes in its input FIFO before it starts.
 */
static void test_bsp_migration(void)
{
    const uint16_t words[] = {
        BSP_A(6, 1, 0x34), BSP_A(7, 1, 0x12), BSP_PACK(1, 16),
        BSP_B(3, 7, 2), BSP_GET(2, 16), 0,
        BSP_STOREH(2, 0), BSP_PACK(0, 16), BSP_PACK(0, 16),
        BSP_PACK(0, 16), BSP_BREAK,
    };
    const uint8_t input[8] = { 0xab, 0xcd };
    const uint8_t output[8] = { 0x12, 0x34 };

    for (unsigned loaded = 0; loaded < 2; loaded++) {
        g_autofree char *directory = g_strdup("/tmp/vice-bsp-XXXXXX");
        g_autofree char *socket = NULL;
        g_autofree char *uri = NULL;
        QTestState *s = start(), *to;

        g_assert_nonnull(g_mkdtemp(directory));
        socket = g_build_filename(directory, "socket", NULL);
        uri = g_strdup_printf("unix:%s", socket);
        to = start_options(60000000, true, "-incoming defer");
        qtest_memwrite(s, 0x10000, input, sizeof(input));
        reg(s, 0xe000, 2);
        bsp_program(s, words, G_N_ELEMENTS(words));
        reg(s, 0x78, 0x8000);
        if (loaded) {
            descriptor(s, 1, 0, 0xa060, 0x10000, 8, 0, 1, 0x7800);
            run(s, 1, 0, true);
        } else {
            reg(s, 0x150, 0);
        }
        finish(s);
        qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
            "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
        qtest_qmp_assert_success(s, "{'execute':'stop'}");
        sgi_migrate_stopped(s, uri);
        sgi_migrate_resume(to);
        /* RAM is not the device's: the destination holds its own copy. */
        qtest_memwrite(to, 0x10000, input, sizeof(input));
        if (loaded) {
            reg(to, 0x150, 0);
        } else {
            descriptor(to, 1, 0, 0xa060, 0x10000, 8, 0, 1, 0x7800);
            run(to, 1, 0, true);
        }
        finish(to);
        g_assert_cmphex(qtest_readw(to, BASE + 0x8000), ==, 0xabcd);
        g_assert_cmphex(read_reg(to, 0x158), ==, BIT(2));
        g_assert_cmphex(read_reg(to, 0x148), ==, 20);
        descriptor(to, 0, 0, 0x8060, 0x20000, 8, 0, 1, 0x7000);
        run(to, 0, 0, true);
        reg(to, 0x180, 0x301);
        finish(to);
        check_bytes(to, 0x20000, output, sizeof(output));
        qtest_quit(s);
        qtest_quit(to);
        g_unlink(socket);
        g_assert_cmpint(g_rmdir(directory), ==, 0);
    }
}

/* A transfer may have moved more than 65535 bytes when it is saved. */
static void test_long_fifo_migration(void)
{
    /* getBits forever. */
    const uint16_t words[] = { BSP_GET(0, 16), BSP_B(3, 7, 0xfe), 0 };
    QTestState *s = start();

    reg(s, 0xe000, 2);
    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x150, 0);
    descriptor(s, 1, 0, 0xa060, 0x10000, 0x4000, 0x4000, 8, 0x7800);
    run(s, 1, 0, true);
    qtest_clock_step(s, 1800000);
    /* 32-bit words taken: past 65535 bytes, short of the whole. */
    g_assert_cmpuint(read_reg(s, 0x120), >, 0x4000);
    g_assert_cmphex(read_reg(s, 0x1c8) & 4, ==, 4);
    s = move_vice(s);
    qtest_clock_step(s, 10000000);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 1);
    qtest_quit(s);
}

/* A zero width and stride are 65536 on a FIFO transfer. */
static void test_fifo_zero_width(void)
{
    const uint16_t words[] = { BSP_GET(0, 16), BSP_B(3, 7, 0xfe), 0 };
    QTestState *s = start();

    reg(s, 0xe000, 2);
    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x150, 0);
    descriptor(s, 1, 0, 0xa060, 0x10000, 0, 0, 3, 0x7800);
    run(s, 1, 0, true);
    qtest_clock_step(s, 1800000);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 4);
    /* Saved in the second or third line, with 32-bit words counted. */
    g_assert_cmpuint(read_reg(s, 0x120), >, 0x4000);
    s = move_vice(s);
    qtest_clock_step(s, 20000000);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 1);
    g_assert_cmphex(read_reg(s, 0x120), ==, 0xc000);
    qtest_quit(s);
}

/* dfjpeg.mex names the input FIFO by address, with location bits zero. */
static void test_fifo_by_address(void)
{
    const uint16_t words[] = { BSP_GET(0, 16), BSP_B(3, 7, 0xfe), 0 };
    QTestState *s = start();

    reg(s, 0xe000, 2);
    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x150, 0);
    descriptor(s, 1, 0, 0xa000, 0x10000, 0x2de0, 0, 1, 0x7800);
    run(s, 1, 0, true);
    qtest_clock_step(s, 20000000);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 1);
    g_assert_cmphex(read_reg(s, 0x120), ==, 0x2de0 / 4);
    qtest_quit(s);
}

/* The DV converter loads two lines of 0xf1e0 bytes with that stride. */
static void test_fifo_long_stride(void)
{
    const uint16_t words[] = { BSP_GET(0, 16), BSP_B(3, 7, 0xfe), 0 };
    QTestState *s = start();

    reg(s, 0xe000, 2);
    bsp_program(s, words, G_N_ELEMENTS(words));
    reg(s, 0x150, 0);
    descriptor(s, 1, 0, 0xa060, 0x10000, 0xf1e0, 0xf1e0, 2, 0x7800);
    run(s, 1, 0, true);
    qtest_clock_step(s, 20000000);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 1);
    g_assert_cmphex(read_reg(s, 0x120), ==, 2 * 0xf1e0 / 4);
    qtest_quit(s);
}

static void test_stop_status(void)
{
    QTestState *s = start();

    /* An idle channel, then one stalled on a page beyond RAM. */
    reg(s, 0xf000, 0x40000003);
    reg(s, 0x180, 4);
    g_assert_cmphex(read_reg(s, 0x188) & 0xf07, ==, 0x101);
    descriptor(s, 1, 0, 0xa000, 0x800000, 8, 0, 1, 0x8000);
    reg(s, 0x1c0, 0x11);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 4);
    reg(s, 0x1c0, 4);
    g_assert_cmphex(read_reg(s, 0x1c8) & 0xf07, ==, 0x101);
    qtest_quit(s);
}

/* Bit 0 is clear only while a started transfer runs. */
static void test_dma_done(void)
{
    QTestState *s = start();

    g_assert_cmphex(read_reg(s, 0x188), ==, 0x11);
    g_assert_cmphex(read_reg(s, 0x1c8), ==, 0x11);
    reg(s, 0xf000, 0x40000003);
    descriptor(s, 1, 0, 0xa000, 0x800000, 8, 0, 1, 0x8000);
    reg(s, 0x1c0, 0x11);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x1c8) & 7, ==, 4);
    reg(s, 0x1c0, 4);
    g_assert_cmphex(read_reg(s, 0x1c8) & 0xf07, ==, 0x101);
    reg(s, 0x1c0, 8);
    reg(s, 0x1c0, 0);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x1c8), ==, 0x11);
    qtest_quit(s);
}

static void test_held_descriptors(void)
{
    static const struct {
        uint16_t flags, width, stride, lines, local;
        uint32_t system;
    } cases[] = {
        { 0xa004, 8, 0, 1, 0x8000, 0x800000 },
        { 0xa080, 16, 0, 1, 0x8000, 0x800000 },    /* field mode */
        { 0xa400, 8, 0, 1, 0x8000, 0x800000 },
        { 0xa800, 8, 0, 1, 0x8000, 0x800000 },
        { 0x9000, 8, 0, 1, 0x8000, 0x800000 },
        { 0xb000, 7, 0, 1, 0x8000, 0x800000 },
        { 0xa000, 0, 0, 1, 0x8000, 0x800000 },
        { 0xa000, 8, 0, 0, 0x8000, 0x800000 },
        { 0xa000, 8, 0, 1, 0x8001, 0x800000 },
        { 0xa000, 8, 0, 1, 0x1000, 0x800000 },
        { 0xa000, 8, 0, 1, 0xf000, 0x800000 },
        { 0xa000, 8, 0, 1, 0x9800, 0x800000 },
        { 0xa000, 4, 0, 1, 0x2000, 0x800000 },
        { 0xa000, 8, 0, 1, 0x2000, 0x800004 },
        { 0xa000, 3, 0, 1, 0x4000, 0x800000 },
        { 0xa000, 6, 0, 1, 0x5000, 0x800000 },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *s = start();

        descriptor(s, 0, 0, cases[i].flags, cases[i].system,
                   cases[i].width, cases[i].stride, cases[i].lines,
                   cases[i].local);
        run(s, 0, 0, false);
        finish(s);
        assert_stalled(s);
        g_assert_cmphex(read_reg(s, 0x8000), ==, 0);
        qtest_quit(s);
    }
}

/* Save @from, stopped, to a file in a new directory. */
static char *save_state(QTestState *from)
{
    char *directory = g_strdup("/tmp/vice-state-XXXXXX");
    g_autofree char *uri = NULL;
    char *path;

    g_assert_nonnull(g_mkdtemp(directory));
    path = g_build_filename(directory, "state", NULL);
    uri = g_strdup_printf("file:%s", path);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    sgi_migrate_stopped(from, uri);
    g_free(directory);
    return path;
}

static void load_state(const char *path, const char *status)
{
    QTestState *to = start_options(60000000, true, "-incoming defer");
    g_autofree char *uri = g_strdup_printf("file:%s", path);

    qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
        "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
    sgi_wait_migration(to, status);
    qtest_quit(to);
}

static void remove_state(char *path)
{
    g_autofree char *directory = g_path_get_dirname(path);

    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
    g_free(path);
}

/* A guest can stall a channel on a descriptor with no width, and snapshot. */
static void test_stalled_snapshot(void)
{
    QTestState *s = start();
    char *path;

    reg(s, 0x180, 0x13);
    finish(s);
    path = save_state(s);
    load_state(path, "completed");
    remove_state(path);
    qtest_quit(s);
}

/*
 * States the model cannot reach are refused.  The offsets are those of the
 * channel and device fields after channel 0's descriptors.
 */
static void test_bad_snapshot(void)
{
    static const uint8_t mark[16] = {
        0x5a, 0x17, 0x2b, 0xad, 0x12, 0x34, 0x56, 0x78,
        0x9a, 0xbc, 0xde, 0xf0, 0x13, 0x57, 0x24, 0x68,
    };
    static const struct {
        const char *name;
        struct { int at; uint8_t value; } set[10];
    } cases[] = {
        { "next channel", { { 260, 2 } } },
        { "loaded without a width", { { 112, 1 } } },
        /* A byte-bank read part way through a beat. */
        { "partial byte beat",
          { { -4, 0x03 }, { -3, 0x14 }, { 64, 0x20 }, { 71, 8 }, { 75, 1 },
            { 97, 8 }, { 98, 7 }, { 102, 0x80 }, { 112, 1 } } },
    };
    QTestState *s = start();
    g_autofree char *clean = NULL;
    gsize length, base = 0;
    char *path;

    for (unsigned i = 0; i < 8; i++) {
        reg(s, 0x1040 + i * 8, lduw_be_p(mark + i * 2));
    }
    path = save_state(s);
    g_assert_true(g_file_get_contents(path, &clean, &length, NULL));
    for (gsize at = 16; at + sizeof(mark) < length; at++) {
        if (!memcmp(clean + at, mark, sizeof(mark))) {
            base = at - 16;
        }
    }
    g_assert_cmpuint(base, >, 0);
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *bad = g_memdup2(clean, length);

        g_test_message("%s", cases[i].name);
        for (unsigned j = 0; j < G_N_ELEMENTS(cases[i].set); j++) {
            if (cases[i].set[j].at) {
                bad[base + cases[i].set[j].at] = cases[i].set[j].value;
            }
        }
        g_assert_true(g_file_set_contents(path, bad, length, NULL));
        load_state(path, "failed");
    }
    remove_state(path);
    qtest_quit(s);
}

/* A load the MSP cannot issue must not arrive by snapshot: SWV rotates. */
static void test_bad_vector_stage(void)
{
    /* LQV v1, 0(r1), then the stage's operand a. */
    static const uint8_t mark[8] = {
        0xc8, 0x21, 0x20, 0x00, 0x00, 0x00, 0x81, 0x00,
    };
    bool found = false;

    for (unsigned steps = 1; steps <= 16 && !found; steps++) {
        QTestState *s = start();
        g_autofree char *clean = NULL;
        gsize length;
        char *path;

        reg(s, 0x2000, 0x3401810000000000ULL);    /* ori r1, 0x8100; nop */
        reg(s, 0x2008, 0xc82120000000000dULL);    /* lqv; break */
        reg(s, 0x100, 7);
        qtest_clock_step(s, 300);
        reg(s, 0x50, 0x2000);
        reg(s, 0x40, 3);
        qtest_clock_step(s, steps * 16);
        path = save_state(s);
        g_assert_true(g_file_get_contents(path, &clean, &length, NULL));
        for (gsize at = 0; at + sizeof(mark) < length; at++) {
            if (!memcmp(clean + at, mark, sizeof(mark))) {
                /* Type 14 loads do not exist; element 15 runs past v1. */
                clean[at + 2] = 0x77;
                clean[at + 3] = 0x80;
                found = true;
            }
        }
        if (found) {
            g_assert_true(g_file_set_contents(path, clean, length, NULL));
            load_state(path, "failed");
        }
        remove_state(path);
        qtest_quit(s);
    }
    g_assert_true(found);
}

/*
 * Save before fetch, with a staged beat, after commit and while reset is
 * held.
 */
static void test_migration(void)
{
    for (unsigned phase = 0; phase < 8; phase++) {
        g_autofree char *directory = g_strdup("/tmp/vice-migration-XXXXXX");
        g_autofree char *socket = NULL;
        g_autofree char *uri = NULL;
        QTestState *from, *to;

        g_assert_nonnull(g_mkdtemp(directory));
        socket = g_build_filename(directory, "socket", NULL);
        uri = g_strdup_printf("unix:%s", socket);
        from = start();
        to = start_options(60000000, true, "-incoming defer");
        reg(from, 0x190, 0x3ab7);
        reg(from, 0xf3f8, 0x12340003);
        if (phase == 5 || phase == 6) {
            reg(from, 0xe000, 2);
            reg(from, 0x8000, 0x0123456789abcdefULL);
            reg(from, 0x8008, 0x2468ace013579bdfULL);
            reg(from, 0x8010, 0x1122334455667788ULL);
            descriptor(from, 0, 0, 0x8000, 0x10000, 24, 0, 1, 0x8000);
            run(from, 0, 0, true);
            qtest_clock_step(from, phase == 5 ? 17 : 34);
        } else {
            descriptor(from, 0, 0, 0xb000, 0, 24, 0, 1, 0x8000);
            run(from, 0, 0, false);
        }
        if (phase == 7) {
            finish(from);
            reg(from, 0xe010, 1);
        } else if (phase < 3) {
            if (phase) {
                qtest_clock_step(from, phase == 1 ? 17 : 34);
            }
        } else if (phase < 5) {
            reg(from, 0x180, 8);
            qtest_clock_step(from, 125);
            if (phase == 4) {
                qtest_set_irq_in(from, PATH, "external-reset", 0, 1);
                qtest_clock_step(from, 125);
            }
        }
        qtest_irq_intercept_out_named(to, PATH, "sysbus-irq");
        qtest_qmp_assert_success(from, "{'execute':'stop'}");
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        sgi_migrate_stopped(from, uri);
        sgi_wait_migration(to, "completed");
        /* The external reset held in phase 4 empties the buffer. */
        g_assert_cmphex(read_reg(to, 0xf3f8), ==,
                        phase == 4 ? 0 : 0x12340003);
        g_assert_cmphex(read_reg(to, 0x188), ==, read_reg(from, 0x188));
        g_assert_cmphex(read_reg(to, 0x1a8), ==, read_reg(from, 0x1a8));
        g_assert_cmphex(read_reg(to, 0x8000), ==, read_reg(from, 0x8000));
        g_assert_cmphex(read_reg(to, 0x108), ==, read_reg(from, 0x108));
        g_assert_cmphex(read_reg(to, 0x160), ==, read_reg(from, 0x160));
        qtest_clock_timers(to, true);
        if (phase < 3) {
            finish(to);
            g_assert_cmphex(read_reg(to, 0x8000), ==, 0x3ab73ab73ab73ab7ULL);
            g_assert_cmphex(read_reg(to, 0x8010), ==, 0x3ab73ab73ab73ab7ULL);
            g_assert_cmphex(read_reg(to, 0x188), ==, 0x219);
            reg(to, 0xe008, 1);
            finish(to);
            g_assert_cmphex(read_reg(to, 0x160), ==, 0);
        } else if (phase == 3) {
            /* The restored reset releases on the next write. */
            reg(to, 0x180, 0);
            g_assert_cmphex(read_reg(to, 0x180), ==, 0x10);
            g_assert_cmphex(read_reg(to, 0x8000), ==, 0);
        } else if (phase == 4) {
            qtest_clock_step(to, 141);
            qtest_set_irq_in(to, PATH, "external-reset", 0, 0);
            g_assert_cmpint(memtx_store(to, BASE + 0x180, 0x11, 8),
                           ==, MEMTX_OK);
            qtest_clock_step(to, 1);
            qtest_set_irq_in(to, PATH, "external-reset", 0, 0);
            g_assert_cmphex(read_reg(to, 0x8000), ==, 0);
        }
        if (phase == 5 || phase == 6) {
            reg(to, 0x8000, 0xffffffffffffffffULL);
            if (phase == 6) {
                qtest_writeq(to, 0x10000, 0xdeadbeef09876543ULL);
            }
            finish(to);
            g_assert_cmphex(qtest_readq(to, 0x10000), ==,
                phase == 5 ? 0x0123456789abcdefULL : 0xdeadbeef09876543ULL);
            g_assert_cmphex(qtest_readq(to, 0x10008), ==,
                            0x2468ace013579bdfULL);
            g_assert_cmphex(qtest_readq(to, 0x10010), ==,
                            0x1122334455667788ULL);
            g_assert_cmphex(read_reg(to, 0x188), ==, 0x211);
        }
        if (phase == 7) {
            g_assert_true(qtest_get_irq(to, 0));
            g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 1);
            reg(to, 0xe008, 1);
            finish(to);
            g_assert_false(qtest_get_irq(to, 0));
            g_assert_cmpuint(qtest_get_irq_raise_count(to, 0), ==, 1);
        }
        qtest_quit(from);
        qtest_quit(to);
        g_unlink(socket);
        g_rmdir(directory);
    }
}


static void test_local_dma(void)
{
    QTestState *s = start();
    const unsigned local[] = { 0x2000, 0x4000, 0x5000 };
    const uint8_t bytes[] = { 0x91, 0xab, 0x37, 0xcd, 0x28, 0x76, 0xf0, 0x42,
                              0x19, 0x8e, 0x4c, 0x62, 0xde, 0x35, 0xa9, 0x07 };
    uint8_t masked[16];

    memcpy(masked, bytes, sizeof(masked));
    for (unsigned i = 0; i < 16; i += 4) {
        masked[i] = 0;
        masked[i + 1] &= 0x3f;
    }
    reg(s, 0xe000, 2);
    qtest_memwrite(s, 0x10000, bytes, sizeof(bytes));
    for (unsigned i = 0; i < G_N_ELEMENTS(local); i++) {
        descriptor(s, 0, 0, 0xa000, 0x10000, 16, 0, 1, local[i]);
        run(s, 0, 0, true);
        finish(s);
        check_bytes(s, BASE + local[i], i == 2 ? masked : bytes, 16);
        descriptor(s, 1, 0, 0x8000, 0x20000 + i * 16, 16, 0, 1, local[i]);
        run(s, 1, 0, true);
        finish(s);
        check_bytes(s, 0x20000 + i * 16, i == 2 ? masked : bytes, 16);
    }
    qtest_quit(s);
}

static void test_permission_changes(void)
{
    const uint8_t data[] = { 0xc7, 0xa3, 0x59, 0x21, 0x64, 0x18, 0xdb, 0xfe };
    const uint8_t zeros[8] = { 0 };

    for (unsigned write = 0; write < 2; write++) {
        QTestState *s = start();

        reg(s, 0xe000, 2);
        qtest_memwrite(s, write ? BASE + 0x8000 : 0x10000, data, 8);
        descriptor(s, 0, 0, write ? 0x8000 : 0xa000, 0x10000,
                   16, 0, 1, 0x8000);
        run(s, 0, 0, true);
        qtest_clock_step(s, 17);
        reg(s, 0xe000, 0);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x188) & 0xf03, ==, 0x702);
        g_assert_cmphex(read_reg(s, 0x1a8), ==, write ? 16 : 8);
        check_bytes(s, write ? 0x10000 : BASE + 0x8000,
                    write ? zeros : data, 8);
        qtest_quit(s);
    }
}

static void test_completion_enable(void)
{
    QTestState *s = start();

    reg(s, 0x190, 0x1234);
    descriptor(s, 0, 0, 0xb000, 0, 8, 0, 1, 0x8000);
    run(s, 0, 0, false);
    qtest_clock_step(s, 17);
    reg(s, 0x180, 0x10); /* GO zero preserves work, IE zero masks this event. */
    finish(s);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x219);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0);
    run(s, 0, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x160), ==, 1);
    qtest_quit(s);
}

/* Padding stores must not become control commands or publish reserved bits. */
static void test_padding(void)
{
    QTestState *s = start();

    reg(s, 0xe000, 0xdeadbeef00000002ULL);
    g_assert_cmphex(read_reg(s, 0xe000), ==, 2);
    g_assert_cmpint(memtx_store(s, BASE + 0xe000, 0xcafebabe, 4), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0xe000), ==, 2);
    reg(s, 0x180, 0xa5a5a5a500000010ULL);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x10);
    qtest_quit(s);
}

/* A released channel must take a later GO. */
static void test_reset_restart(void)
{
    QTestState *s = start();

    descriptor(s, 0, 0, 0xb000, 0, 8, 0, 1, 0x8000);
    reg(s, 0x190, 0x1234);
    reg(s, 0x180, 8);
    qtest_clock_step(s, 266);
    g_assert_cmpint(memtx_store(s, BASE + 0x180, 0, 8), ==, MEMTX_OK);
    qtest_clock_step(s, 1);
    reg(s, 0x180, 0);
    qtest_clock_timers(s, true);
    run(s, 0, 0, false);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x219);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0x1234123412341234ULL);
    qtest_quit(s);
}


static void test_ram_views(void)
{
    if (!qtest_has_device("sgi-dma-word-test")) {
        g_test_skip("Existing alias/MMIO fixture is absent from this build");
        return;
    }
    const uint32_t system[] = { 0x40002900, 0x4000497c, 0x4000897c,
                                0x01fffffc };
    const uint8_t bytes[] = { 0x21, 0x43, 0x65, 0x87, 0xa9, 0xcb, 0xed, 0x0f };

    for (unsigned i = 0; i < G_N_ELEMENTS(system); i++) {
        QTestState *s = start_options(60000000, true,
                                      "-device sgi-dma-word-test,id=views");

        qtest_memwrite(s, BASE + 0x8000, bytes, 8);
        reg(s, 0xe000, 2);
        descriptor(s, 0, 0, 0x8000, system[i], 8, 0, 1, 0x8000);
        run(s, 0, 0, true);
        finish(s);
        assert_stalled(s);
        g_assert_cmphex(read_reg(s, 0x1a8), ==,
                        i == 1 ? 6 : i == 3 ? 4 : 8);
        if (i == 1) {
            g_assert_cmphex(qtest_readw(s, 0x5000097c), ==, 0x2143);
            g_assert_cmphex(qtest_readw(s, 0x5000097e), ==, 0);
        }
        if (i == 2) {
            g_assert_cmphex(qtest_readl(s, 0x30000014), ==, 0);
            g_assert_cmphex(qtest_readl(s, 0x30000018), ==, 0);
        }
        if (i == 3) {
            g_assert_cmphex(qtest_readl(s, 0x01fffffc), ==, 0x21436587);
        }
        qtest_quit(s);
    }
}

static void test_fill_progress(void)
{
    QTestState *s = start();

    reg(s, 0x190, 0x6543);
    descriptor(s, 0, 0, 0xb000, 0, 16, 0, 1, 0x8000);
    run(s, 0, 0, false);
    qtest_clock_step(s, 17);
    g_assert_cmphex(read_reg(s, 0x1a0), ==, 0);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 16);
    qtest_clock_step(s, 17);
    g_assert_cmphex(read_reg(s, 0x1a0), ==, 0x8000);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
    qtest_quit(s);
}


static void test_descriptor_edits(void)
{
    QTestState *s = start();

    reg(s, 0x190, 0xa1b2);
    descriptor(s, 0, 0, 0xb000, 0, 16, 0, 1, 0x8000);
    run(s, 0, 0, false);
    /* A descriptor is latched at fetch, not at GO. */
    reg(s, 0x1030, 0x8800);
    qtest_clock_step(s, 17);
    reg(s, 0x1040, 0x4000); /* A different descriptor remains writable. */
    g_assert_cmpint(memtx_store(s, BASE + 0x1030, 0x9000, 8), ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x1030), ==, 0x8800);
    g_assert_cmphex(read_reg(s, 0x1040), ==, 0x4000);
    g_assert_cmphex(read_reg(s, 0x8800), ==, 0);
    qtest_quit(s);
}

static void test_stride(void)
{
    QTestState *s = start();
    uint8_t bytes[24];

    for (unsigned i = 0; i < sizeof(bytes); i++) {
        bytes[i] = i * 19 + 3;
    }
    reg(s, 0xe000, 2);
    qtest_memwrite(s, 0x12301, bytes, sizeof(bytes));
    descriptor(s, 0, 0, 0xa000, 0x12301, 8, 4, 3, 0x8000);
    run(s, 0, 0, true);
    finish(s);
    check_bytes(s, BASE + 0x8000, bytes, 8);
    check_bytes(s, BASE + 0x8008, bytes + 4, 8);
    check_bytes(s, BASE + 0x8010, bytes + 8, 8);
    g_assert_cmphex(read_reg(s, 0x198), ==, 0x12308);
    descriptor(s, 1, 0, 0xa000, 0x12301, 8, 0xffff, 1, 0x8800);
    run(s, 1, 0, true);
    finish(s);
    check_bytes(s, BASE + 0x8800, bytes, 8);
    /* Bit 15 is part of the pitch: the second line is 32 KB further on. */
    qtest_memwrite(s, 0x2a301, bytes + 8, 8);
    descriptor(s, 0, 0, 0xa000, 0x22301, 8, 0x8000, 2, 0x9000);
    run(s, 0, 0, true);
    finish(s);
    check_bytes(s, BASE + 0x9008, bytes + 8, 8);
    qtest_quit(s);
}

static void test_padding_pending(void)
{
    QTestState *s = start();

    reg(s, 0x190, 0xabcd);
    descriptor(s, 0, 0, 0xb000, 0, 16, 0, 1, 0x8000);
    run(s, 0, 0, false);
    qtest_clock_step(s, 17);
    reg(s, 0x180, 0x17);
    finish(s);
    g_assert_cmpint(memtx_store(s, BASE + 0x180, 0xa5a5a5a5, 4),
                   ==, MEMTX_OK);
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x17);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x119);
    qtest_quit(s);
}


static void test_address_bounds(void)
{
    /* What the chip does from 0x30000 to 0x7fffff is unknown. */
    const uint32_t invalid[] = { 0x01000000, 0x107ffff8,
                                 0x10c00000, 0xfffffff8 };

    for (unsigned i = 0; i < G_N_ELEMENTS(invalid); i++) {
        QTestState *s = start();
        unsigned channel = i & 1;
        unsigned offset = channel * 0x40;

        descriptor(s, channel, 0, 0xa000, invalid[i], 8, 0, 1, 0x8000);
        run(s, channel, 0, false);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x188 + offset) & 0xf03, ==, 0x702);
        g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, 8);
        g_assert_cmphex(read_reg(s, 0x160), ==, channel ? 0x100 : 2);
        qtest_quit(s);
    }
    for (unsigned tiled = 0; tiled < 2; tiled++) {
        QTestState *s = start();
        const uint8_t bytes[] = { 0x91, 0x78, 0x65, 0x43,
                                  0x21, 0x0f, 0xed, 0xcb };

        reg(s, tiled ? 0xf1f8 : 0xf3f8, 0x20003);
        qtest_memwrite(s, 0x2fff8, bytes, 8);
        descriptor(s, 0, 0, 0xa000, tiled ? 0x10bffff8 : 0x00fffff8,
                   16, 0, 1, 0x8000);
        run(s, 0, 0, false);
        finish(s);
        check_bytes(s, BASE + 0x8000, bytes, 8);
        g_assert_cmphex(read_reg(s, 0x188), ==, 0x71a);
        g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
        qtest_quit(s);
    }
}

static void test_read_only(void)
{
    QTestState *s = start();
    const unsigned registers[] = { 8, 0x108, 0x188, 0x198, 0x1a0, 0x1a8,
                                   0x1c8, 0x1d8, 0x1e0, 0x1e8 };

    for (unsigned i = 0; i < G_N_ELEMENTS(registers); i++) {
        uint64_t before = read_reg(s, registers[i]);

        g_assert_cmpint(memtx_store(s, BASE + registers[i], 0xa5a5, 8),
                       ==, MEMTX_OK);
        g_assert_cmphex(read_reg(s, registers[i]), ==, before);
    }
    qtest_quit(s);
}

static void test_counter(void)
{
    QTestState *s = start();

    g_assert_cmphex(read_reg(s, 0x108), ==, 0);
    qtest_clock_step(s, 15);
    g_assert_cmphex(read_reg(s, 0x108), ==, 0);
    qtest_clock_step(s, 1);
    g_assert_cmphex(read_reg(s, 0x108), ==, 1);
    qtest_clock_step(s, 84);
    g_assert_cmphex(read_reg(s, 0x108), ==, 6);
    qtest_set_irq_in(s, PATH, "external-reset", 0, 1);
    g_assert_cmphex(read_reg(s, 0x108), ==, 0);
    qtest_clock_step(s, 100);
    g_assert_cmphex(read_reg(s, 0x108), ==, 6);
    qtest_quit(s);
}


/*
 * IRIX's writes after a JPEG job timed out: channel 1 waited on a table it
 * could not read, channel 2 on an empty BSP output FIFO.
 */
static void test_stop_recovery(void)
{
    static const struct { unsigned offset, value; } writes[] = {
        { 0x180, 4 }, { 0x1c0, 4 },
        { 0x180, 8 }, { 0x180, 0 }, { 0x1c0, 8 }, { 0x1c0, 0 },
        { 0x180, 4 }, { 0x1c0, 4 },
        { 0x180, 8 }, { 0x180, 0 }, { 0x1c0, 8 }, { 0x1c0, 0 },
    };
    const uint8_t bytes[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    QTestState *s = start();

    reg(s, 0xe000, 2);
    reg(s, 0xf000, 0x40000003); /* beyond RAM */
    descriptor(s, 1, 0, 0x8060, 0x20000, 8, 0, 1, 0x7000);
    reg(s, 0x1c0, 0x11);
    descriptor(s, 0, 0, 0xa000, 0x800000, 8, 0, 1, 0x8000);
    reg(s, 0x180, 0x11);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x188) & 4, ==, 4);
    g_assert_cmphex(read_reg(s, 0x1c8) & 4, ==, 4);
    for (unsigned i = 0; i < G_N_ELEMENTS(writes); i++) {
        reg(s, writes[i].offset, writes[i].value);
        if (i == 1) {
            finish(s);
            g_assert_cmphex(read_reg(s, 0x1c8) & 0xf04, ==, 0x100);
        }
    }
    g_assert_cmphex(read_reg(s, 0x180), ==, 0x10);
    g_assert_cmphex(read_reg(s, 0x1c0), ==, 0x10);
    qtest_memwrite(s, 0x10000, bytes, sizeof(bytes));
    for (unsigned i = 0; i < 2; i++) {
        descriptor(s, i, 0, 0xa000, 0x10000, 8, 0, 1, 0x8000 + 0x800 * i);
        run(s, i, 0, true);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x188 + 0x40 * i) & 7, ==, 1);
        check_bytes(s, BASE + 0x8000 + 0x800 * i, bytes, sizeof(bytes));
    }
    qtest_quit(s);
}

/* Resetting the peer must not execute an unsupported descriptor again. */
static void test_peer_reset(void)
{
    QTestState *s = start();

    descriptor(s, 0, 0, 0xa000, 0x800000, 0, 0, 1, 0x8000);
    descriptor(s, 1, 0, 0xb000, 0, 8, 0, 1, 0x8800);
    run(s, 0, 0, false);
    finish(s);
    assert_stalled(s);
    reg(s, 0x1c0, 8);
    qtest_clock_step(s, 267);
    reg(s, 0x1c0, 0);
    reg(s, 0x1d0, 0xabcd);
    run(s, 1, 0, false);
    qtest_clock_timers(s, true);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x1c8), ==, 0x219);
    g_assert_cmphex(read_reg(s, 0x8800), ==, 0xabcdabcdabcdabcdULL);
    g_assert_cmphex(read_reg(s, 0x188) & 3, ==, 0);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0);
    qtest_quit(s);
}


/* 0x4000 moves past a set; 0xc000 ends the chain on it, moving nothing. */
static void test_skip_halt(void)
{
    QTestState *s = start();

    descriptor(s, 0, 0, 0x4000, 0, 0, 0, 0, 0);
    descriptor(s, 0, 1, 0xc000, 0x10000, 8, 0, 1, 0x8000);
    run(s, 0, 0, true);
    finish(s);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x221);
    g_assert_cmphex(read_reg(s, 0x180) & 1, ==, 0);
    g_assert_cmphex(read_reg(s, 0x160), ==, 1);
    g_assert_cmphex(read_reg(s, 0x8000), ==, 0);
    qtest_quit(s);
}

static void test_skip_progress(void)
{
    QTestState *s = start();

    for (unsigned i = 0; i < 4; i++) {
        descriptor(s, 0, i, 0x4000, 0, 0, 0, 0, 0);
    }
    run(s, 0, 2, false);
    qtest_clock_step(s, 17);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x384);
    qtest_clock_step(s, 17);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x314);
    g_assert_cmphex(read_reg(s, 0x160), ==, 0);
    qtest_quit(s);
}


#define SPLIT_MEMORY (SGI_DMA_WORD_TEST_MEMORY + \
    SGI_DMA_WORD_TEST_SPLIT_EIGHT * SGI_DMA_WORD_TEST_STRIDE)

static const uint8_t typed_pattern[16] = {
    0x91, 0xab, 0x37, 0xcd, 0x28, 0x76, 0xf0, 0x42,
    0x19, 0x8e, 0x4c, 0x62, 0xde, 0x35, 0xa9, 0x07
};

static QTestState *start_split_options(const char *extra)
{
    g_autofree char *options = NULL;
    QTestState *s;

    if (!qtest_has_device("sgi-dma-word-test")) {
        g_test_skip("Existing alias/MMIO fixture is absent from this build");
        return NULL;
    }
    options = g_strdup_printf("-device sgi-dma-word-test,id=views %s", extra);
    s = start_options(60000000, true, options);
    reg(s, 0xe000, 2);
    return s;
}

static QTestState *start_split(void)
{
    return start_split_options("");
}

static void split_source(QTestState *s)
{
    qtest_memwrite(s, SGI_DMA_WORD_TEST_BACKING + SGI_DMA_WORD_TEST_SPLIT_FIRST,
                   typed_pattern, 2);
    qtest_memwrite(s, SGI_DMA_WORD_TEST_BACKING +
                   SGI_DMA_WORD_TEST_SPLIT_SECOND, typed_pattern + 2, 6);
    qtest_memwrite(s, SGI_DMA_WORD_TEST_BACKING + 8, typed_pattern + 8, 8);
}

static void test_typed_assembly(void)
{
    QTestState *s = start_split();
    const uint8_t zeros[16] = { 0 };

    if (!s) {
        return;
    }
    split_source(s);
    descriptor(s, 0, 0, 0xa000, SPLIT_MEMORY, 16, 0, 1, 0x2000);
    run(s, 0, 0, true);
    qtest_clock_step(s, 17);
    check_bytes(s, BASE + 0x2000, zeros, 16);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 16);
    qtest_clock_step(s, 17);
    check_bytes(s, BASE + 0x2000, zeros, 16);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 16);
    qtest_clock_step(s, 17);
    check_bytes(s, BASE + 0x2000, typed_pattern, 8);
    check_bytes(s, BASE + 0x2008, zeros, 8);
    g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
    finish(s);
    check_bytes(s, BASE + 0x2000, typed_pattern, 16);
    g_assert_cmphex(read_reg(s, 0x188), ==, 0x219);
    qtest_quit(s);
}

static void test_typed_revocation(void)
{
    const uint8_t zeros[16] = { 0 };

    for (unsigned mode = 0; mode < 4; mode++) {
        QTestState *s = start_split();
        uint32_t system = mode < 2 ? SPLIT_MEMORY : 0x00806000;
        bool write = mode & 1;

        if (!s) {
            return;
        }
        reg(s, 0xf000, 0x40010003);
        if (write) {
            reg(s, 0x2000, 0x91ab37cd2876f042ULL);
            reg(s, 0x2008, 0x198e4c62de35a907ULL);
        } else {
            split_source(s);
        }
        descriptor(s, 0, 0, write ? 0x8000 : 0xa000,
                   system, 16, 0, 1, 0x2000);
        run(s, 0, 0, mode < 2);
        qtest_clock_step(s, 17);
        if (write) {
            /* First two destination bytes committed. */
            qtest_clock_step(s, 17);
        }
        if (mode < 2) {
            reg(s, 0xe000, 0);
        } else {
            reg(s, 0xf000, 0);
        }
        finish(s);
        g_assert_cmphex(read_reg(s, 0x188) & 0xf03, ==, 0x702);
        g_assert_cmphex(read_reg(s, 0x1a8), ==, write ? 14 : 16);
        if (write) {
            check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                        SGI_DMA_WORD_TEST_SPLIT_FIRST, typed_pattern, 2);
            check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                        SGI_DMA_WORD_TEST_SPLIT_SECOND, zeros, 6);
        } else {
            check_bytes(s, BASE + 0x2000, zeros, 16);
        }
        qtest_quit(s);
    }
}


static void test_typed_stop_reset(void)
{
    const uint8_t zeros[16] = { 0 };

    for (unsigned reset = 0; reset < 2; reset++) {
        QTestState *s = start_split();

        if (!s) {
            return;
        }
        split_source(s);
        descriptor(s, 0, 0, 0xa000, SPLIT_MEMORY, 16, 0, 1, 0x2000);
        run(s, 0, 0, true);
        qtest_clock_step(s, 17);
        reg(s, 0x180, reset ? 8 : 0x117);
        finish(s);
        if (reset) {
            reg(s, 0x180, 0);
            check_bytes(s, BASE + 0x2000, zeros, 16);
            g_assert_cmphex(read_reg(s, 0x188), ==, 0x11);
        } else {
            check_bytes(s, BASE + 0x2000, typed_pattern, 8);
            check_bytes(s, BASE + 0x2008, zeros, 8);
            g_assert_cmphex(read_reg(s, 0x188), ==, 0x119);
            g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
            g_assert_cmphex(read_reg(s, 0x160), ==, 0);
        }
        qtest_quit(s);
    }
}

static void test_typed_migration(void)
{
    g_autofree char *directory = g_strdup("/tmp/vice-migration-XXXXXX");
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from = start_split();
    QTestState *to;
    const uint8_t zeros[16] = { 0 };

    if (!from) {
        return;
    }
    g_assert_nonnull(g_mkdtemp(directory));
    socket = g_build_filename(directory, "socket", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    to = start_split_options("-incoming defer");
    split_source(from);
    /* This fixture's static RAM is nomigrate; preload the identical input. */
    split_source(to);
    descriptor(from, 0, 0, 0xa000, SPLIT_MEMORY, 16, 0, 1, 0x2000);
    run(from, 0, 0, true);
    qtest_clock_step(from, 17);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    check_bytes(to, BASE + 0x2000, zeros, 16);
    qtest_writew(to, SGI_DMA_WORD_TEST_BACKING + SGI_DMA_WORD_TEST_SPLIT_FIRST,
                 0xffff);
    qtest_clock_timers(to, true);
    finish(to);
    check_bytes(to, BASE + 0x2000, typed_pattern, 16);
    g_assert_cmphex(read_reg(to, 0x188), ==, 0x219);
    g_assert_cmphex(read_reg(to, 0x160), ==, 1);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(socket);
    g_rmdir(directory);
}


static void test_typed_staged_grant(void)
{
    const uint8_t zeros[8] = { 0 };

    for (unsigned mapped = 0; mapped < 2; mapped++) {
        QTestState *s = start_split();

        if (!s) {
            return;
        }
        split_source(s);
        reg(s, 0xf000, 0x40010003);
        descriptor(s, 0, 0, 0xa000, mapped ? 0x00806000 : SPLIT_MEMORY,
                   16, 0, 1, 0x2000);
        run(s, 0, 0, !mapped);
        qtest_clock_step(s, 34); /* Both source subrequests accepted. */
        if (mapped) {
            reg(s, 0xf000, 0);
        } else {
            reg(s, 0xe000, 0);
        }
        finish(s);
        check_bytes(s, BASE + 0x2000, typed_pattern, 8);
        check_bytes(s, BASE + 0x2008, zeros, 8);
        g_assert_cmphex(read_reg(s, 0x1a8), ==, 8);
        g_assert_cmphex(read_reg(s, 0x188), ==, 0x71a);
        qtest_quit(s);
    }
}

static void test_typed_remap(void)
{
    const uint8_t replacement[14] = {
        0x31, 0x52, 0x73, 0x94, 0xb5, 0xd6,
        0x18, 0x39, 0x5a, 0x7b, 0x9c, 0xbd, 0xde, 0xff
    };
    const uint8_t zeros[6] = { 0 };

    for (unsigned mode = 0; mode < 3; mode++) {
        QTestState *s = start_split();
        bool write = mode == 2;

        if (!s) {
            return;
        }
        reg(s, 0xf000, 0x40010003);
        if (write) {
            reg(s, 0x2000, 0x91ab37cd2876f042ULL);
            reg(s, 0x2008, 0x198e4c62de35a907ULL);
        } else {
            split_source(s);
            qtest_memwrite(s, 0x36002, replacement, sizeof(replacement));
            check_bytes(s, 0x36002, replacement, sizeof(replacement));
        }
        descriptor(s, 1, 0, write ? 0x8000 : 0xa000,
                   0x00806000, 16, 0, 1, 0x2000);
        run(s, 1, 0, false);
        qtest_clock_step(s, mode ? 34 : 17);
        reg(s, 0xf000, 0x00030003);
        g_assert_cmphex(read_reg(s, 0xf000), ==, 0x30003);
        if (write) {
            reg(s, 0x2000, UINT64_MAX); /* Already staged bytes stay intact. */
        }
        finish(s);
        if (write) {
            check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                        SGI_DMA_WORD_TEST_SPLIT_FIRST, typed_pattern, 2);
            check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                        SGI_DMA_WORD_TEST_SPLIT_SECOND, zeros, 6);
            check_bytes(s, 0x36002, typed_pattern + 2, 14);
        } else {
            unsigned accepted = mode ? 8 : 2;

            check_bytes(s, BASE + 0x2000, typed_pattern, accepted);
            check_bytes(s, BASE + 0x2000 + accepted,
                        replacement + accepted - 2, 16 - accepted);
        }
        g_assert_cmphex(read_reg(s, 0x1c8), ==, write ? 0x211 : 0x219);
        qtest_quit(s);
    }
}

static void test_typed_small_units(void)
{
    const uint8_t masked[16] = {
        0, 0x2b, 0x37, 0xcd, 0, 0x36, 0xf0, 0x42,
        0, 0x0e, 0x4c, 0x62, 0, 0x35, 0xa9, 0x07
    };
    const uint8_t zeros[16] = { 0 };

    for (unsigned table = 0; table < 2; table++) {
        QTestState *s = start_split();
        unsigned local = table ? 0x5000 : 0x4000;
        const uint8_t *expected = table ? masked : typed_pattern;

        if (!s) {
            return;
        }
        split_source(s);
        descriptor(s, 1, 0, 0xa000, SPLIT_MEMORY, 16, 0, 1, local);
        run(s, 1, 0, true);
        qtest_clock_step(s, 34);
        if (table) {
            check_bytes(s, BASE + local, zeros, 16);
            g_assert_cmphex(read_reg(s, 0x1e8), ==, 16);
        } else {
            check_bytes(s, BASE + local, expected, 2);
            check_bytes(s, BASE + local + 2, zeros, 14);
            g_assert_cmphex(read_reg(s, 0x1e8), ==, 14);
        }
        finish(s);
        check_bytes(s, BASE + local, expected, 16);
        qtest_memset(s, SGI_DMA_WORD_TEST_BACKING, 0, 0x2000);
        descriptor(s, 0, 0, 0x8000, SPLIT_MEMORY, 16, 0, 1, local);
        run(s, 0, 0, true);
        finish(s);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                    SGI_DMA_WORD_TEST_SPLIT_FIRST, expected, 2);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                    SGI_DMA_WORD_TEST_SPLIT_SECOND, expected + 2, 6);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING + 8, expected + 8, 8);
        g_assert_cmphex(read_reg(s, 0x188), ==, 0x211);
        qtest_quit(s);
    }
}


static void test_typed_write_migration(void)
{
    g_autofree char *directory = g_strdup("/tmp/vice-migration-XXXXXX");
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from = start_split();
    QTestState *to;
    const uint8_t guard[2] = { 0xee, 0xff };

    if (!from) {
        return;
    }
    g_assert_nonnull(g_mkdtemp(directory));
    socket = g_build_filename(directory, "socket", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    to = start_split_options("-incoming defer");
    reg(from, 0x2000, 0x91ab37cd2876f042ULL);
    reg(from, 0x2008, 0x198e4c62de35a907ULL);
    descriptor(from, 0, 0, 0x8000, SPLIT_MEMORY, 16, 0, 1, 0x2000);
    run(from, 0, 0, true);
    qtest_clock_step(from, 34);
    g_assert_cmphex(read_reg(from, 0x1a8), ==, 14);
    check_bytes(from, SGI_DMA_WORD_TEST_BACKING +
                SGI_DMA_WORD_TEST_SPLIT_FIRST, typed_pattern, 2);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(read_reg(to, 0x1a8), ==, 14);
    /* External test traffic replaces a prefix that must never be replayed. */
    qtest_memwrite(to, SGI_DMA_WORD_TEST_BACKING +
                   SGI_DMA_WORD_TEST_SPLIT_FIRST, guard, sizeof(guard));
    reg(to, 0x2000, UINT64_MAX);
    qtest_clock_timers(to, true);
    finish(to);
    check_bytes(to, SGI_DMA_WORD_TEST_BACKING +
                SGI_DMA_WORD_TEST_SPLIT_FIRST, guard, sizeof(guard));
    check_bytes(to, SGI_DMA_WORD_TEST_BACKING +
                SGI_DMA_WORD_TEST_SPLIT_SECOND, typed_pattern + 2, 6);
    check_bytes(to, SGI_DMA_WORD_TEST_BACKING + 8, typed_pattern + 8, 8);
    g_assert_cmphex(read_reg(to, 0x188), ==, 0x211);
    g_assert_cmphex(read_reg(to, 0x160), ==, 1);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(socket);
    g_rmdir(directory);
}


/* System byte placement is independent of BSP/table local publication units. */
static void test_odd_system(void)
{
    const uint8_t masked[8] = { 0, 0x2b, 0x37, 0xcd,
                                0, 0x36, 0xf0, 0x42 };

    for (unsigned table = 0; table < 2; table++) {
        for (unsigned write = 0; write < 2; write++) {
            for (unsigned odd = 0; odd < 2; odd++) {
                QTestState *s = start();
                unsigned unit = table ? 4 : 2;
                unsigned local = table ? 0x5080 : 0x4080;
                unsigned channel = table;
                unsigned offset = channel * 0x40;
                unsigned system = 0x10000 + odd;
                uint8_t expected[48];
                const uint8_t *data = table ? masked : typed_pattern;
                uint64_t before, after, source;

                memset(expected, 0xcc, sizeof(expected));
                qtest_memwrite(s, 0xfff8, expected, sizeof(expected));
                reg(s, 0xe000, 2);
                reg(s, local - 8, UINT64_C(0x1122334455667788));
                reg(s, local + 8, UINT64_C(0x89abcdef01234567));
                if (write) {
                    reg(s, local, UINT64_C(0x91ab37cd2876f042));
                } else {
                    for (unsigned row = 0; row < 2; row++) {
                        qtest_memwrite(s, system + row * (unit + 1),
                                       typed_pattern + row * unit, unit);
                    }
                }
                before = read_reg(s, local - 8);
                after = read_reg(s, local + 8);
                source = read_reg(s, local);
                descriptor(s, channel, 0, write ? 0x8000 : 0xa000,
                           system, unit, unit + 1, 2, local);
                run(s, channel, 0, true);
                finish(s);
                g_assert_cmphex(read_reg(s, 0x188 + offset), ==,
                                write ? 0x211 : 0x219);
                g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, 0);
                g_assert_cmphex(read_reg(s, 0x160), ==, channel ? 0x80 : 1);
                check_bytes(s, BASE + local, data, 2 * unit);
                g_assert_cmphex(read_reg(s, local - 8), ==, before);
                g_assert_cmphex(read_reg(s, local + 8), ==, after);
                if (write) {
                    g_assert_cmphex(read_reg(s, local), ==, source);
                } else if (!table) {
                    const uint8_t zeros[4] = { 0 };

                    check_bytes(s, BASE + local + 4, zeros, sizeof(zeros));
                }
                for (unsigned row = 0; row < 2; row++) {
                    memcpy(expected + 8 + odd + row * (unit + 1),
                           (write ? data : typed_pattern) + row * unit, unit);
                }
                check_bytes(s, 0xfff8, expected, sizeof(expected));
                qtest_quit(s);
            }
        }
    }
}

static void test_odd_split_read(void)
{
    const uint8_t zeros[8] = { 0 };
    const uint8_t bsp[2] = { 0xab, 0x37 };
    const uint8_t table_entry[4] = { 0, 0x37, 0xcd, 0x28 };

    for (unsigned table = 0; table < 2; table++) {
        for (unsigned revoke = 0; revoke < 3; revoke++) {
            QTestState *s = start_split();
            unsigned unit = table ? 4 : 2;
            unsigned local = table ? 0x5000 : 0x4000;
            unsigned channel = table ? 0 : 1;
            unsigned offset = channel * 0x40;

            if (!s) {
                return;
            }
            split_source(s);
            descriptor(s, channel, 0, 0xa000, SPLIT_MEMORY + 1,
                       unit, 0, 1, local);
            run(s, channel, 0, true);
            qtest_clock_step(s, 17); /* One source byte, not a local unit. */
            check_bytes(s, BASE + local, zeros, sizeof(zeros));
            g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, unit);
            if (revoke == 1) {
                reg(s, 0xe000, 0);
            } else {
                qtest_clock_step(s, 17);
                check_bytes(s, BASE + local, zeros, sizeof(zeros));
                g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, unit);
                if (revoke == 2) {
                    reg(s, 0xe000, 0);
                }
            }
            finish(s);
            if (revoke == 1) {
                check_bytes(s, BASE + local, zeros, sizeof(zeros));
                g_assert_cmphex(read_reg(s, 0x188 + offset), ==, 0x71a);
                g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, unit);
            } else {
                check_bytes(s, BASE + local, table ? table_entry : bsp, unit);
                check_bytes(s, BASE + local + unit, zeros, 8 - unit);
                g_assert_cmphex(read_reg(s, 0x188 + offset), ==, 0x219);
                g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, 0);
            }
            qtest_quit(s);
        }
    }
}

static void test_odd_split_write(void)
{
    const uint8_t guards[6] = { 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc };

    for (unsigned table = 0; table < 2; table++) {
        QTestState *s = start_split();
        unsigned unit = table ? 4 : 2;
        unsigned local = table ? 0x5000 : 0x4000;
        unsigned channel = table;
        unsigned offset = channel * 0x40;
        uint8_t accepted[2] = { 0xcc, table ? 0 : 0x91 };
        uint64_t source;

        if (!s) {
            return;
        }
        qtest_memwrite(s, SGI_DMA_WORD_TEST_BACKING +
                       SGI_DMA_WORD_TEST_SPLIT_FIRST, guards, 2);
        qtest_memwrite(s, SGI_DMA_WORD_TEST_BACKING +
                       SGI_DMA_WORD_TEST_SPLIT_SECOND, guards, 6);
        reg(s, local, UINT64_C(0x91ab37cd2876f042));
        source = read_reg(s, local);
        descriptor(s, channel, 0, 0x8000, SPLIT_MEMORY + 1,
                   unit, 0, 1, local);
        run(s, channel, 0, true);
        qtest_clock_step(s, 34); /* One accepted system destination byte. */
        g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, unit - 1);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                    SGI_DMA_WORD_TEST_SPLIT_FIRST, accepted, 2);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                    SGI_DMA_WORD_TEST_SPLIT_SECOND, guards, 6);
        reg(s, 0xe000, 0);
        finish(s);
        g_assert_cmphex(read_reg(s, 0x188 + offset), ==, 0x712);
        g_assert_cmphex(read_reg(s, 0x1a8 + offset), ==, unit - 1);
        g_assert_cmphex(read_reg(s, local), ==, source);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                    SGI_DMA_WORD_TEST_SPLIT_FIRST, accepted, 2);
        check_bytes(s, SGI_DMA_WORD_TEST_BACKING +
                    SGI_DMA_WORD_TEST_SPLIT_SECOND, guards, 6);
        qtest_quit(s);
    }
}

static void test_msp_system_alignment(void)
{
    for (unsigned odd = 0; odd < 2; odd++) {
        QTestState *s = start();

        reg(s, 0xe000, 2);
        descriptor(s, 0, 0, 0xa000, odd ? 0x10001 : 0x10000,
                   8, odd ? 0 : 9, odd ? 1 : 2, 0x2000);
        run(s, 0, 0, true);
        finish(s);
        assert_stalled(s);
        g_assert_cmphex(read_reg(s, 0x2000), ==, 0);
        qtest_quit(s);
    }
}

static int64_t dirty_syncs(QTestState *s)
{
    QDict *ret = qtest_qmp_assert_success_ref(s,
        "{ 'execute': 'query-migrate' }");
    QDict *ram = qdict_get_qdict(ret, "ram");
    int64_t count = ram ? qdict_get_int(ram, "dirty-sync-count") : 0;

    g_assert_cmpstr(qdict_get_try_str(ret, "status") ?: "", !=, "completed");
    g_assert_cmpstr(qdict_get_try_str(ret, "status") ?: "", !=, "failed");
    qobject_unref(ret);
    return count;
}

/* A DMA into a page that live migration has already sent must send it again. */
static void test_dma_dirties(void)
{
    g_autofree char *directory = g_strdup("/tmp/vice-migration-XXXXXX");
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    const uint64_t page = 0x100000, filler = 0x800000, length = 0x800000;
    const uint8_t pattern[16] = {
        0x19, 0x27, 0x35, 0x43, 0x51, 0x6f, 0x7d, 0x8b,
        0x99, 0xa7, 0xb5, 0xc3, 0xd1, 0xef, 0xfd, 0x0b,
    };
    uint8_t got[32], want[32];
    QTestState *from, *to;
    int64_t deadline;

    g_assert_nonnull(g_mkdtemp(directory));
    socket = g_build_filename(directory, "socket", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start();
    to = start_options(60000000, true, "-incoming defer");
    qtest_memset(from, page, 0xaa, sizeof(want));
    qtest_memset(from, filler, 1, length);
    reg(from, 0xe000, 2);
    for (unsigned i = 0; i < 2; i++) {
        reg(from, 0x8000 + 8 * i, ldq_be_p(pattern + 8 * i));
    }
    qtest_qmp_assert_success(from,
        "{'execute':'migrate-set-parameters','arguments':"
        "{'max-bandwidth':8388608,'downtime-limit':1}}");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);

    /*
     * The second sync ends the first pass over RAM.  Rewriting the filler
     * keeps more to send than the downtime allows, so it goes on.
     */
    deadline = g_get_monotonic_time() +
               SGI_MIGRATION_WAIT_MIN_S * G_TIME_SPAN_SECOND;
    for (uint8_t fill = 2; dirty_syncs(from) < 2; fill++) {
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        qtest_memset(from, filler, fill, length);
        g_usleep(10000);
    }

    /* One beat: unmapping zero bytes past a page's start still dirties it. */
    descriptor(from, 0, 0, 0x8000, page, 8, 0, 1, 0x8000);
    run(from, 0, 0, true);
    finish(from);
    check_bytes(from, page, pattern, 8);

    qtest_qmp_assert_success(from,
        "{'execute':'migrate-set-parameters','arguments':"
        "{'max-bandwidth':1073741824,'downtime-limit':2000}}");
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    memset(want, 0xaa, sizeof(want));
    memcpy(want, pattern, 8);
    qtest_memread(to, page, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), want, sizeof(want));
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_rmdir(directory);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-vice/identity", test_identity);
    qtest_add_func("/sgi-vice/revisions", test_revisions);
    qtest_add_func("/sgi-vice/memories", test_memories);
    qtest_add_func("/sgi-vice/interrupts", test_interrupts);
    qtest_add_func("/sgi-vice/ignored-bits", test_ignored_bits);
    qtest_add_func("/sgi-vice/system-reset", test_system_reset);
    qtest_add_func("/sgi-vice/bsp-registers", test_bsp_registers);
    qtest_add_func("/sgi-vice/mailboxes", test_mailboxes);
    qtest_add_func("/sgi-vice/transfer", test_transfer);
    qtest_add_func("/sgi-vice/translation", test_translation);
    qtest_add_func("/sgi-vice/translation-low", test_translation_low);
    qtest_add_func("/sgi-vice/chain", test_chain);
    qtest_add_func("/sgi-vice/boundaries", test_boundaries);
    qtest_add_func("/sgi-vice/reset-duration", test_reset_duration);
    qtest_add_func("/sgi-vice/unsupported", test_unsupported);
    qtest_add_func("/sgi-vice/late-fault", test_late_fault);
    qtest_add_func("/sgi-vice/concurrent", test_concurrent);
    qtest_add_func("/sgi-vice/translation-indices", test_translation_indices);
    qtest_add_func("/sgi-vice/other-clocks", test_other_clocks);
    qtest_add_func("/sgi-vice/held-descriptors", test_held_descriptors);
    qtest_add_func("/sgi-vice/split", test_split);
    qtest_add_func("/sgi-vice/bsp-stream", test_bsp_stream);
    qtest_add_func("/sgi-vice/bsp-branch", test_bsp_branch);
    qtest_add_func("/sgi-vice/bsp-addi", test_bsp_addi);
    qtest_add_func("/sgi-vice/bsp-compare", test_bsp_compare);
    qtest_add_func("/sgi-vice/bsp-window", test_bsp_window);
    qtest_add_func("/sgi-vice/bsp-refused", test_bsp_refused);
    qtest_add_func("/sgi-vice/bsp-reach", test_bsp_reach);
    qtest_add_func("/sgi-vice/bsp-faults", test_bsp_faults);
    qtest_add_func("/sgi-vice/bsp-wait", test_bsp_wait);
    qtest_add_func("/sgi-vice/bsp-alu", test_bsp_alu);
    qtest_add_func("/sgi-vice/bsp-coding", test_bsp_coding);
    qtest_add_func("/sgi-vice/bsp-encode", test_bsp_encode);
    qtest_add_func("/sgi-vice/bsp-end-of-block", test_bsp_end_of_block);
    qtest_add_func("/sgi-vice/bsp-jpeg", test_bsp_jpeg);
    qtest_add_func("/sgi-vice/bsp-parse-resume", test_bsp_parse_resume);
    qtest_add_func("/sgi-vice/bsp-mpeg", test_bsp_mpeg);
    qtest_add_func("/sgi-vice/bsp/conditions", test_bsp_conditions);
    qtest_add_func("/sgi-vice/bsp-lookups", test_bsp_lookups);
    qtest_add_func("/sgi-vice/bsp-copyto", test_bsp_copyto);
    qtest_add_func("/sgi-vice/long-descriptor", test_long_descriptor);
    qtest_add_func("/sgi-vice/bsp/long-fifo-migration",
                   test_long_fifo_migration);
    qtest_add_func("/sgi-vice/interrupt-after-dma",
                   test_interrupt_after_dma);
    qtest_add_func("/sgi-vice/bsp-migration", test_bsp_migration);
    qtest_add_func("/sgi-vice/bsp/fifo-zero-width", test_fifo_zero_width);
    qtest_add_func("/sgi-vice/bsp/fifo-by-address", test_fifo_by_address);
    qtest_add_func("/sgi-vice/bsp/fifo-long-stride", test_fifo_long_stride);
    qtest_add_func("/sgi-vice/bsp/flush-drain", test_flush_drain);
    qtest_add_func("/sgi-vice/bsp/encode-ending", test_encode_ending);
    qtest_add_func("/sgi-vice/bsp/scan", test_bsp_scan);
    qtest_add_func("/sgi-vice/bsp/abs-flags", test_bsp_abs_flags);
    qtest_add_func("/sgi-vice/bsp/external-reset", test_bsp_external_reset);
    qtest_add_func("/sgi-vice/bsp/early-reads", test_bsp_early_reads);
    qtest_add_func("/sgi-vice/stop-status", test_stop_status);
    qtest_add_func("/sgi-vice/dma-done", test_dma_done);
    qtest_add_func("/sgi-vice/stop-recovery", test_stop_recovery);
    qtest_add_func("/sgi-vice/migration", test_migration);
    qtest_add_func("/sgi-vice/dma-dirties", test_dma_dirties);
    qtest_add_func("/sgi-vice/stalled-snapshot", test_stalled_snapshot);
    qtest_add_func("/sgi-vice/bad-snapshot", test_bad_snapshot);
    qtest_add_func("/sgi-vice/bad-vector-stage", test_bad_vector_stage);
    qtest_add_func("/sgi-vice/local-dma", test_local_dma);
    qtest_add_func("/sgi-vice/permission-changes", test_permission_changes);
    qtest_add_func("/sgi-vice/completion-enable", test_completion_enable);
    qtest_add_func("/sgi-vice/padding", test_padding);
    qtest_add_func("/sgi-vice/reset-restart", test_reset_restart);
    qtest_add_func("/sgi-vice/ram-views", test_ram_views);
    qtest_add_func("/sgi-vice/fill-progress", test_fill_progress);
    qtest_add_func("/sgi-vice/descriptor-edits", test_descriptor_edits);
    qtest_add_func("/sgi-vice/stride", test_stride);
    qtest_add_func("/sgi-vice/padding-pending", test_padding_pending);
    qtest_add_func("/sgi-vice/address-bounds", test_address_bounds);
    qtest_add_func("/sgi-vice/read-only", test_read_only);
    qtest_add_func("/sgi-vice/counter", test_counter);
    qtest_add_func("/sgi-vice/peer-reset", test_peer_reset);
    qtest_add_func("/sgi-vice/skip-halt", test_skip_halt);
    qtest_add_func("/sgi-vice/skip-progress", test_skip_progress);
    qtest_add_func("/sgi-vice/typed-assembly", test_typed_assembly);
    qtest_add_func("/sgi-vice/typed-revocation", test_typed_revocation);
    qtest_add_func("/sgi-vice/typed-stop-reset", test_typed_stop_reset);
    qtest_add_func("/sgi-vice/typed-migration", test_typed_migration);
    qtest_add_func("/sgi-vice/typed-staged-grant", test_typed_staged_grant);
    qtest_add_func("/sgi-vice/typed-remap", test_typed_remap);
    qtest_add_func("/sgi-vice/typed-small-units", test_typed_small_units);
    qtest_add_func("/sgi-vice/typed-write-migration",
                   test_typed_write_migration);
    qtest_add_func("/sgi-vice/odd-system", test_odd_system);
    qtest_add_func("/sgi-vice/odd-split-read", test_odd_split_read);
    qtest_add_func("/sgi-vice/odd-split-write", test_odd_split_write);
    qtest_add_func("/sgi-vice/msp-system-alignment", test_msp_system_alignment);
    return g_test_run();
}
