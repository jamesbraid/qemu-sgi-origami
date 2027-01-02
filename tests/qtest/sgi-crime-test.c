/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qstring.h"
#include "memtx.h"
#include "sgi-migrate.h"

#define CRIME_PATH "/machine/peripheral/crime"
#define CRIME_BASE 0x14000000ULL
#define CRIME_ID (CRIME_BASE + 0x00)
#define CRIME_ID_LOW (CRIME_BASE + 0x04)
#define CRIME_CONTROL (CRIME_BASE + 0x08)
#define CRIME_STATUS (CRIME_BASE + 0x10)
#define CRIME_ENABLE (CRIME_BASE + 0x18)
#define CRIME_SOFTWARE (CRIME_BASE + 0x20)
#define CRIME_HARDWARE (CRIME_BASE + 0x28)
#define CRIME_TIMER (CRIME_BASE + 0x38)
#define CRIME_MEMORY_CONTROL (CRIME_BASE + 0x200)
#define CRIME_CPU_ERROR_STATUS (CRIME_BASE + 0x4048)
#define CRIME_MEMORY_ERROR_STATUS (CRIME_BASE + 0x250)
#define CRIME_MEMORY_ERROR_ADDRESS (CRIME_BASE + 0x258)
#define CRIME_RENDER_STATUS (CRIME_BASE + 0x01004000ULL)
#define CRIME_BANK(i) (CRIME_BASE + 0x208 + 8 * (i))
#define BIT64(n) (1ULL << (n))
#define CRIME_FITTED_RAM (64ULL * 1024 * 1024)
#define CRIME_LARGE_FIT (128ULL * 1024 * 1024)
#define CRIME_BANK_SIZE (128ULL * 1024 * 1024)
#define CRIME_HIGH_RAM 0x20000000ULL
#define CRIME_FULL_RAM 0x40000000ULL
#define CRIME_NO_ECC_RAM 0x80000000ULL
#define CRIME_NO_ECC_REPEAT 0xc0000000ULL
#define CRIME_CARRIER_BASE 0x100000000ULL
#define CRIME_CARRIER_PATH "/machine/unattached/system[0]"

static QTestState *crime_start(const char *extra)
{
    QTestState *s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -device sgi-crime,id=crime,interface-revision=1 %s", extra);

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static QTestState *crime_start_id_word_lane(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -device sgi-crime,id=crime,interface-revision=1,"
        "prom-id-word=on");

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static QTestState *crime_start_with_ram_size(const char *size,
                                             const char *extra)
{
    QTestState *s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -object memory-backend-ram,id=fit,size=%s "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0] %s", size, extra);

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static QTestState *crime_start_with_ram(const char *extra)
{
    return crime_start_with_ram_size("64M", extra);
}

static QTestState *crime_start_populated_options(bool approx,
                                                  const char *extra)
{
    QTestState *s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -object memory-backend-ram,id=fit,size=1G "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0],eight-128m-banks=on%s %s",
        approx ? ",reset-low-ram-approx=on" : "", extra);

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static QTestState *crime_start_populated(void)
{
    return crime_start_populated_options(false, "");
}

static QTestState *crime_start_populated_approx(const char *extra)
{
    return crime_start_populated_options(true, extra);
}

static QTestState *crime_start_banks(const char *ram_size)
{
    QTestState *s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -object memory-backend-ram,id=fit,size=%s "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0],eight-128m-banks=on", ram_size);

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static QTestState *crime_start_empty_renderer_status(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -object memory-backend-ram,id=fit,size=1G "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0],eight-128m-banks=on,"
        "reset-low-ram-approx=on,empty-renderer-status=on");

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static void test_empty_renderer_status(void)
{
    static const uint64_t other_offsets[] = {
        CRIME_BASE + 0x01000000ULL,
        CRIME_BASE + 0x01001000ULL,
        CRIME_BASE + 0x01002000ULL,
        CRIME_BASE + 0x01003000ULL,
        CRIME_RENDER_STATUS + 4,
        CRIME_BASE + 0x01004ffcULL,
    };
    QTestState *s = crime_start_populated_approx("");
    uint8_t byte;
    uint16_t half;
    uint32_t word;
    uint64_t wide;

    g_assert_cmpint(memtx_readl(s, CRIME_RENDER_STATUS, &word),
                    !=, MEMTX_OK);
    qtest_quit(s);

    s = crime_start_empty_renderer_status();
    for (unsigned i = 0; i < 2; i++) {
        g_assert_cmpint(memtx_readl(s, CRIME_RENDER_STATUS, &word),
                        ==, MEMTX_OK);
        g_assert_cmphex(word, ==, 0x1e000000);
    }
    g_assert_cmpint(memtx_readb(s, CRIME_RENDER_STATUS, &byte),
                    !=, MEMTX_OK);
    g_assert_cmpint(memtx_readw(s, CRIME_RENDER_STATUS, &half),
                    !=, MEMTX_OK);
    g_assert_cmpint(memtx_readq(s, CRIME_RENDER_STATUS, &wide),
                    !=, MEMTX_OK);
    g_assert_cmpint(memtx_writeb(s, CRIME_RENDER_STATUS, 0),
                    !=, MEMTX_OK);
    g_assert_cmpint(memtx_writew(s, CRIME_RENDER_STATUS, 0),
                    !=, MEMTX_OK);
    g_assert_cmpint(memtx_writel(s, CRIME_RENDER_STATUS, 0),
                    !=, MEMTX_OK);
    g_assert_cmpint(memtx_writeq(s, CRIME_RENDER_STATUS, 0),
                    !=, MEMTX_OK);
    for (unsigned i = 0; i < ARRAY_SIZE(other_offsets); i++) {
        g_assert_cmpint(memtx_readl(s, other_offsets[i], &word),
                        !=, MEMTX_OK);
        g_assert_cmpint(memtx_writel(s, other_offsets[i], 0),
                        !=, MEMTX_OK);
    }
    g_assert_cmpint(memtx_readl(s, CRIME_RENDER_STATUS, &word),
                    ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0x1e000000);
    qtest_system_reset(s);
    g_assert_cmpint(memtx_readl(s, CRIME_RENDER_STATUS, &word),
                    ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0x1e000000);
    qtest_quit(s);
}

static void crime_assert_ram_view(QTestState *s, uint64_t address)
{
    g_autofree char *mtree = qtest_hmp(s, "info mtree -f");
    const char *view = strstr(mtree, "Root memory region: system");
    const char *end;

    g_assert_nonnull(view);
    view = strchr(view, '\n');
    g_assert_nonnull(view);
    view++;
    end = strstr(view, "\nFlatView #");
    if (!end) {
        end = view + strlen(view);
    }
    while (view < end) {
        const char *next = strchr(view, '\n');
        uint64_t first, last;
        char type[32];

        if (!next || next > end) {
            next = end;
        }
        if (sscanf(view, " %" SCNx64 "-%" SCNx64 " (prio %*d, %31[^)])",
                   &first, &last, type) == 3 &&
            address >= first && address <= last) {
            g_assert_cmpstr(type, ==, "ram");
            return;
        }
        view = next + (next < end);
    }
    g_assert_not_reached();
}

static QTestState *crime_start_with_carrier(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -object memory-backend-ram,id=fit,size=1G "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0],eight-128m-banks=on,"
        "decoded-carrier=" CRIME_CARRIER_PATH ",decoded-base=0x100000000");

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static QTestState *crime_start_with_carrier_approx(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-S -object memory-backend-ram,id=fit,size=1G "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0],eight-128m-banks=on,"
        "reset-low-ram-approx=on,decoded-carrier=" CRIME_CARRIER_PATH
        ",decoded-base=0x100000000");

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static void crime_assert_carrier_properties(QTestState *s)
{
    QDict *reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,"
        "'property':'decoded-carrier'}}", CRIME_PATH);

    g_assert_cmpstr(qdict_get_str(reply, "return"), ==, CRIME_CARRIER_PATH);
    qobject_unref(reply);
    reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,"
        "'property':'decoded-base'}}", CRIME_PATH);
    g_assert_cmphex(qdict_get_uint(reply, "return"), ==, CRIME_CARRIER_BASE);
    qobject_unref(reply);
}

static void crime_assert_carrier_properties_locked(QTestState *s)
{
    QDict *reply = qtest_qmp(s,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'decoded-base','value':8589934592}}", CRIME_PATH);

    g_assert_nonnull(qdict_get_qdict(reply, "error"));
    qobject_unref(reply);
    reply = qtest_qmp(s,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'decoded-carrier','value':null}}", CRIME_PATH);
    g_assert_nonnull(qdict_get_qdict(reply, "error"));
    qobject_unref(reply);
    crime_assert_carrier_properties(s);
}

static void crime_program_banks(QTestState *s)
{
    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(s, CRIME_BANK(bank), 0x100 | (bank << 2));
    }
}

static void mace(QTestState *s, unsigned source, bool level)
{
    qtest_set_irq_in(s, CRIME_PATH, "mace", source, level);
}

static void assert_cpu_ip(QTestState *s, unsigned expected)
{
    for (unsigned output = 0; output < 5; output++) {
        g_assert_cmpint(qtest_get_irq(s, output), ==,
                        !!(expected & (1U << output)));
    }
}

static void test_cpu_little_endian(void)
{
    QTestState *s = crime_start("-global sgi-crime.cpu-big-endian=off");

    /* Bit 8 reads 0 for a little-endian CPU and stays read-only. */
    g_assert_cmphex(qtest_readq(s, CRIME_CONTROL), ==, 0x20);
    qtest_writeq(s, CRIME_CONTROL, BIT64(8) | 0x20);
    g_assert_cmphex(qtest_readq(s, CRIME_CONTROL), ==, 0x20);
    qtest_quit(s);
}

static void test_reset_and_access(void)
{
    QTestState *s = crime_start("");
    uint64_t value;
    uint32_t narrow;

    g_assert_cmphex(qtest_readq(s, CRIME_ID), ==, 0xb1);
    g_assert_cmphex(qtest_readq(s, CRIME_CONTROL), ==, 0x120);
    g_assert_cmphex(qtest_readq(s, CRIME_ENABLE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_SOFTWARE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_CONTROL), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_CPU_ERROR_STATUS), ==, 0);
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
        /* The flat profile has no decoder to program. */
        qtest_writeq(s, CRIME_BANK(bank), 0x100 | bank);
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
    }
    /* Doubleword registers: narrow reads see their lane, stores are lost. */
    g_assert_cmpuint(memtx_readl(s, CRIME_ID, &narrow), ==, MEMTX_OK);
    g_assert_cmphex(narrow, ==, 0);
    value = UINT64_MAX;
    g_assert_cmpuint(memtx_readq(s, CRIME_ID + 4, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    g_assert_cmpuint(memtx_writel(s, CRIME_ENABLE, 1U << 4), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(s, CRIME_ENABLE + 4, BIT64(4)),
                     ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_ENABLE), ==, 0);
    qtest_writeq(s, CRIME_HARDWARE, BIT64(32));
    /* Unimplemented offsets read zero and drop stores. */
    value = UINT64_MAX;
    g_assert_cmpuint(memtx_readq(s, CRIME_BASE + 0x100, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    g_assert_cmpuint(memtx_writeq(s, CRIME_BASE + 0x100, 1), ==, MEMTX_OK);
    qtest_quit(s);
}

static void test_control_and_memory_registers(void)
{
    static const char *const profiles[] = { "1.5", "legacy-software" };

    for (unsigned i = 0; i < ARRAY_SIZE(profiles); i++) {
        g_autofree char *extra =
            g_strdup_printf("-global sgi-crime.crime-profile=%s", profiles[i]);
        QTestState *s = crime_start(extra);

        qtest_writeq(s, CRIME_CONTROL, 0x30e0);
        g_assert_cmphex(qtest_readq(s, CRIME_CONTROL), ==, 0x31e0);
        qtest_writeq(s, CRIME_MEMORY_CONTROL, UINT64_MAX);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_CONTROL), ==, 3);
        qtest_writeq(s, CRIME_BASE + 0x248, UINT64_MAX);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x248), ==, 0x7ff);
        qtest_writeq(s, CRIME_BASE + 0x270, 0x1a5);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x270), ==, 0xa5);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x260), ==, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x268), ==, 0);
        qtest_system_reset(s);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_CONTROL), ==, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x248), ==, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x270), ==, 0);
        qtest_quit(s);
    }
}

/* Only IP4 and IP5 carry SOFT0 and SOFT1; the rest emulate their source. */
static void test_software_emulation(void)
{
    QTestState *s = crime_start("");

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    qtest_writeq(s, CRIME_SOFTWARE, UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, CRIME_SOFTWARE), ==, 0xf1ffffff);
    g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, 0xf1ffffff);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, 0);
    qtest_writeq(s, CRIME_ENABLE, BIT64(7));
    assert_cpu_ip(s, 1U << 4);
    qtest_writeq(s, CRIME_ENABLE, BIT64(16));
    assert_cpu_ip(s, 1U << 1);
    qtest_writeq(s, CRIME_HARDWARE, 0);
    assert_cpu_ip(s, 1U << 1);
    qtest_writeq(s, CRIME_SOFTWARE, 0);
    assert_cpu_ip(s, 0);
    qtest_quit(s);
}

#define CRIME_WATCHDOG (CRIME_BASE + 0x30)
/* Watchdog counts and the first timeout flag at bit 20. */
#define WATCHDOG_HZ (66666666 / 64)
#define WATCHDOG_FLAG (1U << 20)
#define MS 1000000LL

static void test_watchdog(void)
{
    QTestState *s = crime_start("");
    uint64_t held;

    /* The virtual clock's timers run only while the machine does. */
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    /* Disabled, it does not count. */
    qtest_clock_step(s, 2000 * MS);
    g_assert_cmphex(qtest_readq(s, CRIME_WATCHDOG), ==, 0);
    qtest_writeq(s, CRIME_CONTROL, 0x220);
    qtest_clock_step(s, 400 * MS);
    held = qtest_readq(s, CRIME_WATCHDOG);
    g_assert_cmpuint(held, >=, WATCHDOG_HZ * 2 / 5 - 2);
    g_assert_cmpuint(held, <=, WATCHDOG_HZ * 2 / 5 + 2);
    qtest_clock_step(s, 200 * MS);
    held = qtest_readq(s, CRIME_WATCHDOG);
    g_assert_cmphex(held & WATCHDOG_FLAG, ==, WATCHDOG_FLAG);
    /* The count restarted at the first timeout. */
    g_assert_cmpuint(held ^ WATCHDOG_FLAG, <, WATCHDOG_HZ / 5);
    /* Writing zero services it. */
    qtest_writeq(s, CRIME_WATCHDOG, 0);
    qtest_clock_step(s, 900 * MS);
    qtest_writeq(s, CRIME_CONTROL, 0x20);
    held = qtest_readq(s, CRIME_WATCHDOG);
    qtest_clock_step(s, 2000 * MS);
    g_assert_cmphex(qtest_readq(s, CRIME_WATCHDOG), ==, held);
    /* About 100 ms of counting remain. */
    qtest_writeq(s, CRIME_CONTROL, 0x220);
    qtest_clock_step(s, 200 * MS);
    qtest_qmp_eventwait(s, "WATCHDOG");
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmphex(qtest_readq(s, CRIME_WATCHDOG), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_CONTROL), ==, 0x120);
    qtest_quit(s);
}

static void test_error_interrupts(void)
{
    QTestState *s = crime_start_populated();
    uint8_t byte;

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    qtest_writeq(s, CRIME_ENABLE, BIT64(20) | BIT64(21));
    /* The reset bank controls decode only the first 256 MiB. */
    g_assert_cmpint(memtx_writeb(s, CRIME_FULL_RAM + 0x30000000, 1),
                    !=, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==,
                    BIT64(26) | BIT64(18));
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(21));
    assert_cpu_ip(s, 1U << 4);
    qtest_writeq(s, CRIME_HARDWARE, 0);
    assert_cpu_ip(s, 1U << 4);
    qtest_writeq(s, CRIME_MEMORY_ERROR_STATUS, 0);
    assert_cpu_ip(s, 0);
    g_assert_cmpint(memtx_readb(s, CRIME_FULL_RAM + 0x30000000, &byte),
                    !=, MEMTX_OK);
    assert_cpu_ip(s, 1U << 4);
    qtest_writeq(s, CRIME_MEMORY_ERROR_STATUS, 0);
    qtest_writeq(s, CRIME_BASE + 0x4048, 4);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(20));
    assert_cpu_ip(s, 1U << 4);
    qtest_writeq(s, CRIME_BASE + 0x4048, 0);
    assert_cpu_ip(s, 0);
    qtest_quit(s);
}

/* A monitor read is not the guest's: it must leave no error behind. */
static void test_monitor_read_no_error(void)
{
    const uint64_t miss = CRIME_FULL_RAM + 0x30000000;
    const uint64_t places[] = { miss, 0x300000000ULL };
    QTestState *s = crime_start_populated();
    uint8_t byte;

    for (unsigned i = 0; i < ARRAY_SIZE(places); i++) {
        g_autofree char *reply =
            qtest_hmp(s, "xp/1wx 0x%" PRIx64, places[i]);

        g_assert_nonnull(strstr(reply, "Cannot access memory"));
    }
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_CPU_ERROR_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, 0);
    g_assert_cmpint(memtx_readb(s, miss, &byte), !=, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(21));
    qtest_quit(s);
}

/* Past the fitted RAM's last view, then the range from 0x300000000. */
static void test_unclaimed_address(void)
{
    static const uint64_t places[] = {
        CRIME_NO_ECC_REPEAT + CRIME_FITTED_RAM, 0xfffffff8ULL,
        0x300000000ULL, 0xfffffffff8ULL,
    };
    QTestState *s = crime_start_with_ram("");
    uint8_t byte;

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    qtest_writeq(s, CRIME_ENABLE, BIT64(20));
    for (unsigned i = 0; i < ARRAY_SIZE(places); i++) {
        g_assert_cmpint(i & 1 ? memtx_writeb(s, places[i], 1) :
                        memtx_readb(s, places[i], &byte), !=, MEMTX_OK);
        g_assert_cmphex(qtest_readq(s, CRIME_CPU_ERROR_STATUS), ==, 4);
        g_assert_cmphex(qtest_readq(s, CRIME_BASE + 0x40), ==,
                        (places[i] >> 2) & UINT32_MAX);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(20));
        assert_cpu_ip(s, 1U << 4);
        qtest_writeq(s, CRIME_CPU_ERROR_STATUS, 0);
        assert_cpu_ip(s, 0);
    }
    qtest_quit(s);
}

/* PROM and diagnostics load each bank control as two words. */
static void test_bank_control_words(void)
{
    static const char *const profiles[] = { "1.5", "legacy-software" };

    for (unsigned p = 0; p < ARRAY_SIZE(profiles); p++) {
        g_autofree char *extra =
            g_strdup_printf("-global sgi-crime.crime-profile=%s",
                            profiles[p]);
        QTestState *s = crime_start_populated_options(false, extra);

        qtest_writeq(s, CRIME_BANK(3), 0x11c);
        g_assert_cmphex(qtest_readl(s, CRIME_BANK(3)), ==, 0);
        g_assert_cmphex(qtest_readl(s, CRIME_BANK(3) + 4), ==, 0x11c);
        qtest_quit(s);
    }
}

/* Narrow and unaligned renderer accesses must not stop the machine. */
static void test_renderer_narrow(void)
{
    static const char *const configs[] = {
        "functional-memory-transfer=on,crime-profile=1.5",
        "functional-memory-transfer=on,crime-profile=legacy-software",
#ifdef CONFIG_HAVE_SGI_GPU
        "functional-memory-transfer=on,crime-profile=legacy-software,"
        "x-engine=iris",
#endif
    };
    /* Offsets in the renderer window: narrow or unaligned, every one. */
    static const struct {
        unsigned offset, width;
    } ignored[] = {
        { 0x3000, 1 }, { 0x3000, 2 }, { 0x3001, 4 }, { 0x281c, 8 },
        { 0x3804, 8 }, { 0x03fc, 8 }, { 0x27ff, 2 }, { 0x37ff, 2 },
        { 0x16ff, 4 }, { 0x2fff, 8 }, { 0x3fff, 8 }, { 0x287f, 4 },
        { 0x03ff, 2 }, { 0x4fff, 2 }, { 0x3010, 1 }, { 0x3010, 2 },
        { 0x3011, 4 }, { 0x300f, 2 }, { 0x300c, 8 }, { 0x2099, 4 },
        { 0x209c, 1 }, { 0x3810, 1 }, { 0x3810, 2 }, { 0x3811, 4 },
        { 0x380c, 8 }, { 0x16e0, 1 }, { 0x16e0, 2 }, { 0x16e1, 8 },
        { 0x16e4, 8 }, { 0x16dc, 8 }, { 0x16f9, 8 },
    };

    for (unsigned c = 0; c < ARRAY_SIZE(configs); c++) {
        bool iris = strstr(configs[c], "x-engine=iris");
        QTestState *s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
            "-S -object memory-backend-ram,id=fit,size=64M "
            "-device sgi-crime,id=crime,interface-revision=1,"
            "ram=/objects/fit/fit[0],%s %s", configs[c],
            iris ? "-device sgi-ram-fixture,id=f,ram=/objects/fit/fit[0]" : "");
        uint64_t window = CRIME_BASE + 0x01000000ULL;
        uint64_t tlb = window + (iris ? 0x1000 : 0x1700);
        uint64_t cause;

        qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
        qtest_qmp_assert_success(s, "{'execute':'cont'}");
        qtest_writeq(s, tlb, 0x8000000380000009ULL);
        if (!iris) {
            qtest_writel(s, window + 0x3000, 0x91234500);
        }
        cause = qtest_readq(s, CRIME_STATUS);
        for (unsigned i = 0; i < ARRAY_SIZE(ignored); i++) {
            uint64_t value = 1;

            g_assert_cmpint(memtx_write(s, window + ignored[i].offset,
                                        UINT64_MAX, ignored[i].width),
                            ==, MEMTX_OK);
            g_assert_cmpint(memtx_read(s, window + ignored[i].offset,
                                       &value, ignored[i].width),
                            ==, MEMTX_OK);
            g_assert_cmphex(value, ==, 0);
        }
        g_assert_cmphex(qtest_readq(s, tlb), ==, 0x8000000380000009ULL);
        if (!iris) {
            g_assert_cmphex(qtest_readl(s, window + 0x3000), ==, 0x91234500);
        }
        g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, cause);
        {
            g_autoptr(QDict) reply =
                qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");

            g_assert_cmpstr(qdict_get_str(reply, "status"), ==, "running");
        }
        qtest_quit(s);
    }
}

static void test_cold_reset(void)
{
    QTestState *s = crime_start("");

    g_assert_cmpuint(memtx_writeq(s, CRIME_ENABLE, BIT64(4)), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(s, CRIME_SOFTWARE, BIT64(28)), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_SOFTWARE), ==, BIT64(28));
    g_assert_cmpuint(memtx_writeq(s, CRIME_CONTROL, BIT64(11)), ==, MEMTX_OK);
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmphex(qtest_readq(s, CRIME_ENABLE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_SOFTWARE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_CONTROL), ==, 0x120);
    qtest_quit(s);
}

static void test_cold_reset_no_reboot(void)
{
    QTestState *s = crime_start("-no-reboot -no-shutdown");
    g_autoptr(QDict) event = NULL;

    g_assert_cmpuint(memtx_writeq(s, CRIME_CONTROL, BIT64(11)), ==, MEMTX_OK);
    event = qtest_qmp_eventwait_ref(s, "SHUTDOWN");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(event, "data"), "reason"),
                    ==, "guest-reset");
    qtest_quit(s);
}

/* The register block takes doublewords only, so a narrow store is dropped. */
static void test_cold_reset_narrow(void)
{
    QTestState *s = crime_start("-no-reboot -no-shutdown");
    g_autoptr(QDict) status = NULL;

    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    g_assert_cmpuint(memtx_writel(s, CRIME_CONTROL, BIT64(11)), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(s, CRIME_CONTROL + 4, BIT64(11)),
                     ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(s, CRIME_CONTROL + 4, BIT64(11)),
                     ==, MEMTX_OK);
    status = qtest_qmp(s, "{'execute':'query-status'}");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(status, "return"),
                                  "status"), ==, "running");
    qtest_quit(s);
}

static void test_prom_id_word(void)
{
    static const uint64_t other_words[] = {
        CRIME_ID, CRIME_CONTROL, CRIME_STATUS, CRIME_TIMER,
        CRIME_BASE + 0x40,
    };
    g_autofree char *directory = g_dir_make_tmp("crime-lane-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(directory, "log", NULL);
    g_autofree char *logging = g_strdup_printf("-d unimp -D %s", path);
    g_autofree char *contents = NULL;
    QTestState *s = crime_start("");
    g_autoptr(QDict) default_property = NULL;
    g_autoptr(QDict) selected_property = NULL;
    uint8_t byte;
    uint16_t half;
    uint32_t word;
    uint64_t wide;

    /* The PROM's ID load works without the option. */
    g_assert_cmpint(memtx_readl(s, CRIME_ID_LOW, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xb1);
    g_assert_cmphex(qtest_readq(s, CRIME_ID), ==, 0xb1);
    qtest_writeq(s, CRIME_TIMER, 0x12345678);
    g_assert_cmpint(memtx_readl(s, CRIME_TIMER + 4, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0x12345678);
    default_property = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,"
        "'property':'prom-id-word'}}", CRIME_PATH);
    g_assert_nonnull(qdict_get(default_property, "return"));
    g_assert_false(qdict_get_bool(default_property, "return"));
    qtest_system_reset(s);
    g_assert_cmpint(memtx_readl(s, CRIME_ID_LOW, &word), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_ID), ==, 0xb1);
    qtest_quit(s);

    s = crime_start(logging);
    g_assert_cmpint(memtx_readl(s, CRIME_ID, &word), ==, MEMTX_OK);
    qtest_quit(s);
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_nonnull(strstr(contents, "answered from its lane"));
    g_unlink(path);
    g_rmdir(directory);

    s = crime_start_id_word_lane();
    selected_property = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,"
        "'property':'prom-id-word'}}", CRIME_PATH);
    g_assert_nonnull(qdict_get(selected_property, "return"));
    g_assert_true(qdict_get_bool(selected_property, "return"));
    g_assert_cmpint(memtx_readl(s, CRIME_ID_LOW, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xb1);
    g_assert_cmphex(qtest_readq(s, CRIME_ID), ==, 0xb1);
    for (unsigned i = 0; i < ARRAY_SIZE(other_words); i++) {
        uint64_t whole = qtest_readq(s, other_words[i]);

        g_assert_cmpint(memtx_readl(s, other_words[i], &word),
                        ==, MEMTX_OK);
        g_assert_cmphex(word, ==, whole >> 32);
    }
    g_assert_cmpint(memtx_readb(s, CRIME_ID + 7, &byte), ==, MEMTX_OK);
    g_assert_cmphex(byte, ==, 0xb1);
    g_assert_cmpint(memtx_readw(s, CRIME_ID + 6, &half), ==, MEMTX_OK);
    g_assert_cmphex(half, ==, 0xb1);
    wide = UINT64_MAX;
    g_assert_cmpint(memtx_readq(s, CRIME_ID_LOW, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, 0);
    g_assert_cmpint(memtx_readl(s, CRIME_ID_LOW + 1, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0);
    /* Stores to the read-only ID, of any width, are dropped. */
    g_assert_cmpint(memtx_writel(s, CRIME_ID_LOW, 0xa1), ==, MEMTX_OK);
    g_assert_cmpint(memtx_writeq(s, CRIME_ID, 0xa1), ==, MEMTX_OK);
    g_assert_cmpint(memtx_readl(s, CRIME_ID_LOW, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xb1);
    g_assert_cmphex(qtest_readq(s, CRIME_ID), ==, 0xb1);
    qtest_system_reset(s);
    g_assert_cmpint(memtx_readl(s, CRIME_ID_LOW, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0xb1);
    g_assert_cmphex(qtest_readq(s, CRIME_ID), ==, 0xb1);
    qtest_quit(s);
}

static void test_timer_counter(void)
{
    QTestState *s = crime_start("");

    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0);
    g_assert_cmpuint(memtx_writeq(s, CRIME_TIMER, 0), ==, MEMTX_OK);
    g_usleep(20000);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0);
    qtest_clock_step(s, 1000000000);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 66666666);

    qtest_writeq(s, CRIME_TIMER, 0x12345678);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0x12345678);
    qtest_clock_step(s, 15);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0x12345678);
    qtest_clock_step(s, 1);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0x12345679);

    qtest_writeq(s, CRIME_TIMER, 0xfffffffe);
    qtest_clock_step(s, 15);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0xfffffffe);
    qtest_clock_step(s, 1);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0xffffffff);
    qtest_clock_step(s, 15);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0);

    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 0);
    qtest_clock_step(s, 1000000000);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 66666666);
    qtest_quit(s);
}

static void test_timer_invalid_access(void)
{
    QTestState *s = crime_start("");
    uint8_t byte;
    uint16_t half;
    uint32_t word;
    uint64_t wide;

    qtest_writeq(s, CRIME_TIMER, 0x100);
    g_assert_cmpuint(memtx_readb(s, CRIME_TIMER + 6, &byte), ==, MEMTX_OK);
    g_assert_cmphex(byte, ==, 1);
    g_assert_cmpuint(memtx_readw(s, CRIME_TIMER + 6, &half), ==, MEMTX_OK);
    g_assert_cmphex(half, ==, 0x100);
    g_assert_cmpuint(memtx_readl(s, CRIME_TIMER, &word), ==, MEMTX_OK);
    g_assert_cmphex(word, ==, 0);
    g_assert_cmpuint(memtx_readq(s, CRIME_TIMER + 4, &wide), ==, MEMTX_OK);
    g_assert_cmphex(wide, ==, 0);
    g_assert_cmpuint(memtx_writeb(s, CRIME_TIMER, 0), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writew(s, CRIME_TIMER, 0), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writel(s, CRIME_TIMER, 0), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(s, CRIME_TIMER + 4, 0), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(s, CRIME_TIMER + 0x10, 0), ==, MEMTX_OK);
    qtest_clock_step(s, 1000000000);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 66666922);
    /* The counter is 32 bits wide. */
    qtest_writeq(s, CRIME_TIMER, BIT64(32) | 4);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 4);
    qtest_quit(s);
}

static void test_timer_no_irq(void)
{
    QTestState *s = crime_start("");

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    qtest_writeq(s, CRIME_ENABLE, BIT64(5));
    qtest_writeq(s, CRIME_TIMER, 0xfffffffe);
    qtest_clock_step(s, 1000000000);
    g_assert_cmphex(qtest_readq(s, CRIME_TIMER), ==, 66666664);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, 0);
    assert_cpu_ip(s, 0);
    qtest_quit(s);
}

static void test_mace_level_routing(void)
{
    const struct {
        unsigned source;
        unsigned output;
    } cases[] = {
        { 0, 1 }, /* IP3 */
        { 1, 1 },
        { 2, 1 },
        { 3, 0 }, /* IP2 */
        { 4, 0 }, /* IP2 */
        { 5, 0 },
        { 8, 1 }, /* IP3 */
        { 9, 1 },
        { 10, 1 },
        { 11, 1 },
        { 12, 1 },
        { 13, 1 },
        { 14, 1 },
        { 15, 1 },
        { 6, 3 }, /* IP5 */
        { 7, 4 }, /* IP6 */
    };
    QTestState *s = crime_start("");

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        uint64_t bit = BIT64(cases[i].source);

        mace(s, cases[i].source, true);
        g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, bit);
        g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, bit);
        assert_cpu_ip(s, 0);
        qtest_writeq(s, CRIME_ENABLE, bit);
        assert_cpu_ip(s, 1U << cases[i].output);
        qtest_writeq(s, CRIME_ENABLE, 0);
        assert_cpu_ip(s, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, bit);
        mace(s, cases[i].source, false);
        g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, 0);
    }
    qtest_writeq(s, CRIME_ENABLE, BIT64(8) | BIT64(9));
    mace(s, 8, true);
    mace(s, 9, true);
    assert_cpu_ip(s, 1U << 1);
    mace(s, 8, false);
    assert_cpu_ip(s, 1U << 1);
    mace(s, 9, false);
    assert_cpu_ip(s, 0);
    qtest_quit(s);
}

static void test_vice_interrupt(void)
{
    static const char *const profiles[] = { "1.5", "legacy-software" };

    for (unsigned i = 0; i < ARRAY_SIZE(profiles); i++) {
        g_autofree char *extra =
            g_strdup_printf("-global sgi-crime.crime-profile=%s", profiles[i]);
        QTestState *s = crime_start(extra);

        qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
        qtest_set_irq_in(s, CRIME_PATH, "vice", 0, 1);
        g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(31));
        g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, BIT64(31));
        assert_cpu_ip(s, 0);
        qtest_writeq(s, CRIME_ENABLE, BIT64(31));
        assert_cpu_ip(s, 1U << 0);
        /* Software cannot clear it, and it falls with the pin. */
        qtest_writeq(s, CRIME_HARDWARE, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(31));
        qtest_set_irq_in(s, CRIME_PATH, "vice", 0, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==, 0);
        assert_cpu_ip(s, 0);
        qtest_quit(s);
    }
}

static void test_software_interrupts(void)
{
    QTestState *s = crime_start("");

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    qtest_writeq(s, CRIME_SOFTWARE, BIT64(28) | BIT64(29));
    g_assert_cmphex(qtest_readq(s, CRIME_STATUS), ==,
                    BIT64(28) | BIT64(29));
    assert_cpu_ip(s, 0);
    qtest_writeq(s, CRIME_ENABLE, BIT64(28) | BIT64(29));
    assert_cpu_ip(s, (1U << 2) | (1U << 3));
    qtest_writeq(s, CRIME_SOFTWARE, BIT64(29));
    assert_cpu_ip(s, 1U << 3);
    qtest_writeq(s, CRIME_SOFTWARE, 0);
    assert_cpu_ip(s, 0);
    qtest_quit(s);
}

static void test_reset_pending_irq(void)
{
    QTestState *s = crime_start("");

    qtest_irq_intercept_out_named(s, CRIME_PATH, "cpu-ip");
    qtest_writeq(s, CRIME_ENABLE, BIT64(4) | BIT64(28));
    qtest_writeq(s, CRIME_SOFTWARE, BIT64(28));
    mace(s, 4, true);
    assert_cpu_ip(s, (1U << 0) | (1U << 2));
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, CRIME_ENABLE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_SOFTWARE), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, BIT64(4));
    assert_cpu_ip(s, 0);
    mace(s, 4, false);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, 0);
    qtest_quit(s);
}

static void test_pending_irq_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("crime-irq-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = crime_start("");
    to = crime_start("-incoming defer");
    qtest_irq_intercept_out_named(to, CRIME_PATH, "cpu-ip");
    qtest_writeq(from, CRIME_ENABLE, BIT64(4) | BIT64(29));
    qtest_writeq(from, CRIME_SOFTWARE, BIT64(29));
    mace(from, 4, true);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    /* The load drives the lines; a read away from CRIME delivers them. */
    qtest_readb(to, 0);
    assert_cpu_ip(to, (1U << 0) | (1U << 3));
    g_assert_cmphex(qtest_readq(to, CRIME_HARDWARE), ==, BIT64(4));
    g_assert_cmphex(qtest_readq(to, CRIME_SOFTWARE), ==, BIT64(29));
    assert_cpu_ip(to, (1U << 0) | (1U << 3));
    mace(to, 4, false);
    assert_cpu_ip(to, 1U << 3);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(directory);
}

#define SYSTEM_STATE_MACHINE \
    "functional-memory-transfer=on,crime-profile=legacy-software"

static QTestState *system_state_start(const char *extra)
{
    QTestState *s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 -S "
        "-action watchdog=none "
        "-object memory-backend-ram,id=fit,size=64M "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "ram=/objects/fit/fit[0]," SYSTEM_STATE_MACHINE " %s", extra);

    qtest_sysbus_mmio_map(s, CRIME_PATH, 0, CRIME_BASE);
    return s;
}

static void system_state_migrate(QTestState *from, QTestState *to)
{
    g_autofree char *directory =
        g_dir_make_tmp("crime-system-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(directory, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);

    sgi_migrate_stopped(from, uri);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(to, "completed");
    g_unlink(path);
    g_rmdir(directory);
}

static bool watchdog_fired(QTestState *s)
{
    QDict *event;

    /* A reply read from the socket queues the events sent before it. */
    qobject_unref(qtest_qmp(s, "{'execute':'query-status'}"));
    event = qtest_qmp_event_ref(s, "WATCHDOG");
    qobject_unref(event);
    return event;
}

/* The watchdog, refresh and buffer control registers cross a snapshot. */
static void test_system_state_migration(void)
{
    QTestState *from = system_state_start("");
    QTestState *to = system_state_start("-incoming defer");

    qtest_writeq(from, CRIME_WATCHDOG, WATCHDOG_FLAG | 0x1234);
    qtest_writeq(from, CRIME_BASE + 0x248, 0x5a5);
    qtest_writel(from, CRIME_BASE + 0x01000400, 0);
    g_assert_cmphex(qtest_readq(from, CRIME_HARDWARE), ==, 0x0b400000);
    system_state_migrate(from, to);
    g_assert_cmphex(qtest_readq(to, CRIME_WATCHDOG), ==,
                    WATCHDOG_FLAG | 0x1234);
    g_assert_cmphex(qtest_readq(to, CRIME_BASE + 0x248), ==, 0x5a5);
    g_assert_cmphex(qtest_readq(to, CRIME_HARDWARE), ==, 0x0b400000);
    qtest_quit(from);
    qtest_quit(to);
}

/*
 * Saving an expired watchdog leaves the source alone; the destination,
 * which reads nothing here, takes the timeout with its own timer.
 */
static void test_watchdog_migration(void)
{
    QTestState *from = system_state_start("");
    QTestState *to = system_state_start("-incoming defer");

    qtest_writeq(from, CRIME_CONTROL, 0x200);
    qtest_writeq(from, CRIME_WATCHDOG, WATCHDOG_FLAG | 0x80000);
    system_state_migrate(from, to);
    g_assert_false(watchdog_fired(from));
    qtest_qmp_assert_success(to, "{'execute':'cont'}");
    qtest_clock_step(to, 5 * MS);
    g_assert_true(watchdog_fired(to));
    qtest_quit(from);
    qtest_quit(to);
}

/* The system subsection refuses values no register can hold. */
static void test_system_state_refused(void)
{
    const char name[] = "sgi-crime/system";
    /* control, refresh and watchdog, after the version word. */
    static const unsigned fields[] = { 0, 2, 4 };

    for (unsigned i = 0; i < ARRAY_SIZE(fields); i++) {
        g_autofree char *directory =
            g_dir_make_tmp("crime-system-XXXXXX", NULL);
        g_autofree char *path = g_build_filename(directory, "state", NULL);
        g_autofree char *uri = g_strdup_printf("file:%s", path);
        g_autofree char *stream = NULL;
        QTestState *from = system_state_start("");
        QTestState *to = system_state_start("-incoming defer");
        int64_t until = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;
        char *state;
        gsize size;

        sgi_migrate_stopped(from, uri);
        g_assert_true(g_file_get_contents(path, &stream, &size, NULL));
        state = memmem(stream, size, name, sizeof(name) - 1);
        g_assert_nonnull(state);
        stw_be_p(state + sizeof(name) - 1 + 4 + fields[i], 0xffff);
        g_assert_true(g_file_set_contents(path, stream, size, NULL));
        qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
            "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
        for (bool failed = false; !failed;) {
            g_autoptr(QDict) info =
                qtest_qmp_assert_success_ref(to,
                                             "{'execute':'query-migrate'}");
            const char *status = qdict_get_str(info, "status");

            g_assert_cmpstr(status, !=, "completed");
            g_assert_cmpint(g_get_monotonic_time(), <, until);
            failed = !strcmp(status, "failed");
        }
        qtest_quit(from);
        qtest_quit(to);
        g_unlink(path);
        g_rmdir(directory);
    }
}

/*
 * A stream the device's last check rejects, on the memory error address,
 * leaves the registers the system and bank subsections carry alone.
 */
static void test_refused_stream_keeps_registers(void)
{
    static const uint64_t registers[] = {
        CRIME_CONTROL, CRIME_BASE + 0x248, CRIME_BANK(1),
    };
    const char name[] = "sgi-crime/profile";
    g_autofree char *directory =
        g_dir_make_tmp("crime-refused-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(directory, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *stream = NULL;
    QTestState *from = crime_start_populated();
    QTestState *to = crime_start_populated_options(false, "-incoming defer");
    int64_t until = g_get_monotonic_time() + 120 * G_USEC_PER_SEC;
    uint64_t before[ARRAY_SIZE(registers)];
    gsize size;
    char *state;

    qtest_writeq(from, CRIME_CONTROL, 0x100);
    qtest_writeq(from, CRIME_BASE + 0x248, 0x111);
    qtest_writeq(from, CRIME_BANK(1), 0x104);
    qtest_writeq(to, CRIME_CONTROL, 0x200);
    qtest_writeq(to, CRIME_BASE + 0x248, 0x222);
    qtest_writeq(to, CRIME_BANK(1), 0x108);
    for (unsigned i = 0; i < ARRAY_SIZE(registers); i++) {
        before[i] = qtest_readq(to, registers[i]);
        g_assert_cmphex(qtest_readq(from, registers[i]), !=, before[i]);
    }
    sgi_migrate_stopped(from, uri);
    g_assert_true(g_file_get_contents(path, &stream, &size, NULL));
    state = memmem(stream, size, name, sizeof(name) - 1);
    g_assert_nonnull(state);
    stl_be_p(state + sizeof(name) - 1 + 4 + 27, 1);
    g_assert_true(g_file_set_contents(path, stream, size, NULL));
    qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
        "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
    for (bool failed = false; !failed;) {
        g_autoptr(QDict) info =
            qtest_qmp_assert_success_ref(to, "{'execute':'query-migrate'}");
        const char *status = qdict_get_str(info, "status");

        g_assert_cmpstr(status, !=, "completed");
        g_assert_cmpint(g_get_monotonic_time(), <, until);
        failed = !strcmp(status, "failed");
    }
    for (unsigned i = 0; i < ARRAY_SIZE(registers); i++) {
        g_assert_cmphex(qtest_readq(to, registers[i]), ==, before[i]);
    }
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(path);
    g_rmdir(directory);
}

/* A value the destination cannot hold, patched into one section. */
static void assert_stream_refused(const char *name, unsigned offset,
                                  const uint8_t *bytes, unsigned length)
{
    g_autofree char *directory =
        g_dir_make_tmp("crime-value-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(directory, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *stream = NULL;
    QTestState *from = crime_start_populated();
    QTestState *to = crime_start_populated_options(false, "-incoming defer");
    int64_t until = g_get_monotonic_time() + 120 * G_USEC_PER_SEC;
    gsize size;
    char *state;

    sgi_migrate_stopped(from, uri);
    g_assert_true(g_file_get_contents(path, &stream, &size, NULL));
    state = memmem(stream, size, name, strlen(name));
    g_assert_nonnull(state);
    memcpy(state + strlen(name) + 4 + offset, bytes, length);
    g_assert_true(g_file_set_contents(path, stream, size, NULL));
    qtest_qmp_assert_success(to, "{'execute':'migrate-incoming',"
        "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
    for (bool failed = false; !failed;) {
        g_autoptr(QDict) info =
            qtest_qmp_assert_success_ref(to, "{'execute':'query-migrate'}");
        const char *status = qdict_get_str(info, "status");

        g_assert_cmpstr(status, !=, "completed");
        g_assert_cmpint(g_get_monotonic_time(), <, until);
        failed = !strcmp(status, "failed");
    }
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(path);
    g_rmdir(directory);
}

static void test_stream_values_refused(void)
{
    static const uint8_t one[] = { 1 };
    static const uint8_t wide[] = { 0, 0, 0, 1, 0, 0, 0, 0 };

    /* After eight bank words: reset RAM this machine does not have. */
    assert_stream_refused("sgi-crime/banks", 16, one, sizeof(one));
    /* After three bytes and two words: a 33-bit CPU error address. */
    assert_stream_refused("sgi-crime/profile", 11, wide, sizeof(wide));
}

/* A kernel's sign-extended mask is not logged; other upper bits are. */
static void test_mask_log(void)
{
    g_autofree char *directory = g_dir_make_tmp("crime-mask-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(directory, "log", NULL);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", path);
    g_autofree char *contents = NULL;
    QTestState *s = crime_start(extra);

    qtest_writeq(s, CRIME_ENABLE, 0xffffffff80000010ULL);
    qtest_writeq(s, CRIME_ENABLE, 0x10);
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_null(strstr(contents, "interrupt-mask upper bits"));
    g_clear_pointer(&contents, g_free);
    qtest_writeq(s, CRIME_ENABLE, 0x100000010ULL);
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_assert_nonnull(strstr(contents, "interrupt-mask upper bits"));
    g_clear_pointer(&contents, g_free);

    /* Each upper word is logged once, whatever is written between. */
    qtest_writeq(s, CRIME_ENABLE, 0x2800000000ULL);
    qtest_writeq(s, CRIME_ENABLE, 0);
    qtest_writeq(s, CRIME_ENABLE, 0x2800000000ULL);
    qtest_writeq(s, CRIME_ENABLE, 0x100000010ULL);
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    {
        g_auto(GStrv) parts = g_strsplit(contents, "upper bits ", -1);

        g_assert_cmpuint(g_strv_length(parts), ==, 3);
    }
    qtest_quit(s);
    g_unlink(path);
    g_rmdir(directory);
}

static void test_timer_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("crime-timer-XXXXXX",
                                                  &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = crime_start("");
    to = crime_start("-incoming defer");
    qtest_irq_intercept_out_named(to, CRIME_PATH, "cpu-ip");
    qtest_writeq(from, CRIME_ENABLE, BIT64(4) | BIT64(29));
    qtest_writeq(from, CRIME_SOFTWARE, BIT64(29));
    mace(from, 4, true);
    qtest_writeq(from, CRIME_TIMER, 0x100);
    qtest_clock_step(from, 16);
    g_assert_cmphex(qtest_readq(from, CRIME_TIMER), ==, 0x101);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, CRIME_TIMER), ==, 0x101);
    qtest_clock_step(to, 15);
    g_assert_cmphex(qtest_readq(to, CRIME_TIMER), ==, 0x102);
    g_assert_cmphex(qtest_readq(to, CRIME_HARDWARE), ==, BIT64(4));
    g_assert_cmphex(qtest_readq(to, CRIME_SOFTWARE), ==, BIT64(29));
    assert_cpu_ip(to, (1U << 0) | (1U << 3));
    qtest_writeq(to, CRIME_TIMER, 0xfffffffe);
    qtest_clock_step(to, 31);
    g_assert_cmphex(qtest_readq(to, CRIME_TIMER), ==, 0);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(directory);
}

static void test_ram_aliases_and_holes(void)
{
    QTestState *s = crime_start_with_ram("");
    const uint64_t bases[] = {
        0, CRIME_FULL_RAM, CRIME_NO_ECC_RAM, CRIME_NO_ECC_REPEAT,
    };
    const uint64_t pattern[] = {
        0x8e1a2b3c4d5e6f70ULL,
        0x1534a5c6d7e8f901ULL,
        0xfedcba9876543210ULL,
        0x0f1e2d3c4b5a6978ULL,
    };
    uint8_t byte;

    /* No-ECC is a data alias here; ECC checking is not modeled. */
    for (unsigned source = 0; source < ARRAY_SIZE(bases); source++) {
        qtest_writeq(s, bases[source] + 0x100, pattern[source]);
        for (unsigned view = 0; view < ARRAY_SIZE(bases); view++) {
            g_assert_cmphex(qtest_readq(s, bases[view] + 0x100), ==,
                            pattern[source]);
        }
    }
    for (unsigned source = 0; source < ARRAY_SIZE(bases); source++) {
        qtest_writeb(s, bases[source] + CRIME_FITTED_RAM - 1,
                     0xa0 + source);
        for (unsigned view = 0; view < ARRAY_SIZE(bases); view++) {
            g_assert_cmphex(qtest_readb(s, bases[view] +
                                            CRIME_FITTED_RAM - 1), ==,
                            0xa0 + source);
        }
    }
    for (unsigned view = 0; view < ARRAY_SIZE(bases); view++) {
        g_assert_cmpuint(memtx_readb(s, bases[view] + CRIME_FITTED_RAM,
                                      &byte), !=, MEMTX_OK);
        g_assert_cmpuint(memtx_writeb(s, bases[view] + CRIME_FITTED_RAM,
                                       0xff), !=, MEMTX_OK);
    }
    g_assert_cmpuint(memtx_readb(s, 0x20000000, &byte), !=, MEMTX_OK);
    g_assert_cmphex(qtest_readb(s, CRIME_FITTED_RAM - 1), ==, 0xa3);
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
        /* The flat profile has no bank decoding: the store is dropped. */
        g_assert_cmpuint(memtx_writeq(s, CRIME_BANK(bank), 0x100 | bank),
                         ==, MEMTX_OK);
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
    }
    qtest_quit(s);
}

static void test_ram_alias_mapping_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("crime-ram-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;
    uint8_t byte;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = crime_start_with_ram("");
    to = crime_start_with_ram("-incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    /* -M none does not register the backing RAM for content migration. */
    qtest_writeq(to, CRIME_FULL_RAM + 0x200, 0x9264af731d0be5c8ULL);
    g_assert_cmphex(qtest_readq(to, 0x200), ==,
                    0x9264af731d0be5c8ULL);
    g_assert_cmphex(qtest_readq(to, CRIME_NO_ECC_RAM + 0x200), ==,
                    0x9264af731d0be5c8ULL);
    g_assert_cmpuint(memtx_readb(to, CRIME_FULL_RAM + CRIME_FITTED_RAM,
                                  &byte), !=, MEMTX_OK);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(directory);
}

static void test_ram_128m_aliases_and_holes(void)
{
    QTestState *s = crime_start_with_ram_size("128M", "");
    const uint64_t bases[] = { 0, CRIME_FULL_RAM, CRIME_NO_ECC_RAM };
    uint8_t byte;

    for (unsigned source = 0; source < ARRAY_SIZE(bases); source++) {
        qtest_writeq(s, bases[source] + CRIME_LARGE_FIT - 8,
                     0x0123456789abcdefULL + source);
        for (unsigned view = 0; view < ARRAY_SIZE(bases); view++) {
            g_assert_cmphex(qtest_readq(s, bases[view] +
                                        CRIME_LARGE_FIT - 8), ==,
                            0x0123456789abcdefULL + source);
        }
    }
    for (unsigned source = 0; source < ARRAY_SIZE(bases); source++) {
        qtest_writeb(s, bases[source] + CRIME_LARGE_FIT - 1,
                     0xa0 + source);
        for (unsigned view = 0; view < ARRAY_SIZE(bases); view++) {
            g_assert_cmphex(qtest_readb(s, bases[view] +
                                            CRIME_LARGE_FIT - 1), ==,
                            0xa0 + source);
        }
    }
    for (unsigned view = 0; view < ARRAY_SIZE(bases); view++) {
        g_assert_cmpuint(memtx_readb(s, bases[view] + CRIME_LARGE_FIT,
                                      &byte), !=, MEMTX_OK);
        g_assert_cmpuint(memtx_writeb(s, bases[view] + CRIME_LARGE_FIT,
                                       0xff), !=, MEMTX_OK);
    }
    g_assert_cmpuint(memtx_readb(s, 0x20000000, &byte), !=, MEMTX_OK);
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
        /* The flat profile has no bank decoding: the store is dropped. */
        g_assert_cmpuint(memtx_writeq(s, CRIME_BANK(bank), 0x100),
                         ==, MEMTX_OK);
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
    }
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM + CRIME_LARGE_FIT - 1),
                    ==, 0xa2);
    g_assert_cmpuint(memtx_readb(s, CRIME_FULL_RAM + CRIME_LARGE_FIT,
                                  &byte), !=, MEMTX_OK);
    qtest_quit(s);
}

static void test_flat_fixture_ram_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("crime-flat-ram-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    const char *registration = "-global memory-transaction-test.migrate-ram="
                               "/objects/fit/fit[0]";
    g_autofree char *incoming =
        g_strdup_printf("%s -incoming defer", registration);
    QTestState *from = crime_start_with_ram(registration);
    QTestState *to = crime_start_with_ram(incoming);

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    qtest_writeq(from, 0x1234, 0x126795e4bc304affULL);
    qtest_writeb(from, CRIME_FITTED_RAM - 1, 0x8d);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, CRIME_FULL_RAM + 0x1234), ==,
                    0x126795e4bc304affULL);
    g_assert_cmphex(qtest_readb(to, CRIME_NO_ECC_RAM + CRIME_FITTED_RAM - 1),
                    ==, 0x8d);
    qtest_qmp_assert_success(to,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'realized','value':false}}", MEMTX_TEST_PATH);
    qtest_qmp_assert_success(to,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'realized','value':true}}", MEMTX_TEST_PATH);
    g_assert_cmphex(qtest_readq(to, 0x1234), ==, 0x126795e4bc304affULL);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(directory);
}

static void test_ram_unsupported_fit(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*requires a 64 or 128 MiB RAM region*");
        return;
    }
    s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 -S "
                   "-object memory-backend-ram,id=fit,size=32M "
                   "-device sgi-crime,id=crime,interface-revision=1,"
                   "ram=/objects/fit/fit[0]");
    qtest_quit(s);
}

static void test_ram_readonly_fit(void)
{
    GError *error = NULL;
    g_autofree char *directory = NULL;
    g_autofree char *path = NULL;
    QTestState *s;
    int fd;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*requires writable RAM*");
        return;
    }
    directory = g_dir_make_tmp("crime-rom-XXXXXX", &error);
    g_assert_no_error(error);
    path = g_build_filename(directory, "backing", NULL);
    fd = g_open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, CRIME_FITTED_RAM), ==, 0);
    close(fd);
    s = qtest_initf(MEMTX_TEST_DEVICE "-M none -cpu R10000 -S "
                    "-object memory-backend-file,id=rom,size=64M,"
                    "mem-path=%s,readonly=on,rom=on "
                    "-device sgi-crime,id=crime,interface-revision=1,"
                    "ram=/objects/rom/rom[0]", path);
    qtest_quit(s);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void test_populated_reset_controls(void)
{
    QTestState *s = crime_start_populated();
    uint64_t value;
    uint32_t narrow;

    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
    }
    g_assert_cmpuint(memtx_readl(s, CRIME_BANK(0) + 2, &narrow),
                     ==, MEMTX_OK);
    g_assert_cmphex(narrow, ==, 0);
    g_assert_cmpuint(memtx_readq(s, CRIME_BANK(0) + 4, &value),
                     ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    qtest_writeq(s, CRIME_BANK(0), 0xe0);
    g_assert_cmphex(qtest_readq(s, CRIME_BANK(0)), ==, 0);
    qtest_quit(s);
}

static void test_populated_banks_and_views(void)
{
    QTestState *s = crime_start_populated();

    crime_program_banks(s);
    for (unsigned bank = 0; bank < 8; bank++) {
        uint64_t offset = bank * CRIME_BANK_SIZE;
        uint8_t first = 0x10 + bank;
        uint8_t last = 0xe0 + bank;

        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==,
                        0x100 | (bank << 2));
        qtest_writeb(s, CRIME_FULL_RAM + offset, first);
        qtest_writeb(s, CRIME_FULL_RAM + offset + CRIME_BANK_SIZE - 1,
                     last);
        g_assert_cmphex(qtest_readb(s, CRIME_NO_ECC_RAM + offset), ==,
                        first);
        g_assert_cmphex(qtest_readb(s, CRIME_NO_ECC_RAM + offset +
                                       CRIME_BANK_SIZE - 1), ==, last);
        if (bank < 2) {
            g_assert_cmphex(qtest_readb(s, offset), ==, first);
            g_assert_cmphex(qtest_readb(s, offset + CRIME_BANK_SIZE - 1),
                            ==, last);
        }
        if (bank >= 4) {
            uint64_t high = CRIME_HIGH_RAM +
                            (bank - 4) * CRIME_BANK_SIZE;

            g_assert_cmphex(qtest_readb(s, high), ==, first);
            g_assert_cmphex(qtest_readb(s, high + CRIME_BANK_SIZE - 1),
                            ==, last);
        }
    }
    qtest_quit(s);
}

/*
 * IRIX sets address bit 31 on a page at 0x40000000 and up to reach it without
 * ECC checking, and clears graphics tiles that way.
 */
static void test_no_ecc_full_window(void)
{
    QTestState *s = crime_start_populated();
    const uint64_t miss = 0x30000000;

    qtest_writeq(s, CRIME_ENABLE, BIT64(20) | BIT64(21));
    /* The reset bank controls decode only the first 256 MiB. */
    g_assert_cmpuint(memtx_writeb(s, CRIME_NO_ECC_REPEAT + miss, 1), !=,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==,
                    BIT64(26) | BIT64(18));
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_ADDRESS), ==, miss);
    qtest_writeq(s, CRIME_MEMORY_ERROR_STATUS, 0);

    crime_program_banks(s);
    for (unsigned bank = 0; bank < 8; bank++) {
        uint64_t offset = bank * CRIME_BANK_SIZE + 0x50000;
        uint64_t old = 0xa5a5a5a5a5a5a500ULL + bank, value;

        qtest_writeq(s, CRIME_FULL_RAM + offset, old);
        g_assert_cmpuint(memtx_readq(s, CRIME_NO_ECC_REPEAT + offset, &value),
                         ==, MEMTX_OK);
        g_assert_cmphex(value, ==, old);
        g_assert_cmpuint(memtx_writeq(s, CRIME_NO_ECC_REPEAT + offset, 0),
                         ==, MEMTX_OK);
        g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM + offset), ==, 0);
    }
    g_assert_cmphex(qtest_readq(s, CRIME_CPU_ERROR_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_HARDWARE), ==, 0);
    qtest_quit(s);
}

static void test_populated_priority_and_remap(void)
{
    QTestState *s = crime_start_populated();
    uint64_t value;

    qtest_writeq(s, CRIME_BANK(0), 0x100);
    qtest_writeq(s, CRIME_BANK(1), 0x104);
    qtest_writeb(s, CRIME_FULL_RAM, 0x31);
    qtest_writeb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE, 0x72);
    qtest_writeq(s, CRIME_BANK(1), 0x100);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM), ==, 0x31);
    qtest_writeq(s, CRIME_BANK(0), 0x104);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM), ==, 0x72);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE),
                    ==, 0x31);
    qtest_writeq(s, CRIME_BANK(0), 0x107);
    g_assert_cmphex(qtest_readq(s, CRIME_BANK(0)), ==, 0x107);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE),
                    ==, 0x31);

    /* Bank zero's unsupported 16 Mbit match outranks bank one's data. */
    qtest_writeq(s, CRIME_BANK(0), 0);
    g_assert_cmpuint(memtx_readq(s, CRIME_FULL_RAM, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    g_assert_cmpuint(memtx_writeq(s, CRIME_FULL_RAM,
                                  0x123456789abcdef0ULL), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
    qtest_writeq(s, CRIME_BANK(0), 0x107);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM), ==, 0x72);
    qtest_quit(s);
}

static void test_populated_all_controls_at_zero(void)
{
    QTestState *s = crime_start_populated();
    const uint64_t last = 0x91a2b3c4d5e6f708ULL;

    qtest_writeq(s, CRIME_BANK(0), 0x104);
    qtest_writeq(s, CRIME_FULL_RAM + 2 * CRIME_BANK_SIZE - 8, last);
    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(s, CRIME_BANK(bank), 0x100);
    }
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM + CRIME_BANK_SIZE - 8),
                    ==, last);
    g_assert_cmphex(qtest_readq(s, CRIME_BANK_SIZE - 8), ==, last);
    g_assert_cmphex(qtest_readq(s, CRIME_NO_ECC_RAM + CRIME_BANK_SIZE - 8),
                    ==, last);
    qtest_quit(s);
}

static void test_populated_unmatched_write(void)
{
    QTestState *s = crime_start_populated();

    qtest_writeq(s, CRIME_BANK(0), 0x100);
    qtest_writeq(s, CRIME_FULL_RAM + 0x100, 0x3654aabbccdd9021ULL);
    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(s, CRIME_BANK(bank), 0x104);
    }
    memtx_writeq(s, CRIME_FULL_RAM + 0x01000000, 0x123456789abcdef0ULL);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) & BIT64(26),
                    ==, BIT64(26));
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_ADDRESS), ==,
                    0x01000000);
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM + CRIME_BANK_SIZE + 0x100),
                    ==, 0x3654aabbccdd9021ULL);
    qtest_quit(s);
}

static const uint64_t probe_pattern[4] = {
    0x5ac3a5c35ac3a5c3ULL, 0xa55aa55aa55aa55aULL,
    0x0123456789abcdefULL, 0xfedcba9876543210ULL,
};
static const uint64_t probe_offset[4] = {
    0, 32 * MiB - 8, 32 * MiB, CRIME_BANK_SIZE - 8,
};

/* The stock PROM's sizing step for one bank: program, store, read back. */
static void crime_probe_bank(QTestState *s, unsigned bank, uint64_t got[4])
{
    uint64_t base = CRIME_FULL_RAM + bank * CRIME_BANK_SIZE;

    for (unsigned i = bank; i < 8; i++) {
        qtest_writeq(s, CRIME_BANK(i), 0x100 | (bank << 2));
    }
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmpuint(memtx_writeq(s, base + probe_offset[i],
                                      probe_pattern[i]), ==, MEMTX_OK);
    }
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmpuint(memtx_readq(s, base + probe_offset[i], &got[i]),
                         ==, MEMTX_OK);
    }
}

static void test_populated_bank_count(void)
{
    for (unsigned count = 1; count <= 8; count++) {
        g_autofree char *size = g_strdup_printf("%uM", count * 128);
        QTestState *s = crime_start_banks(size);
        uint64_t got[4], value;

        for (unsigned bank = 0; bank < 8; bank++) {
            crime_probe_bank(s, bank, got);
            for (unsigned i = 0; i < 4; i++) {
                if (bank < count) {
                    g_assert_cmphex(got[i], ==, probe_pattern[i]);
                } else {
                    /* Empty: completes and reads zero (an approximation). */
                    g_assert_cmphex(got[i], ==, 0);
                }
            }
        }
        /* Final pass: banks by number, then each empty bank copies bank 0. */
        for (unsigned bank = 0; bank < 8; bank++) {
            qtest_writeq(s, CRIME_BANK(bank),
                         bank < count ? 0x100 | (bank << 2) : 0x100);
        }
        for (unsigned bank = 0; bank < count; bank++) {
            qtest_writeq(s, CRIME_FULL_RAM + bank * CRIME_BANK_SIZE,
                         0x1111111100000000ULL + bank);
        }
        for (unsigned bank = 0; bank < count; bank++) {
            g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM +
                                        bank * CRIME_BANK_SIZE), ==,
                            0x1111111100000000ULL + bank);
        }
        for (unsigned bank = count; bank < 8; bank++) {
            g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==,
                            qtest_readq(s, CRIME_BANK(0)));
        }
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) &
                        (BIT64(25) | BIT64(26)), ==, 0);
        /* Beyond the last bank nothing matches: still the address error. */
        if (count < 8) {
            g_assert_cmpuint(memtx_readq(s, CRIME_FULL_RAM +
                                         count * CRIME_BANK_SIZE, &value),
                             !=, MEMTX_OK);
            g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) &
                            BIT64(25), ==, BIT64(25));
        }
        qtest_quit(s);
    }
}

static void test_populated_32m_banks(void)
{
    QTestState *s = crime_start_banks("64M");
    uint64_t got[4], value;

    /* Reset selects 16 Mbit geometry, which is right for 32 MiB banks. */
    qtest_writeq(s, CRIME_FULL_RAM, 0x1111111111111111ULL);
    qtest_writeq(s, CRIME_FULL_RAM + 32 * MiB, 0x2222222222222222ULL);
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM), ==, 0x1111111111111111ULL);
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM + 32 * MiB), ==,
                    0x2222222222222222ULL);
    g_assert_cmpuint(memtx_readq(s, CRIME_FULL_RAM + 64 * MiB, &value),
                     ==, MEMTX_OK);

    /* The PROM's 128 MiB probe wraps modulo 32 MiB on a 32 MiB bank. */
    crime_probe_bank(s, 0, got);
    g_assert_cmphex(got[0], ==, probe_pattern[2]);
    g_assert_cmphex(got[1], ==, probe_pattern[3]);
    g_assert_cmphex(got[2], ==, probe_pattern[2]);
    g_assert_cmphex(got[3], ==, probe_pattern[3]);

    /* Final layout: two 32 MiB banks, back to back. */
    qtest_writeq(s, CRIME_BANK(0), 0x00);
    qtest_writeq(s, CRIME_BANK(1), 0x01);
    qtest_writeq(s, CRIME_FULL_RAM, 0x3333333333333333ULL);
    qtest_writeq(s, CRIME_FULL_RAM + 32 * MiB, 0x4444444444444444ULL);
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM), ==, 0x3333333333333333ULL);
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM + 32 * MiB), ==,
                    0x4444444444444444ULL);
    qtest_quit(s);
}

/* One 128 MiB bank, then two 32 MiB banks, over one backing. */
static void test_mixed_banks(void)
{
    QTestState *s = crime_start_banks("192M");

    qtest_writeq(s, CRIME_BANK(0), 0x100);
    /* 16 Mbit banks at 128 and 160 MiB. */
    qtest_writeq(s, CRIME_BANK(1), 4);
    qtest_writeq(s, CRIME_BANK(2), 5);
    for (unsigned bank = 3; bank < 8; bank++) {
        qtest_writeq(s, CRIME_BANK(bank), 0);
    }
    for (unsigned i = 0; i < 6; i++) {
        qtest_writeb(s, CRIME_FULL_RAM + i * 32 * MiB + 0x100, 0x20 + i);
    }
    for (unsigned i = 0; i < 6; i++) {
        g_assert_cmphex(qtest_readb(s, CRIME_NO_ECC_RAM + i * 32 * MiB + 0x100),
                        ==, 0x20 + i);
    }
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
    qtest_quit(s);
}

static void test_populated_bank_sizes_rejected(void)
{
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*at most eight banks*");
        return;
    }
    qtest_quit(crime_start_banks("960M"));
}

static void test_memory_error_status_write(void)
{
    /*
     * A read miss sets bit 25 alone and a write miss adds bit 26. Software
     * clears the status in every profile; the address register is read-only.
     */
    const char *options[] = {
        "",
        "-global sgi-crime.functional-memory-transfer=on",
        "-global sgi-crime.crime-profile=legacy-software",
    };

    for (unsigned config = 0; config < ARRAY_SIZE(options); config++) {
        QTestState *s = crime_start_populated_options(false, options[config]);
        uint64_t value;

        qtest_writeq(s, CRIME_BANK(0), 0x100);
        for (unsigned bank = 0; bank < 8; bank++) {
            qtest_writeq(s, CRIME_BANK(bank), 0x104);
        }
        g_assert_cmpuint(memtx_readq(s, CRIME_FULL_RAM + 0x00800000, &value),
                         !=, MEMTX_OK);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==,
                        BIT64(25) | BIT64(18));
        memtx_writeq(s, CRIME_FULL_RAM + 0x01000000, 0x123456789abcdef0ULL);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==,
                        BIT64(26) | BIT64(18));
        qtest_writeq(s, CRIME_MEMORY_ERROR_STATUS, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
        qtest_writeq(s, CRIME_MEMORY_ERROR_ADDRESS, 0);
        g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_ADDRESS), ==,
                        0x01000000);
        qtest_quit(s);
    }
}

static void test_populated_reset_geometry(void)
{
    QTestState *s = crime_start_populated();
    uint64_t value;

    qtest_writeq(s, CRIME_BANK(0), 0x100);
    qtest_writeq(s, CRIME_FULL_RAM, 0x9fe1a62430bb7c5dULL);
    g_assert_cmphex(qtest_readq(s, CRIME_FULL_RAM), ==,
                    0x9fe1a62430bb7c5dULL);
    qtest_system_reset(s);
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
    }
    /* The reset control matches, so nothing is flagged. */
    g_assert_cmpuint(memtx_readq(s, CRIME_FULL_RAM, &value), ==, MEMTX_OK);
    g_assert_cmphex(value, ==, 0);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS), ==, 0);
    qtest_quit(s);
}

/* One byte per 32 MiB of the full view: whether the read decodes to RAM. */
static void crime_probe_banks(QTestState *s, bool decoded[32])
{
    for (unsigned i = 0; i < 32; i++) {
        uint8_t byte;

        decoded[i] = memtx_readb(s, CRIME_FULL_RAM + i * 32 * MiB,
                                 &byte) == MEMTX_OK;
    }
}

/* The bank controls and reset low-RAM window are state; the maps follow. */
static void test_populated_bank_migration(gconstpointer data)
{
    bool approx = GPOINTER_TO_INT(data);
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("crime-banks-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    bool before[32], reset[32], after[32];
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = crime_start_populated_options(approx, "");
    to = crime_start_populated_options(approx, "-incoming defer");
    qtest_writeq(from, CRIME_BANK(1), 0x104);
    qtest_writeq(from, CRIME_BANK(3), 0x10c);
    crime_probe_banks(from, before);
    crime_probe_banks(to, reset);
    g_assert_true(memcmp(before, reset, sizeof(before)) != 0);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(to, CRIME_BANK(bank)), ==,
                        qtest_readq(from, CRIME_BANK(bank)));
    }
    crime_probe_banks(to, after);
    g_assert_cmpmem(before, sizeof(before), after, sizeof(after));
    qtest_system_reset(to);
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(to, CRIME_BANK(bank)), ==, bank);
    }
    crime_probe_banks(to, after);
    g_assert_cmpmem(reset, sizeof(reset), after, sizeof(after));
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(directory);
}

static void test_populated_reset_low_ram_approx(void)
{
    QTestState *s = crime_start_populated_approx("");
    const uint64_t views[] = { 0, CRIME_FULL_RAM, CRIME_NO_ECC_RAM };
    uint8_t byte;

    qtest_writeq(s, CRIME_BANK(1), 0x104);
    qtest_writeb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE, 0x65);
    qtest_system_reset(s);
    for (unsigned bank = 0; bank < 8; bank++) {
        g_assert_cmphex(qtest_readq(s, CRIME_BANK(bank)), ==, bank);
    }
    for (unsigned view = 0; view < ARRAY_SIZE(views); view++) {
        crime_assert_ram_view(s, views[view]);
        crime_assert_ram_view(s, views[view] + 0x01ffffff);
        qtest_writeb(s, views[view], 0x41 + view);
        qtest_writeb(s, views[view] + 0x01ffffff, 0xa1 + view);
        for (unsigned alias = 0; alias < ARRAY_SIZE(views); alias++) {
            g_assert_cmphex(qtest_readb(s, views[alias]), ==, 0x41 + view);
            g_assert_cmphex(qtest_readb(s, views[alias] + 0x01ffffff),
                            ==, 0xa1 + view);
        }
    }
    /* The reset control still matches here, so nothing is flagged. */
    g_assert_cmpuint(memtx_readb(s, CRIME_FULL_RAM + 0x02000000, &byte),
                     ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeb(s, CRIME_FULL_RAM + 0x02000000, 0xff),
                     ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) &
                    (BIT64(25) | BIT64(26)), ==, 0);
    g_assert_cmpuint(memtx_readb(s, CRIME_HIGH_RAM, &byte), !=, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) & BIT64(25),
                    ==, BIT64(25));
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_ADDRESS), ==,
                    0x20000000);
    qtest_writeq(s, CRIME_BANK(1), 0x104);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE),
                    ==, 0x65);
    qtest_quit(s);
}

static void test_populated_approx_same_value_and_reset(void)
{
    QTestState *s = crime_start_populated_approx("");
    uint8_t byte;

    /* Dropped stores leave the reset window in place. */
    g_assert_cmpuint(memtx_writeb(s, CRIME_BANK(0), 0), ==, MEMTX_OK);
    g_assert_cmpuint(memtx_writeq(s, CRIME_BANK(0) + 4, 0), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_BANK(0)), ==, 0);
    qtest_writeb(s, CRIME_FULL_RAM + 0x100, 0x39);
    g_assert_cmphex(qtest_readb(s, 0x100), ==, 0x39);

    qtest_writeq(s, CRIME_BANK(0), 0);
    g_assert_cmpuint(memtx_readb(s, 0x100, &byte), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) & BIT64(25),
                    ==, 0);
    qtest_writeq(s, CRIME_BANK(0), 0x100);
    g_assert_cmphex(qtest_readb(s, 0x100), ==, 0x39);

    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, CRIME_BANK(0)), ==, 0);
    crime_assert_ram_view(s, 0x100);
    g_assert_cmphex(qtest_readb(s, 0x100), ==, 0x39);
    qtest_quit(s);
}

static void test_populated_approx_bank_one_first(void)
{
    QTestState *s = crime_start_populated_approx("");
    uint8_t byte;

    qtest_writeb(s, CRIME_FULL_RAM + 0x100, 0x57);
    qtest_writeq(s, CRIME_BANK(1), 0x104);
    g_assert_cmphex(qtest_readq(s, CRIME_BANK(0)), ==, 0);
    g_assert_cmpuint(memtx_readb(s, CRIME_FULL_RAM + 0x100, &byte),
                     ==, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) & BIT64(25),
                    ==, 0);
    qtest_writeb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE + 0x100, 0x83);
    g_assert_cmphex(qtest_readb(s, CRIME_BANK_SIZE + 0x100), ==, 0x83);
    qtest_writeq(s, CRIME_BANK(0), 0x100);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM + 0x100), ==, 0x57);
    g_assert_cmphex(qtest_readb(s, CRIME_FULL_RAM + CRIME_BANK_SIZE + 0x100),
                    ==, 0x83);
    qtest_quit(s);
}

static void test_populated_approx_carrier(void)
{
    QTestState *s = crime_start_with_carrier_approx();
    uint8_t byte;

    crime_assert_ram_view(s, CRIME_CARRIER_BASE + 0x100);
    crime_assert_ram_view(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM + 0x100);
    crime_assert_ram_view(s, CRIME_CARRIER_BASE + CRIME_NO_ECC_RAM + 0x100);
    qtest_writeb(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM + 0x100, 0x5d);
    g_assert_cmphex(qtest_readb(s, 0x100), ==, 0x5d);
    g_assert_cmphex(qtest_readb(s, CRIME_CARRIER_BASE + 0x100), ==, 0x5d);
    g_assert_cmphex(qtest_readb(s, CRIME_CARRIER_BASE + CRIME_NO_ECC_RAM +
                                   0x100), ==, 0x5d);
    g_assert_cmpuint(memtx_readb(s, CRIME_CARRIER_BASE + CRIME_HIGH_RAM,
                                  &byte), !=, MEMTX_OK);

    qtest_writeq(s, CRIME_BANK(0), 0);
    g_assert_cmpuint(memtx_readb(s, CRIME_CARRIER_BASE + 0x100, &byte),
                     ==, MEMTX_OK);
    g_assert_cmpuint(memtx_readb(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM +
                                  0x100, &byte), ==, MEMTX_OK);
    qtest_quit(s);
}

static void test_populated_approx_transition_log(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("crime-approx-XXXXXX",
                                                &error);
    g_autofree char *path = NULL;
    g_autofree char *options = NULL;
    g_autofree char *contents = NULL;
    const char *transition;
    QTestState *s;

    g_assert_no_error(error);
    path = g_build_filename(directory, "qemu.log", NULL);
    options = g_strdup_printf("-d unimp -D %s", path);
    s = crime_start_populated_approx(options);
    g_assert_cmpuint(memtx_writeb(s, CRIME_BANK(0), 0), ==, MEMTX_OK);
    qtest_writeq(s, CRIME_BANK(1), 0x104);
    qtest_writeq(s, CRIME_BANK(0), 0x100);
    qtest_quit(s);

    g_assert_true(g_file_get_contents(path, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(contents,
        "reset low-RAM approximation active for decoder offsets "
        "[0, 0x2000000)"));
    transition = strstr(contents,
        "reset low-RAM approximation ended by bank 1 control write "
        "at register offset 0x210 value 0x104");
    g_assert_nonnull(transition);
    g_assert_null(strstr(transition + 1,
                         "reset low-RAM approximation ended"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void test_populated_approx_requires_profile(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*requires eight 128 MiB banks*");
        return;
    }
    s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 -S "
                   "-object memory-backend-ram,id=fit,size=64M "
                   "-device sgi-crime,id=crime,interface-revision=1,"
                   "ram=/objects/fit/fit[0],reset-low-ram-approx=on");
    qtest_quit(s);
}

static void test_populated_carrier_lifecycle(void)
{
    QTestState *s = crime_start_with_carrier();
    const uint64_t low = 0x91234abcde567f08ULL;
    const uint64_t high = 0x61de2345ab7890fcULL;
    uint64_t value;

    crime_assert_carrier_properties_locked(s);
    qtest_writeq(s, CRIME_BANK(0), 0x100);
    qtest_writeq(s, CRIME_BANK(4), 0x110);
    qtest_writeq(s, CRIME_FULL_RAM + 0x100, low);
    qtest_writeq(s, CRIME_FULL_RAM + 4 * CRIME_BANK_SIZE + 0x100, high);
    g_assert_cmphex(qtest_readq(s, CRIME_CARRIER_BASE + 0x100), ==, low);
    g_assert_cmphex(qtest_readq(s, CRIME_CARRIER_BASE +
                                   CRIME_FULL_RAM + 0x100), ==, low);
    g_assert_cmphex(qtest_readq(s, CRIME_CARRIER_BASE +
                                   CRIME_NO_ECC_RAM + 0x100), ==, low);
    g_assert_cmphex(qtest_readq(s, CRIME_CARRIER_BASE +
                                   CRIME_HIGH_RAM + 0x100), ==, high);

    qtest_writeq(s, CRIME_BANK(0), 0x104);
    g_assert_cmphex(qtest_readq(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM +
                                   CRIME_BANK_SIZE + 0x100), ==, low);
    /* The carrier must retain the decoder's unmatched-address handling. */
    g_assert_cmpuint(memtx_writeq(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM +
                                     0x01000000, 0xbad0bad1bad2bad3ULL),
                     !=, MEMTX_OK);
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_STATUS) & BIT64(26),
                    ==, BIT64(26));
    g_assert_cmphex(qtest_readq(s, CRIME_MEMORY_ERROR_ADDRESS), ==,
                    0x01000000);

    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'realized','value':false}}", CRIME_PATH);
    g_assert_cmpuint(memtx_readq(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM +
                                    CRIME_BANK_SIZE + 0x100, &value),
                     !=, MEMTX_OK);
    crime_assert_carrier_properties_locked(s);
    qtest_qmp_assert_success(s,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'realized','value':true}}", CRIME_PATH);
    g_assert_cmphex(qtest_readq(s, CRIME_CARRIER_BASE + CRIME_FULL_RAM +
                                   CRIME_BANK_SIZE + 0x100), ==, low);
    qtest_quit(s);
}

static char *crime_invalid_incoming_error(QTestState *s)
{
    GError *error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("crime-invalid-incoming-XXXXXX", &error);
    g_autofree char *stream = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *uri = NULL;
    const char invalid[] = "BAD!BAD!";
    int64_t deadline = g_get_monotonic_time() +
                       30 * G_TIME_SPAN_SECOND;
    char *description = NULL;

    g_assert_no_error(error);
    stream = g_build_filename(directory, "invalid.stream", NULL);
    g_assert_true(g_file_set_contents(stream, invalid, sizeof(invalid) - 1,
                                      &error));
    g_assert_no_error(error);
    quoted = g_shell_quote(stream);
    uri = g_strdup_printf("exec:cat %s", quoted);
    qtest_qmp_assert_success(s,
        "{'execute':'migrate-incoming',"
        "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
    while (g_get_monotonic_time() < deadline) {
        g_autoptr(QDict) info =
            qtest_qmp_assert_success_ref(s, "{'execute':'query-migrate'}");

        if (g_str_equal(qdict_get_str(info, "status"), "failed") &&
            qdict_haskey(info, "error-desc")) {
            description = g_strdup(qdict_get_str(info, "error-desc"));
            break;
        }
        g_usleep(1000);
    }
    g_assert_nonnull(description);
    g_test_message("incoming failure: %s", description);
    g_assert_cmpint(g_unlink(stream), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
    return description;
}

static void test_flat_invalid_incoming(void)
{
    QTestState *s = crime_start_with_ram("-incoming defer");
    g_autofree char *description = crime_invalid_incoming_error(s);

    g_assert_nonnull(strstr(description, "Not a migration stream, magic"));
    g_assert_null(strstr(description, "non-migratable device"));
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi/crime/reset-access", test_reset_and_access);
    qtest_add_func("/sgi/crime/cold-reset", test_cold_reset);
    qtest_add_func("/sgi/crime/cold-reset-no-reboot",
                   test_cold_reset_no_reboot);
    qtest_add_func("/sgi/crime/cold-reset-narrow", test_cold_reset_narrow);
    qtest_add_func("/sgi/crime/cpu-little-endian", test_cpu_little_endian);
    qtest_add_func("/sgi/crime/prom-id-word",
                   test_prom_id_word);
    qtest_add_func("/sgi/crime/timer-counter", test_timer_counter);
    qtest_add_func("/sgi/crime/timer-invalid-access",
                   test_timer_invalid_access);
    qtest_add_func("/sgi/crime/timer-no-irq", test_timer_no_irq);
    qtest_add_func("/sgi/crime/empty-renderer-status",
                   test_empty_renderer_status);
    qtest_add_func("/sgi/crime/mace-level-routing", test_mace_level_routing);
    qtest_add_func("/sgi/crime/control-and-memory-registers",
                   test_control_and_memory_registers);
    qtest_add_func("/sgi/crime/software-emulation", test_software_emulation);
    qtest_add_func("/sgi/crime/watchdog", test_watchdog);
    qtest_add_func("/sgi/crime/error-interrupts", test_error_interrupts);
    qtest_add_func("/sgi/crime/vice-interrupt", test_vice_interrupt);
    qtest_add_func("/sgi/crime/renderer-narrow", test_renderer_narrow);
    qtest_add_func("/sgi/crime/monitor-read-no-error",
                   test_monitor_read_no_error);
    qtest_add_func("/sgi/crime/unclaimed-address", test_unclaimed_address);
    qtest_add_func("/sgi/crime/bank-control-words", test_bank_control_words);
    qtest_add_func("/sgi/crime/software-interrupts", test_software_interrupts);
    qtest_add_func("/sgi/crime/reset-pending-irq", test_reset_pending_irq);
    qtest_add_func("/sgi/crime/migrate-pending-irq",
                   test_pending_irq_migration);
    qtest_add_func("/sgi/crime/migrate-timer", test_timer_migration);
    qtest_add_func("/sgi/crime/migrate-system-state",
                   test_system_state_migration);
    qtest_add_func("/sgi/crime/migrate-watchdog", test_watchdog_migration);
    qtest_add_func("/sgi/crime/migrate-refused-keeps-registers",
                   test_refused_stream_keeps_registers);
    qtest_add_func("/sgi/crime/migrate-values-refused",
                   test_stream_values_refused);
    qtest_add_func("/sgi/crime/interrupt-mask-log", test_mask_log);
    qtest_add_func("/sgi/crime/migrate-system-refused",
                   test_system_state_refused);
    qtest_add_func("/sgi/crime/ram-aliases-holes",
                   test_ram_aliases_and_holes);
    qtest_add_func("/sgi/crime/ram-128m-aliases-holes",
                   test_ram_128m_aliases_and_holes);
    qtest_add_func("/sgi/crime/ram-alias-migration",
                   test_ram_alias_mapping_migration);
    qtest_add_func("/sgi/crime/flat-fixture-ram-migration",
                   test_flat_fixture_ram_migration);
    qtest_add_func("/sgi/crime/ram-unsupported-fit",
                   test_ram_unsupported_fit);
    qtest_add_func("/sgi/crime/ram-readonly-fit",
                   test_ram_readonly_fit);
    qtest_add_func("/sgi/crime/populated-reset-controls",
                   test_populated_reset_controls);
    qtest_add_func("/sgi/crime/populated-banks-views",
                   test_populated_banks_and_views);
    qtest_add_func("/sgi/crime/no-ecc-full-window",
                   test_no_ecc_full_window);
    qtest_add_func("/sgi/crime/populated-priority-remap",
                   test_populated_priority_and_remap);
    qtest_add_func("/sgi/crime/populated-all-zero",
                   test_populated_all_controls_at_zero);
    qtest_add_func("/sgi/crime/populated-unmatched-write",
                   test_populated_unmatched_write);
    qtest_add_func("/sgi/crime/populated-bank-count",
                   test_populated_bank_count);
    qtest_add_func("/sgi/crime/populated-32m-banks",
                   test_populated_32m_banks);
    qtest_add_func("/sgi/crime/populated-bank-sizes-rejected",
                   test_populated_bank_sizes_rejected);
    qtest_add_func("/sgi/crime/populated-banks-mixed", test_mixed_banks);
    qtest_add_func("/sgi/crime/memory-error-status-write",
                   test_memory_error_status_write);
    qtest_add_func("/sgi/crime/populated-reset-geometry",
                   test_populated_reset_geometry);
    qtest_add_func("/sgi/crime/populated-reset-low-ram-approx",
                   test_populated_reset_low_ram_approx);
    qtest_add_func("/sgi/crime/populated-approx-same-value-reset",
                   test_populated_approx_same_value_and_reset);
    qtest_add_func("/sgi/crime/populated-approx-bank-one-first",
                   test_populated_approx_bank_one_first);
    qtest_add_func("/sgi/crime/populated-approx-carrier",
                   test_populated_approx_carrier);
    qtest_add_func("/sgi/crime/populated-approx-transition-log",
                   test_populated_approx_transition_log);
    qtest_add_func("/sgi/crime/populated-approx-requires-profile",
                   test_populated_approx_requires_profile);
    qtest_add_func("/sgi/crime/populated-carrier-lifecycle",
                   test_populated_carrier_lifecycle);
    qtest_add_data_func("/sgi/crime/populated-bank-migration",
                        GINT_TO_POINTER(0), test_populated_bank_migration);
    qtest_add_data_func("/sgi/crime/populated-bank-migration-approx",
                        GINT_TO_POINTER(1), test_populated_bank_migration);
    qtest_add_func("/sgi/crime/flat-incoming-checks-magic",
                   test_flat_invalid_incoming);
    return g_test_run();
}
