/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* MACE identity line diagnostic tests. */

#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "sgi-launch.h"

#define MACE_ID_REG 0x1f310008ULL
#define MACE_ID_RELEASE (1ULL << 2)
#define MACE_ID_SAMPLE (1ULL << 3)

static uint8_t eprom_byte(unsigned address)
{
    return (address * 37) ^ 0xa5;
}

static char *id_image_file(void)
{
    char *path = g_strdup_printf("%s/mace-id-XXXXXX", g_get_tmp_dir());
    uint8_t bytes[128];
    int fd;

    for (size_t i = 0; i < sizeof(bytes); i++) {
        bytes[i] = eprom_byte(i);
    }
    fd = g_mkstemp(path);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, bytes, sizeof(bytes)), ==, sizeof(bytes));
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static QTestState *id_start_with(const char *image, const char *extra)
{
    QTestState *qts = qtest_initf("-M none -cpu R10000 "
                                  "-device sgi-mace-id,id=identity,"
                                  "test-serial=1032547698ba,"
                                  "eprom-file=%s,status=0123456789abcd %s",
                                  image, extra);

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/identity", 0,
                          MACE_ID_REG);
    return qts;
}

static QTestState *id_start(const char *image)
{
    return id_start_with(image, "");
}

static QTestState *id_start_misc(const char *image)
{
    QTestState *qts = qtest_initf("-M none -cpu R10000 "
                                  "-device sgi-mace-id,id=identity,misc-word-pio=on,"
                                  "test-serial=1032547698ba,"
                                  "eprom-file=%s,status=0123456789abcd",
                                  image);

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/identity", 0,
                          MACE_ID_REG);
    return qts;
}

static void id_stop(QTestState *qts, const char *image)
{
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(image), ==, 0);
}

static bool id_level(QTestState *qts)
{
    return qtest_readq(qts, MACE_ID_REG) & MACE_ID_SAMPLE;
}

static void id_write_bit(QTestState *qts, bool bit)
{
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, bit ? 6000 : 80000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, bit ? 114000 : 40000);
}

static void id_pulse_width(QTestState *qts, int64_t low_ns)
{
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, low_ns);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 120000 - low_ns);
}

static bool id_read_bit_width(QTestState *qts, int64_t low_ns)
{
    bool level;

    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, low_ns);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 25000 - low_ns);
    level = id_level(qts);
    qtest_clock_step(qts, 95000);
    return level;
}

static bool id_read_bit(QTestState *qts)
{
    bool level;

    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 6000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 9000);
    level = id_level(qts);
    qtest_clock_step(qts, 105000);
    return level;
}

static void id_write_byte(QTestState *qts, uint8_t value)
{
    for (unsigned i = 0; i < 8; i++) {
        id_write_bit(qts, (value >> i) & 1);
    }
}

static uint8_t id_read_byte(QTestState *qts)
{
    uint8_t value = 0;

    for (unsigned i = 0; i < 8; i++) {
        value |= id_read_bit(qts) << i;
    }
    return value;
}

static uint8_t id_crc8(const uint8_t *bytes, size_t length)
{
    uint8_t crc = 0;

    for (size_t i = 0; i < length; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0x8c : 0);
        }
    }
    return crc;
}

static void id_pulse_reset(QTestState *qts)
{
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 520000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
}

static void id_reset(QTestState *qts)
{
    id_pulse_reset(qts);
    qtest_clock_step(qts, 65000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 100000);
    g_assert_true(id_level(qts));
}

static void id_select_skip(QTestState *qts)
{
    id_reset(qts);
    id_write_byte(qts, 0xcc);
}

static void id_read_header(QTestState *qts, uint8_t cmd, uint16_t address)
{
    const uint8_t header[] = { cmd, address & 0xff, address >> 8 };

    id_write_byte(qts, header[0]);
    id_write_byte(qts, header[1]);
    id_write_byte(qts, header[2]);
    g_assert_cmphex(id_read_byte(qts), ==, id_crc8(header, sizeof(header)));
}

static void id_select_search(QTestState *qts)
{
    static const uint8_t identity[7] = {
        0x09, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba
    };

    id_reset(qts);
    id_write_byte(qts, 0xf0);
    for (unsigned bit = 0; bit < 64; bit++) {
        uint8_t byte = bit < 56 ? identity[bit / 8] :
                       id_crc8(identity, sizeof(identity));
        bool expected = (byte >> (bit % 8)) & 1;

        g_assert_cmpint(id_read_bit(qts), ==, expected);
        g_assert_cmpint(id_read_bit(qts), ==, !expected);
        id_write_bit(qts, expected);
    }
}

static void test_reset_presence(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts;

    qts = id_start(image);
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) &
                    (MACE_ID_RELEASE | MACE_ID_SAMPLE), ==, 0);

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) & MACE_ID_SAMPLE, ==,
                    MACE_ID_SAMPLE);
    qtest_clock_step(qts, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 100000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 200000);
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) & MACE_ID_SAMPLE, ==,
                    MACE_ID_SAMPLE);

    qtest_clock_step(qts, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 520000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 29000);
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) & MACE_ID_SAMPLE, ==,
                    MACE_ID_SAMPLE);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) & MACE_ID_SAMPLE, ==, 0);
    qtest_clock_step(qts, 120000);
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) & MACE_ID_SAMPLE, ==,
                    MACE_ID_SAMPLE);
    id_stop(qts, image);
}

static void test_startup_reset_pulse(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    /* An explicit low at virtual time zero qualifies at the 480 us boundary. */
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 480000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 120000);
    g_assert_true(id_level(qts));

    /* The final short interval cannot replace the first explicit low. */
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 76000000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 100000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 120000);
    g_assert_true(id_level(qts));

    /*
     * A too-short first release consumes the exception; the next long low is
     * still subject to the normal upper bound and prior-high requirement.
     */
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 479000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 1000000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_true(id_level(qts));

    qtest_clock_step(qts, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 520000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 120000);
    g_assert_true(id_level(qts));

    /* Reset cancels a marked interval and restores the startup lifecycle. */
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 500000);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 200000);
    g_assert_true(id_level(qts));

    id_stop(qts, image);
}

static void test_startup_reset_rejections(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    /* Time passing and reads do not replace an explicit low write. */
    qtest_clock_step(qts, 1000000);
    (void)qtest_readq(qts, MACE_ID_REG);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_true(id_level(qts));
    id_stop(qts, image);

    g_clear_pointer(&image, g_free);
    image = id_image_file();
    qts = id_start(image);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 479000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_true(id_level(qts));
    id_stop(qts, image);

    g_clear_pointer(&image, g_free);
    image = id_image_file();
    qts = id_start_misc(image);
    qtest_writel(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 520000);
    qtest_writel(qts, MACE_ID_REG + 4, MACE_ID_RELEASE);
    qtest_clock_step(qts, 30000);
    g_assert_true(id_level(qts));
    id_stop(qts, image);
}

static void test_rom_selection(void)
{
    static const uint8_t identity[7] = {
        0x09, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba
    };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);
    uint8_t tail[2];

    id_reset(qts);
    id_write_byte(qts, 0x33);
    for (size_t i = 0; i < sizeof(identity); i++) {
        g_assert_cmphex(id_read_byte(qts), ==, identity[i]);
    }
    g_assert_cmphex(id_read_byte(qts), ==,
                    id_crc8(identity, sizeof(identity)));

    id_reset(qts);
    id_write_byte(qts, 0x55);
    for (size_t i = 0; i < sizeof(identity); i++) {
        id_write_byte(qts, identity[i]);
    }
    id_write_byte(qts, id_crc8(identity, sizeof(identity)) ^ 1);
    id_write_byte(qts, 0xf0);
    id_write_byte(qts, 0);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_search(qts);
    id_read_header(qts, 0xf0, 0x7e);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x7e));
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x7f));
    tail[0] = eprom_byte(0x7e);
    tail[1] = eprom_byte(0x7f);
    g_assert_cmphex(id_read_byte(qts), ==, id_crc8(tail, sizeof(tail)));
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);
    id_stop(qts, image);
}

static void test_match_and_search_rejection(void)
{
    static const uint8_t identity[7] = {
        0x09, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba
    };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_reset(qts);
    id_write_byte(qts, 0x55);
    for (size_t i = 0; i < sizeof(identity); i++) {
        id_write_byte(qts, identity[i]);
    }
    id_write_byte(qts, id_crc8(identity, sizeof(identity)));
    id_read_header(qts, 0xf0, 0x34);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x34));

    id_reset(qts);
    id_write_byte(qts, 0xf0);
    g_assert_cmpint(id_read_bit(qts), ==, true);
    g_assert_cmpint(id_read_bit(qts), ==, false);
    id_write_bit(qts, false);
    for (unsigned i = 0; i < 8; i++) {
        g_assert_true(id_read_bit(qts));
    }
    id_stop(qts, image);
}

static void test_read_slot_window(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_reset(qts);
    id_write_byte(qts, 0x33);
    g_assert_true(id_read_bit(qts));  /* bit 0 of family 09h */
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 6000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 8000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 1000);
    g_assert_false(id_level(qts));   /* bit 1 of family 09h */
    qtest_clock_step(qts, 45000);
    g_assert_true(id_level(qts));
    id_stop(qts, image);
}

static void test_early_read_rom(void)
{
    static const uint8_t rom_prefix[7] = {
        0x09, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba
    };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);
    uint8_t rom[8];

    memcpy(rom, rom_prefix, sizeof(rom_prefix));
    rom[7] = id_crc8(rom_prefix, sizeof(rom_prefix));
    id_reset(qts);
    id_write_byte(qts, 0x33);
    for (unsigned bit = 0; bit < 64; bit++) {
        bool expected = (rom[bit / 8] >> (bit % 8)) & 1;

        qtest_writeq(qts, MACE_ID_REG, 0);
        qtest_clock_step(qts, 8088);
        qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
        qtest_clock_step(qts, 1168);
        g_assert_cmpint(id_level(qts), ==, expected);
        g_assert_cmpint(id_level(qts), ==, expected);
        qtest_clock_step(qts, 5744);
        g_assert_cmpint(id_level(qts), ==, expected);
        qtest_clock_step(qts, 45000);
        g_assert_true(id_level(qts));
        qtest_clock_step(qts, 48520);
        g_assert_true(id_level(qts));
        qtest_clock_step(qts, 32);
    }

    id_reset(qts);
    id_write_byte(qts, 0x33);
    g_assert_true(id_read_bit(qts));
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 8088);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 1168);
    g_assert_false(id_level(qts));
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 520000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 65000);
    g_assert_true(id_level(qts));
    for (unsigned bit = 0; bit < 8; bit++) {
        g_assert_true(id_read_bit(qts));
    }
    id_reset(qts);
    id_write_byte(qts, 0x33);
    g_assert_true(id_read_bit(qts));
    g_assert_false(id_read_bit(qts));
    id_stop(qts, image);
}

static void test_observed_slot_widths_read_rom(void)
{
    static const int64_t command_low_ns[8] = {
        16792, 21922, 98217, 98307, 15640, 15660, 97004, 96955
    };
    static const int64_t read_low_ns[8] = {
        15800, 15589, 16111, 15830, 14798, 14848, 14948, 15570
    };
    static const uint8_t rom_prefix[7] = {
        0x09, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba
    };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_reset(qts);
    for (unsigned bit = 0; bit < 8; bit++) {
        g_assert_cmpint(command_low_ns[bit] < 60000, ==,
                        !!(0x33 & (1U << bit)));
        id_pulse_width(qts, command_low_ns[bit]);
    }
    for (unsigned bit = 0; bit < 64; bit++) {
        uint8_t byte = bit < 56 ? rom_prefix[bit / 8] :
                       id_crc8(rom_prefix, sizeof(rom_prefix));

        g_assert_cmpint(id_read_bit_width(qts, read_low_ns[bit % 8]), ==,
                        !!(byte & (1U << (bit % 8))));
    }
    id_stop(qts, image);
}

static void test_wider_command_one(void)
{
    static const int64_t widths_ns[] = { 1000, 14000, 15000, 22000, 23000 };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    for (size_t i = 0; i < G_N_ELEMENTS(widths_ns); i++) {
        id_reset(qts);
        id_pulse_width(qts, widths_ns[i]);
        for (unsigned bit = 1; bit < 8; bit++) {
            id_write_bit(qts, (0x33 >> bit) & 1);
        }
        g_assert_cmphex(id_read_byte(qts), ==, 0x09);
    }
    id_stop(qts, image);
}

static void test_wider_read_slots(void)
{
    static const int64_t widths_ns[] = { 1000, 14000, 15000, 22000, 23000 };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    for (size_t i = 0; i < G_N_ELEMENTS(widths_ns); i++) {
        id_reset(qts);
        id_write_byte(qts, 0x33);
        g_assert_true(id_read_bit_width(qts, widths_ns[i]));
        g_assert_false(id_read_bit_width(qts, widths_ns[i]));
    }
    id_stop(qts, image);
}

static void test_invalid_slot_widths(void)
{
    static const int64_t invalid_ns[] = { 999, 24000, 59000 };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    for (size_t i = 0; i < G_N_ELEMENTS(invalid_ns); i++) {
        id_reset(qts);
        id_pulse_width(qts, invalid_ns[i]);
        id_write_byte(qts, 0x33);
        g_assert_cmphex(id_read_byte(qts), ==, 0x09);

        id_reset(qts);
        id_write_byte(qts, 0x33);
        id_pulse_width(qts, invalid_ns[i]);
        g_assert_true(id_read_bit(qts));
        g_assert_false(id_read_bit(qts));
    }

    id_reset(qts);
    id_pulse_width(qts, 60000);
    for (unsigned bit = 1; bit < 8; bit++) {
        id_write_bit(qts, (0xf0 >> bit) & 1);
    }
    g_assert_true(id_read_bit(qts));
    g_assert_false(id_read_bit(qts));
    id_stop(qts, image);
}

static void test_read_slot_without_timer_service(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_reset(qts);
    id_write_byte(qts, 0x33);
    g_assert_true(id_read_bit(qts));
    qtest_clock_timers(qts, false);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 6000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 8000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 1000);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 44999);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 1);
    g_assert_true(id_level(qts));
    qtest_clock_timers(qts, true);
    qtest_clock_step(qts, 1);
    g_assert_true(id_level(qts));
    id_stop(qts, image);
}

static void test_memory_and_status(void)
{
    static const uint8_t status[8] = {
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0x00
    };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);
    uint8_t page_tail[2];

    id_select_skip(qts);
    id_read_header(qts, 0xc3, 0x1e);
    page_tail[0] = eprom_byte(0x1e);
    page_tail[1] = eprom_byte(0x1f);
    g_assert_cmphex(id_read_byte(qts), ==, page_tail[0]);
    g_assert_cmphex(id_read_byte(qts), ==, page_tail[1]);
    g_assert_cmphex(id_read_byte(qts), ==,
                    id_crc8(page_tail, sizeof(page_tail)));
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x20));

    id_select_skip(qts);
    id_read_header(qts, 0xc3, 0x7f);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x7f));
    page_tail[0] = eprom_byte(0x7f);
    g_assert_cmphex(id_read_byte(qts), ==, id_crc8(page_tail, 1));
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_read_header(qts, 0xaa, 0);
    for (size_t i = 0; i < sizeof(status); i++) {
        g_assert_cmphex(id_read_byte(qts), ==, status[i]);
    }
    g_assert_cmphex(id_read_byte(qts), ==, id_crc8(status, sizeof(status)));
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);
    id_stop(qts, image);
}

static void test_rejected_commands_and_image_copy(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);
    uint8_t replacement[128] = { 0 };

    g_assert_true(g_file_set_contents(image, (char *)replacement,
                                      sizeof(replacement), NULL));
    id_select_skip(qts);
    id_write_byte(qts, 0xf0);
    id_write_byte(qts, 0x80);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_write_byte(qts, 0xc3);
    id_write_byte(qts, 0x80);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_write_byte(qts, 0xaa);
    id_write_byte(qts, 8);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_write_byte(qts, 0x0f);
    id_write_byte(qts, 0xf0);
    id_write_byte(qts, 0);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_write_byte(qts, 0x55);
    id_write_byte(qts, 0xf0);
    id_write_byte(qts, 0);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_write_byte(qts, 0x42);
    id_write_byte(qts, 0xf0);
    id_write_byte(qts, 0);
    id_write_byte(qts, 0);
    g_assert_cmphex(id_read_byte(qts), ==, 0xff);

    id_select_skip(qts);
    id_read_header(qts, 0xf0, 0);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0));
    id_stop(qts, image);
}

static void test_machine_reset_state(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_pulse_reset(qts);
    qtest_clock_step(qts, 40000);
    g_assert_false(id_level(qts));
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) &
                    (MACE_ID_RELEASE | MACE_ID_SAMPLE), ==, 0);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 500000);
    g_assert_true(id_level(qts));

    id_reset(qts);
    id_write_byte(qts, 0xf0);
    g_assert_true(id_read_bit(qts));
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) &
                    (MACE_ID_RELEASE | MACE_ID_SAMPLE), ==, 0);

    id_select_skip(qts);
    id_read_header(qts, 0xf0, 0);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0));
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) &
                    (MACE_ID_RELEASE | MACE_ID_SAMPLE), ==, 0);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 500000);
    for (unsigned i = 0; i < 8; i++) {
        g_assert_true(id_read_bit(qts));
    }
    id_reset(qts);
    id_write_byte(qts, 0x33);
    g_assert_cmphex(id_read_byte(qts), ==, 0x09);
    id_stop(qts, image);
}

static void test_machine_reset_during_search(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_reset(qts);
    id_write_byte(qts, 0xf0);
    g_assert_true(id_read_bit(qts));
    g_assert_false(id_read_bit(qts));
    id_write_bit(qts, true);
    g_assert_false(id_read_bit(qts)); /* next ROM bit if Search continues */

    id_reset(qts);
    id_write_byte(qts, 0xf0);
    g_assert_true(id_read_bit(qts));
    g_assert_false(id_read_bit(qts));
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, MACE_ID_REG) &
                    (MACE_ID_RELEASE | MACE_ID_SAMPLE), ==, 0);

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 500000);
    id_write_bit(qts, true); /* matching branch if Search ROM survived */
    g_assert_true(id_read_bit(qts));
    id_write_byte(qts, 0xf0);
    g_assert_true(id_read_bit(qts));
    g_assert_true(id_read_bit(qts));

    id_select_search(qts);
    id_read_header(qts, 0xf0, 0x42);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x42));
    id_stop(qts, image);
}

static void test_immutable_config(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);
    g_autoptr(QDict) change;

    change = qtest_qmp(qts,
        "{'execute':'qom-set','arguments':{"
        "'path':'/machine/peripheral/identity',"
        "'property':'test-serial','value':'000000000001'}}");
    g_assert_nonnull(qdict_get_qdict(change, "error"));
    qobject_unref(change);
    change = qtest_qmp(qts,
        "{'execute':'qom-set','arguments':{"
        "'path':'/machine/peripheral/identity',"
        "'property':'status','value':'00000000000000'}}");
    g_assert_nonnull(qdict_get_qdict(change, "error"));
    qobject_unref(change);
    change = qtest_qmp(qts,
        "{'execute':'qom-set','arguments':{"
        "'path':'/machine/peripheral/identity',"
        "'property':'eprom-file','value':'/dev/null'}}");
    g_assert_nonnull(qdict_get_qdict(change, "error"));
    id_stop(qts, image);
}

static QTestState *id_migrate(QTestState *from, const char *image)
{
    g_autofree char *dir = g_dir_make_tmp("mace-id-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migration.sock", dir);
    QTestState *to = id_start_with(image, "-incoming defer");

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_quit(from);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    return to;
}

/* The Rust core's session, release and slot timing cross, and the part's. */
static void test_migration_mid_read(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_select_skip(qts);
    id_read_header(qts, 0xf0, 0x19);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x19));
    qts = id_migrate(qts, image);
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x1a));
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x1b));
    id_stop(qts, image);
}

/* Inside the presence pulse, so the pulse window itself has to cross. */
static void test_migration_in_presence(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);

    id_pulse_reset(qts);
    qtest_clock_step(qts, 65000);
    g_assert_false(id_level(qts));
    qts = id_migrate(qts, image);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 100000);
    g_assert_true(id_level(qts));
    id_write_byte(qts, 0xcc);
    id_write_byte(qts, 0xf0);
    id_write_byte(qts, 0x42);
    id_write_byte(qts, 0x00);
    g_assert_cmphex(id_read_byte(qts), ==,
                    id_crc8((const uint8_t[]){ 0xf0, 0x42, 0x00 }, 3));
    g_assert_cmphex(id_read_byte(qts), ==, eprom_byte(0x42));
    id_stop(qts, image);
}

/* The sample window of a 0 bit: the part still holds the line low. */
static void test_migration_in_read_slot(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start(image);
    uint8_t value = 0;

    id_select_skip(qts);
    id_read_header(qts, 0xf0, 0x19);
    qtest_writeq(qts, MACE_ID_REG, 0);
    qtest_clock_step(qts, 6000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    qtest_clock_step(qts, 9000);
    g_assert_cmpint(eprom_byte(0x19) & 1, ==, 0);
    g_assert_false(id_level(qts));
    qts = id_migrate(qts, image);
    g_assert_false(id_level(qts));
    qtest_clock_step(qts, 105000);
    for (unsigned i = 1; i < 8; i++) {
        value |= id_read_bit(qts) << i;
    }
    g_assert_cmphex(value, ==, eprom_byte(0x19));
    id_stop(qts, image);
}

/* LED bits outside the two the write path keeps are not the part's state. */
static void test_migration_rejects_bad_led_bits(void)
{
    g_autofree char *image = id_image_file();
    g_autofree char *dir = g_dir_make_tmp("mace-id-corrupt-XXXXXX", NULL);
    g_autofree char *stream = g_build_filename(dir, "stream", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", stream);
    g_autofree char *bytes = NULL;
    QTestState *from = id_start(image);
    QTestState *to;
    gsize length;
    char *name;
    uint32_t *led;
    int64_t deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;

    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    qtest_quit(from);
    g_assert_true(g_file_get_contents(stream, &bytes, &length, NULL));
    /* Section header, then 7 timestamps and led_control, big endian. */
    name = memmem(bytes, length, "sgi-mace-id", strlen("sgi-mace-id"));
    g_assert_nonnull(name);
    led = (uint32_t *)(void *)(name + strlen("sgi-mace-id") + 4 + 4 + 7 * 8);
    g_assert_cmphex(ldl_be_p(led), ==, 0x20);
    stl_be_p(led, 0x21);
    g_assert_true(g_file_set_contents(stream, bytes, length, NULL));

    to = id_start_with(image, "-incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s,"
        "'exit-on-error':false}}", uri);
    for (;;) {
        g_autoptr(QDict) info =
            qtest_qmp_assert_success_ref(to, "{'execute':'query-migrate'}");

        if (g_str_equal(qdict_get_str(info, "status"), "failed")) {
            break;
        }
        g_assert_cmpstr(qdict_get_str(info, "status"), !=, "completed");
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        g_usleep(1000);
    }
    qtest_quit(to);
    g_assert_cmpint(g_unlink(stream), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_assert_cmpint(g_unlink(image), ==, 0);
}

static void id_assert_start_rejected(const char *device, const char *reason)
{
    const char *binary = qtest_qemu_binary(NULL);
    g_autofree char *timeout = g_find_program_in_path("timeout");
    const char *argv[] = {
        timeout, "5", binary, "-M", "none", "-cpu", "R10000",
        "-nodefaults", "-display", "none", "-qtest", "stdio",
        "-accel", "qtest", "-device", device, NULL
    };
    g_autofree char *stderr_text = NULL;
    int status = 0;

    g_assert_nonnull(timeout);
    g_assert_true(sgi_spawn_refused((char **)argv, 0, NULL, &stderr_text,
                                    &status, NULL));
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_cmpint(WEXITSTATUS(status), !=, 124);
    if (!stderr_text || !strstr(stderr_text, reason)) {
        g_error("unexpected startup error: %s", stderr_text ?: "(none)");
    }
}

static void test_missing_and_wrong_size_input(void)
{
    g_autofree char *image = id_image_file();
    g_autofree char *device = NULL;
    uint8_t truncated[127] = { 0 };

    id_assert_start_rejected("sgi-mace-id,id=identity", "needs 12 hexadecimal");
    g_assert_true(g_file_set_contents(image, (char *)truncated,
                                      sizeof(truncated), NULL));
    device = g_strdup_printf("sgi-mace-id,id=identity,"
                             "test-serial=1032547698ba,"
                             "status=0123456789abcd,eprom-file=%s", image);
    id_assert_start_rejected(device, "exactly 128 bytes");
    g_assert_cmpint(g_unlink(image), ==, 0);
}

/*
 * The image may come as 256 hex digits instead of a file, which the O2
 * machine uses so that the chip it builds never touches the disk.
 */
static void test_hex_image(void)
{
    g_autoptr(GString) hex = g_string_new("");
    g_autofree char *image = id_image_file();
    g_autofree char *device = NULL;
    QTestState *qts;
    uint8_t tail[2];

    for (unsigned i = 0; i < 128; i++) {
        g_string_append_printf(hex, "%02x", eprom_byte(i));
    }
    device = g_strdup_printf("-device sgi-mace-id,id=identity,"
                             "test-serial=1032547698ba,eprom-hex=%s,"
                             "status=0123456789abcd", hex->str);
    qts = qtest_initf("-M none -cpu R10000 %s", device);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/identity", 0,
                          MACE_ID_REG);
    id_select_skip(qts);
    id_read_header(qts, 0xc3, 0x1e);
    tail[0] = eprom_byte(0x1e);
    tail[1] = eprom_byte(0x1f);
    g_assert_cmphex(id_read_byte(qts), ==, tail[0]);
    g_assert_cmphex(id_read_byte(qts), ==, tail[1]);
    g_assert_cmphex(id_read_byte(qts), ==, id_crc8(tail, sizeof(tail)));
    qtest_quit(qts);

    /* Exactly one source, and 256 digits. */
    g_free(device);
    device = g_strdup_printf("sgi-mace-id,id=identity,test-serial=1032547698ba,"
                             "status=0123456789abcd,eprom-file=%s,"
                             "eprom-hex=%s", image, hex->str);
    id_assert_start_rejected(device, "needs 12 hexadecimal");
    g_free(device);
    device = g_strdup("sgi-mace-id,id=identity,test-serial=1032547698ba,"
                      "status=0123456789abcd,eprom-hex=00ff");
    id_assert_start_rejected(device, "exactly 256 hexadecimal");
    g_assert_cmpint(g_unlink(image), ==, 0);
}

static void test_password_clear_input(void)
{
    g_autofree char *image = id_image_file();

    for (unsigned initial = 0; initial < 2; initial++) {
        QTestState *qts = qtest_initf("-M none -cpu R10000 "
            "-device sgi-mace-id,id=identity,test-serial=1032547698ba,"
            "eprom-file=%s,status=0123456789abcd,misc-word-pio=on,"
            "password-clear-input=%s", image, initial ? "on" : "off");

        qtest_sysbus_mmio_map(qts, "/machine/peripheral/identity", 0,
                              MACE_ID_REG);
        g_assert_cmphex(qtest_readq(qts, MACE_ID_REG), ==,
                         0x20 | (initial << 1));
        for (unsigned level = 0; level < 2; level++) {
            qtest_set_irq_in(qts, "/machine/peripheral/identity",
                              "password-clear-input", 0, level);
            QDict *response = qtest_qmp(qts,
                "{'execute':'qom-get','arguments':{"
                "'path':'/machine/peripheral/identity',"
                "'property':'password-clear-input'}}");
            g_assert_cmpint(qdict_get_bool(response, "return"), ==, level);
            qobject_unref(response);
            for (unsigned writable = 0; writable < 64; writable++) {
                uint64_t expected = (writable & 0x35) | (level << 1) |
                                    ((writable & 4) ? 8 : 0);

                /* Writes to both input positions must leave them intact. */
                qtest_writeq(qts, MACE_ID_REG, writable);
                g_assert_cmphex(qtest_readq(qts, MACE_ID_REG), ==, expected);
                g_assert_cmphex(qtest_readl(qts, MACE_ID_REG), ==, 0);
                g_assert_cmphex(qtest_readl(qts, MACE_ID_REG + 4), ==,
                                 expected);
                qtest_writel(qts, MACE_ID_REG, UINT32_MAX);
                g_assert_cmphex(qtest_readq(qts, MACE_ID_REG), ==, expected);
                qtest_writel(qts, MACE_ID_REG + 4, writable ^ 0x0a);
                g_assert_cmphex(qtest_readq(qts, MACE_ID_REG), ==, expected);
            }
            qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
            g_assert_cmphex(qtest_readq(qts, MACE_ID_REG), ==,
                             0x20 | (level << 1));
            response = qtest_qmp(qts,
                "{'execute':'qom-get','arguments':{"
                "'path':'/machine/peripheral/identity',"
                "'property':'password-clear-input'}}");
            g_assert_cmpint(qdict_get_bool(response, "return"), ==, level);
            qobject_unref(response);
        }
        qtest_quit(qts);
    }
    g_assert_cmpint(g_unlink(image), ==, 0);
}

/*
 * The cpu-time clock follows a number the test sets instead of the thread's
 * run time. A host stall is a virtual-clock step with no CPU time. The
 * helpers sample every 8 us, under the gap cap; the PROM samples about every
 * 0.6 us, and a slow host stretches a step to 10 to 40 us.
 */
#define ID_STALL_NS 3000000
#define ID_CRIME_BASE 0x14000000ULL
#define ID_CRIME_TIMER (ID_CRIME_BASE + 0x38)
#define ID_RED_LED (1ULL << 4)
#define ID_GAP_NS 10000
#define ID_HOLD_NS 2000000

static int64_t id_cpu_ns;
/* Pulse widths of the next ROM read, and the one-wire windows they probe. */
static int64_t cid_one_ns = 13000;
static int64_t cid_zero_ns = 94000;
static int64_t cid_read_ns = 13000;
/* When set, a read slot's low is these CPU-time steps, each a clock sample. */
static const int64_t *cid_low_steps;

static void cid_set_cpu_ns(QTestState *qts, int64_t ns)
{
    id_cpu_ns = ns;
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{"
        "'path':'/machine/peripheral/cpuclk','property':'cpu-time-ns',"
        "'value':%" PRId64 "}}", ns);
}

static QTestState *id_start_cpu_time(const char *image, bool cpu_time)
{
    QTestState *qts = qtest_initf("-M none -cpu R10000 "
        "-device sgi-clock-test-fixture,id=cpuclk "
        "-device sgi-mace-id,id=identity,test-serial=1032547698ba,"
        "eprom-file=%s,status=0123456789abcd,x-timer-clock=%s",
        image, cpu_time ? "cpu-time" : "virtual");

    cid_one_ns = 13000;
    cid_zero_ns = 94000;
    cid_read_ns = 13000;
    cid_low_steps = NULL;
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/identity", 0,
                          MACE_ID_REG);
    if (cpu_time) {
        cid_set_cpu_ns(qts, 1000000);
    }
    return qts;
}

static void cid_wait(QTestState *qts, bool cpu_time, int64_t ns)
{
    while (ns > 0) {
        int64_t chunk = MIN(ns, 8000);

        if (cpu_time) {
            cid_set_cpu_ns(qts, id_cpu_ns + chunk);
            qtest_clock_step(qts, ID_STALL_NS);
        } else {
            qtest_clock_step(qts, chunk + ID_STALL_NS);
        }
        id_level(qts);
        ns -= chunk;
    }
}

static void cid_pulse(QTestState *qts, bool cpu_time, int64_t low_ns)
{
    qtest_writeq(qts, MACE_ID_REG, 0);
    cid_wait(qts, cpu_time, low_ns);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    cid_wait(qts, cpu_time, 120000 - MIN(low_ns, 100000));
}

static bool cid_read_slot(QTestState *qts, bool cpu_time, int64_t low_ns,
                          int64_t sample_ns)
{
    bool level;

    qtest_writeq(qts, MACE_ID_REG, 0);
    if (cid_low_steps) {
        for (const int64_t *step = cid_low_steps; *step; step++) {
            cid_set_cpu_ns(qts, id_cpu_ns + *step);
            id_level(qts);
        }
    } else {
        cid_wait(qts, cpu_time, low_ns);
    }
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    cid_wait(qts, cpu_time, sample_ns);
    level = id_level(qts);
    cid_wait(qts, cpu_time, 100000);
    return level;
}

static void cid_command(QTestState *qts, bool cpu_time, uint8_t value)
{
    for (unsigned i = 0; i < 8; i++) {
        cid_pulse(qts, cpu_time, ((value >> i) & 1) ? cid_one_ns : cid_zero_ns);
    }
}

/* Reads the 8-byte ROM; true when the family code and the CRC check out. */
static bool cid_read_rom(QTestState *qts, bool cpu_time)
{
    uint8_t rom[8] = { 0 };

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    cid_wait(qts, cpu_time, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    cid_wait(qts, cpu_time, 520000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    cid_wait(qts, cpu_time, 300000);
    cid_command(qts, cpu_time, 0x33);
    for (unsigned bit = 0; bit < 64; bit++) {
        rom[bit / 8] |= cid_read_slot(qts, cpu_time, cid_read_ns, 3000)
                        << (bit % 8);
    }
    return rom[0] == 0x09 && rom[7] == id_crc8(rom, 7);
}

static void test_cpu_time_clock_ignores_stalls(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_cpu_time(image, true);

    g_assert_true(cid_read_rom(qts, true));
    qtest_quit(qts);

    /* The same stalls break the read on the virtual clock. */
    qts = id_start_cpu_time(image, false);
    g_assert_false(cid_read_rom(qts, false));
    id_stop(qts, image);
}

/*
 * A failed boot's read slot: two 14 us runs, then runs of 40 and 45 us.
 * Caps of 16 us and up count 60 us or more and misread it as a zero.
 */
static void test_cpu_time_clock_slow_slot(void)
{
    static const int64_t slow_low[] = { 14000, 14000, 40000, 45000, 0 };
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_cpu_time(image, true);

    cid_low_steps = slow_low;
    g_assert_true(cid_read_rom(qts, true));
    id_stop(qts, image);
}

static void test_cpu_time_clock_slot_tolerance(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_cpu_time(image, true);

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    cid_wait(qts, true, 500000);
    qtest_writeq(qts, MACE_ID_REG, 0);
    cid_wait(qts, true, 520000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    /* Presence lasts to 240 us here, not the stock 150 us. */
    cid_wait(qts, true, 180000);
    g_assert_false(id_level(qts));
    cid_wait(qts, true, 120000);
    cid_command(qts, true, 0x33);
    /* Family 09h reads 1, 0: a 50 us low and a late sample still count. */
    g_assert_true(cid_read_slot(qts, true, 50000, 20000));
    g_assert_false(cid_read_slot(qts, true, 50000, 20000));
    /* One run of 500 us between samples is host work, so the slot is a read. */
    qtest_writeq(qts, MACE_ID_REG, 0);
    cid_set_cpu_ns(qts, id_cpu_ns + 500000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    cid_wait(qts, true, 3000);
    g_assert_false(id_level(qts));
    id_stop(qts, image);
}

/* A full ROM read at these widths, on the cpu-time clock. */
static bool cid_rom_at(int64_t one_ns, int64_t zero_ns, int64_t read_ns)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_cpu_time(image, true);
    bool ok;

    cid_one_ns = one_ns;
    cid_zero_ns = zero_ns;
    cid_read_ns = read_ns;
    ok = cid_read_rom(qts, true);
    id_stop(qts, image);
    return ok;
}

static void test_cpu_time_clock_window_edges(void)
{
    /* A one is a low under 60 us, a zero from 60 us to under 480 us. */
    g_assert_true(cid_rom_at(59999, 479999, 59999));
    g_assert_true(cid_rom_at(13000, 60000, 13000));
    g_assert_false(cid_rom_at(60000, 94000, 13000));
    g_assert_false(cid_rom_at(13000, 59999, 13000));
    g_assert_false(cid_rom_at(13000, 480000, 13000));
    g_assert_false(cid_rom_at(13000, 94000, 60000));
}

/* The CRIME timer and the identity line share the clock; the test steps it. */
static QTestState *id_start_shared_clock(const char *image)
{
    QTestState *qts = qtest_initf("-M none -cpu R10000 "
        "-device sgi-clock-test-fixture,id=cpuclk "
        "-device sgi-crime,id=crime,interface-revision=1,"
        "x-timer-clock=cpu-time "
        "-device sgi-mace-id,id=identity,test-serial=1032547698ba,"
        "eprom-file=%s,status=0123456789abcd,x-timer-clock=cpu-time", image);

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/identity", 0,
                          MACE_ID_REG);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/crime", 0, ID_CRIME_BASE);
    cid_set_cpu_ns(qts, 1000000);
    qtest_writeq(qts, ID_CRIME_TIMER, 0);
    return qts;
}

static uint64_t id_ticks(int64_t ns)
{
    return ns * 66666666 / 1000000000;
}

/* Steps the CPU time by @ns and reads the CRIME timer, a clock sample. */
static uint64_t cid_timer_after(QTestState *qts, int64_t ns)
{
    cid_set_cpu_ns(qts, id_cpu_ns + ns);
    return qtest_readq(qts, ID_CRIME_TIMER);
}

/* Steps CPU time by @ns and checks the timer counted at most the gap. */
static void cid_gap_step(QTestState *qts, int64_t *total_ns, int64_t ns)
{
    *total_ns += MIN(ns, ID_GAP_NS);
    g_assert_cmpuint(cid_timer_after(qts, ns), ==, id_ticks(*total_ns));
}

static void test_cpu_time_clock_gap_edges(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_shared_clock(image);
    int64_t total_ns = 0;

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    /*
     * Inside the hold a run counts up to the gap. The 6 and 4 ns steps put
     * the totals on CRIME tick edges, so a cap off by 1 ns shows.
     */
    cid_gap_step(qts, &total_ns, 6);
    cid_gap_step(qts, &total_ns, ID_GAP_NS);
    g_assert_cmpuint(id_ticks(total_ns - 1), !=, id_ticks(total_ns));
    cid_gap_step(qts, &total_ns, 4);
    cid_gap_step(qts, &total_ns, ID_GAP_NS + 1000);
    g_assert_cmpuint(id_ticks(total_ns + 1), !=, id_ticks(total_ns));
    cid_gap_step(qts, &total_ns, ID_GAP_NS - 1000);
    cid_gap_step(qts, &total_ns, 50 * ID_GAP_NS);
    id_stop(qts, image);
}

static void test_cpu_time_clock_hold_expires(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_shared_clock(image);
    int64_t total_ns = ID_GAP_NS;

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    /* One sparse sample in the hold is compressed ... */
    g_assert_cmpuint(cid_timer_after(qts, 1000000), ==, id_ticks(total_ns));
    /* ... and once 2 ms of CPU time have passed the clock is full speed. */
    total_ns += ID_HOLD_NS;
    g_assert_cmpuint(cid_timer_after(qts, ID_HOLD_NS), ==, id_ticks(total_ns));
    for (unsigned i = 0; i < 100; i++) {
        total_ns += 1000000;
        g_assert_cmpuint(cid_timer_after(qts, 1000000), ==,
                         id_ticks(total_ns));
    }
    id_stop(qts, image);
}

static void test_cpu_time_clock_led_write_keeps_hold(void)
{
    g_autofree char *image = id_image_file();
    QTestState *qts = id_start_shared_clock(image);

    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE);
    /* A write that moves no line edge does not start a new hold. */
    cid_set_cpu_ns(qts, id_cpu_ns + 1500000);
    qtest_writeq(qts, MACE_ID_REG, MACE_ID_RELEASE | ID_RED_LED);
    g_assert_cmpuint(cid_timer_after(qts, 1500000), ==,
                     id_ticks(ID_GAP_NS + 1500000));
    id_stop(qts, image);
}

static void test_timer_clock_rejected(void)
{
    id_assert_start_rejected("sgi-mace-id,id=identity,no-responder=on,"
                             "x-timer-clock=wall", "virtual or cpu-time");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi/mace-id/reset-presence", test_reset_presence);
    qtest_add_func("/sgi/mace-id/startup-reset-pulse",
                   test_startup_reset_pulse);
    qtest_add_func("/sgi/mace-id/startup-reset-rejections",
                   test_startup_reset_rejections);
    qtest_add_func("/sgi/mace-id/rom-selection", test_rom_selection);
    qtest_add_func("/sgi/mace-id/match-search-rejection",
                   test_match_and_search_rejection);
    qtest_add_func("/sgi/mace-id/read-slot-window", test_read_slot_window);
    qtest_add_func("/sgi/mace-id/early-read-rom", test_early_read_rom);
    qtest_add_func("/sgi/mace-id/observed-slot-widths-rom",
                   test_observed_slot_widths_read_rom);
    qtest_add_func("/sgi/mace-id/wider-command-one",
                   test_wider_command_one);
    qtest_add_func("/sgi/mace-id/wider-read-slots",
                   test_wider_read_slots);
    qtest_add_func("/sgi/mace-id/invalid-slot-widths",
                   test_invalid_slot_widths);
    qtest_add_func("/sgi/mace-id/read-slot-late-timers",
                   test_read_slot_without_timer_service);
    qtest_add_func("/sgi/mace-id/memory-status", test_memory_and_status);
    qtest_add_func("/sgi/mace-id/rejected-and-copy",
                   test_rejected_commands_and_image_copy);
    qtest_add_func("/sgi/mace-id/machine-reset", test_machine_reset_state);
    qtest_add_func("/sgi/mace-id/machine-reset-search",
                   test_machine_reset_during_search);
    qtest_add_func("/sgi/mace-id/immutable-config",
                   test_immutable_config);
    qtest_add_func("/sgi/mace-id/migration-mid-read", test_migration_mid_read);
    qtest_add_func("/sgi/mace-id/migration-in-presence",
                   test_migration_in_presence);
    qtest_add_func("/sgi/mace-id/migration-in-read-slot",
                   test_migration_in_read_slot);
    qtest_add_func("/sgi/mace-id/migration-bad-led-bits",
                   test_migration_rejects_bad_led_bits);
    qtest_add_func("/sgi/mace-id/input-validation",
                   test_missing_and_wrong_size_input);
    qtest_add_func("/sgi/mace-id/hex-image", test_hex_image);
    qtest_add_func("/sgi/mace-id/cpu-time-ignores-stalls",
                   test_cpu_time_clock_ignores_stalls);
    qtest_add_func("/sgi/mace-id/cpu-time-slow-slot",
                   test_cpu_time_clock_slow_slot);
    qtest_add_func("/sgi/mace-id/cpu-time-slot-tolerance",
                   test_cpu_time_clock_slot_tolerance);
    qtest_add_func("/sgi/mace-id/cpu-time-window-edges",
                   test_cpu_time_clock_window_edges);
    qtest_add_func("/sgi/mace-id/cpu-time-gap-edges",
                   test_cpu_time_clock_gap_edges);
    qtest_add_func("/sgi/mace-id/cpu-time-hold-expires",
                   test_cpu_time_clock_hold_expires);
    qtest_add_func("/sgi/mace-id/cpu-time-led-write-keeps-hold",
                   test_cpu_time_clock_led_write_keeps_hold);
    qtest_add_func("/sgi/mace-id/timer-clock-rejected",
                   test_timer_clock_rejected);
    qtest_add_func("/sgi/mace-id/password-clear-input",
                   test_password_clear_input);
    return g_test_run();
}
