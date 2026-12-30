/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Initial IP27, IP30, IP35, Altix 350, O2 and I/O PROM flash contents, over
 * synthetic payloads: no SGI firmware bytes appear here. Offsets and values
 * are repeated as literals rather than taken from the header under test.
 *
 * Copyright (c) 2026 James Braid
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/mips/sgi/initial-flash.h"

#define IP27_FLASH_SIZE     (1 * MiB)
#define IP30_FLASH_SIZE     (1 * MiB)
#define IP35_FLASH_SIZE     (16 * MiB)
#define IO6_FLASH_SIZE      (1 * MiB)
#define ALTIX_FLASH_SIZE    (8 * MiB)
#define ALTIX_FIRMWARE      (6 * MiB)

#define CONFIG              0x60
#define CONFIG_SIZE         0x50
#define CONFIG_MAGIC        0x69703237636f6e66ULL
#define CONFIG_MODE         0x04
#define CONFIG_CPU_CLOCK    0x10
#define CONFIG_FPROM_CYC    0x2c
#define CONFIG_MACHINE_TYPE 0x30
#define CONFIG_CHECKSUM     0x34
#define CONFIG_FPROM_WR     0x3c

/* The IP27 factory-fresh environment log, in sector 14 of 64 KiB. */
#define IP27_LOG            0xe0000

/* The IP35 outer label: position one (8 MiB up), then 0x1e0000. */
#define IP35_LABEL          0x9e0000
#define IP35_LABEL_BACKUP   0x9f0000

/* Origin 200's product values. */
static const SGIIP27FlashValues origin200 = {
    .machine_type = 1,
    .read_cycles = 15,
    .write_cycles = 4,
    .cpu_mode_bits = 0x12345678,
    .cpu_clock_hz = 180000000,
};

static uint8_t byte_sum(const uint8_t *data, size_t size)
{
    uint8_t sum = 0;
    size_t i;

    for (i = 0; i < size; i++) {
        sum += data[i];
    }
    return sum;
}

/*
 * A payload whose configuration block carries a stock image's 180 MHz
 * mode word and clock, machine type 0, 8 read cycles and 1 write cycle,
 * plus bytes the patch must keep.
 */
static uint8_t *make_payload(size_t size)
{
    uint8_t *payload = g_malloc(size);
    size_t i;

    for (i = 0; i < size; i++) {
        payload[i] = i * 37 + 11;
    }
    stl_be_p(payload + CONFIG + CONFIG_MODE, 0x1211a785);
    stq_be_p(payload + CONFIG + 0x08, CONFIG_MAGIC);
    stq_be_p(payload + CONFIG + CONFIG_CPU_CLOCK, 180000000);
    stl_be_p(payload + CONFIG + CONFIG_FPROM_CYC, 8);
    stl_be_p(payload + CONFIG + CONFIG_MACHINE_TYPE, 0);
    stl_be_p(payload + CONFIG + CONFIG_FPROM_WR, 1);
    return payload;
}

static void assert_ip27_log(const uint8_t *flash)
{
    size_t i;

    for (i = 0; i < 0x10; i++) {
        g_assert_cmphex(flash[IP27_LOG + i], ==, 0xff);
    }
    g_assert_cmphex(ldl_be_p(flash + IP27_LOG + 0x10), ==, 0x504c4f47);
    g_assert_cmphex(ldl_be_p(flash + IP27_LOG + 0x14), ==, 1);
    g_assert_cmphex(ldl_be_p(flash + IP27_LOG + 0x18), ==, 1);
    /* An erased first entry ends the log. */
    g_assert_cmphex((uint32_t)ldl_be_p(flash + IP27_LOG + 0x1c), ==,
                    0xffffffff);
}

/*
 * Origin 200's values replace the payload's own, the processor's mode word
 * and clock among them, the block's byte sum stays where the payload left
 * it, and nothing else in the payload moves. The template shows through
 * past the payload's end. A 270 MHz processor differs from the payload's
 * 180 MHz in both fields, so leaving either alone fails.
 */
static void test_ip27_payload(void)
{
    const size_t size = 0x400;
    const SGIIP27FlashValues fast = {
        .machine_type = 1,
        .read_cycles = 15,
        .write_cycles = 4,
        .cpu_mode_bits = 0x1213ab85,
        .cpu_clock_hz = 270000000,
    };
    g_autofree uint8_t *payload = make_payload(size);
    g_autofree uint8_t *flash = g_malloc(IP27_FLASH_SIZE);
    size_t i;

    sgi_ip27_initial_flash(flash, IP27_FLASH_SIZE, &fast, payload, size);

    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_MODE), ==, 0x1213ab85);
    g_assert_cmpuint(ldq_be_p(flash + CONFIG + CONFIG_CPU_CLOCK), ==,
                     270000000);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_MACHINE_TYPE), ==, 1);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_FPROM_CYC), ==, 15);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_FPROM_WR), ==, 4);
    g_assert_cmphex(byte_sum(flash + CONFIG, CONFIG_SIZE), ==,
                    byte_sum(payload + CONFIG, CONFIG_SIZE));

    for (i = 0; i < size; i++) {
        size_t field = i - CONFIG;

        if (i >= CONFIG && field < CONFIG_SIZE &&
            ((field >= CONFIG_MODE && field < CONFIG_MODE + 4) ||
             (field >= CONFIG_CPU_CLOCK && field < CONFIG_CPU_CLOCK + 8) ||
             (field >= CONFIG_FPROM_CYC && field < CONFIG_CHECKSUM + 4) ||
             (field >= CONFIG_FPROM_WR && field < CONFIG_FPROM_WR + 4))) {
            continue;
        }
        g_assert_cmphex(flash[i], ==, payload[i]);
    }
    for (i = size; i < IP27_LOG; i++) {
        g_assert_cmphex(flash[i], ==, 0xff);
    }
    assert_ip27_log(flash);
}

/* With no payload the template's own block carries the product values. */
static void test_ip27_template(void)
{
    g_autofree uint8_t *flash = g_malloc(IP27_FLASH_SIZE);

    sgi_ip27_initial_flash(flash, IP27_FLASH_SIZE, &origin200, NULL, 0);

    g_assert_cmphex(ldl_be_p(flash), ==, 0x1000ffff);
    g_assert_cmphex(ldl_be_p(flash + 8), ==, 0x03e00008);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + 0x04), ==, 0x12345678);
    g_assert_cmphex(ldq_be_p(flash + CONFIG + 0x08), ==, CONFIG_MAGIC);
    g_assert_cmpuint(ldq_be_p(flash + CONFIG + 0x10), ==, 180000000);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_MACHINE_TYPE), ==, 1);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_FPROM_CYC), ==, 15);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_FPROM_WR), ==, 4);
    assert_ip27_log(flash);
}

/* A payload without the configuration-block magic is left untouched. */
static void test_ip27_no_magic(void)
{
    const size_t size = 0x400;
    g_autofree uint8_t *payload = make_payload(size);
    g_autofree uint8_t *flash = g_malloc(IP27_FLASH_SIZE);

    stq_be_p(payload + CONFIG + 0x08, 0);
    sgi_ip27_initial_flash(flash, IP27_FLASH_SIZE, &origin200, payload, size);
    g_assert_cmpmem(flash, size, payload, size);
}

/*
 * A blank IP35 flash: the payload in position zero, the formatter's outer
 * label in position one, and every other byte erased.
 */
static void test_ip35(void)
{
    static const uint8_t label[28] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x50, 0x4c, 0x4f, 0x49, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01,
    };
    const size_t size = 0x1000;
    g_autofree uint8_t *payload = make_payload(size);
    g_autofree uint8_t *flash = g_malloc0(IP35_FLASH_SIZE);
    size_t i;

    sgi_ip35_initial_flash(flash, IP35_FLASH_SIZE, payload, size);

    g_assert_cmpmem(flash, size, payload, size);
    g_assert_cmpmem(flash + IP35_LABEL, sizeof(label), label, sizeof(label));
    for (i = size; i < IP35_FLASH_SIZE; i++) {
        if (i >= IP35_LABEL + 0x10 && i < IP35_LABEL + sizeof(label)) {
            continue;
        }
        if (flash[i] != 0xff) {
            g_test_message("byte 0x%zx is 0x%02x", i, flash[i]);
            g_assert_not_reached();
        }
    }
    g_assert_cmphex(flash[IP35_LABEL_BACKUP + 0x10], ==, 0xff);
}

/* The SHA-256 of position one, which no payload byte reaches. */
static char *ip35_position_one_digest(const uint8_t *flash)
{
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256,
                                       flash + IP35_FLASH_SIZE / 2,
                                       IP35_FLASH_SIZE / 2);
}

/*
 * The two-processor Origin 300 fits slots A and C. Its new flash carries
 * an active DisableB record, then DisableD, after the label: type 0x10,
 * the name, the value PROM 6.210 records, zero padding. Position one's
 * digest pins every other byte as erased.
 */
static void test_ip35_disable_two_cpus(void)
{
    static const uint8_t records[128] = {
        0x10, 'D', 'i', 's', 'a', 'b', 'l', 'e', 'B', 0, 0, 0, 0, 0, 0, 0,
        '3', '2', ':', ' ', 'C', 'P', 'U', ' ', 'f', 'a', 'i', 'l', 'e', 'd',
        ' ', 'e', 'a', 'r', 'l', 'y', ' ', 'i', 'n', 'i', 't', '.',
        [64] = 0x10, 'D', 'i', 's', 'a', 'b', 'l', 'e', 'D', 0, 0, 0, 0, 0,
        0, 0,
        '3', '2', ':', ' ', 'C', 'P', 'U', ' ', 'f', 'a', 'i', 'l', 'e', 'd',
        ' ', 'e', 'a', 'r', 'l', 'y', ' ', 'i', 'n', 'i', 't', '.',
    };
    const size_t size = 0x1000;
    g_autofree uint8_t *payload = make_payload(size);
    g_autofree uint8_t *flash = g_malloc0(IP35_FLASH_SIZE);
    g_autofree char *digest = NULL;

    sgi_ip35_initial_flash(flash, IP35_FLASH_SIZE, payload, size);
    sgi_ip35_disable_empty_cpu_slots(flash, IP35_FLASH_SIZE, 0x5);

    g_assert_cmpmem(flash + IP35_LABEL + 0x100, sizeof(records),
                    records, sizeof(records));
    g_assert_cmphex(flash[IP35_LABEL + 0x180], ==, 0xff);
    g_assert_cmpmem(flash, size, payload, size);
    digest = ip35_position_one_digest(flash);
    g_assert_cmpstr(digest, ==, "02edb171d1c047b7ff5053ac64c3e5b5"
                    "6848fd30a2d1023f0e839d61c7a10747");
}

/* Four processors fill every slot: no record, position one just labelled. */
static void test_ip35_disable_four_cpus(void)
{
    g_autofree uint8_t *flash = g_malloc0(IP35_FLASH_SIZE);
    g_autofree char *blank = NULL;
    g_autofree char *digest = NULL;

    sgi_ip35_initial_flash(flash, IP35_FLASH_SIZE, NULL, 0);
    blank = ip35_position_one_digest(flash);
    sgi_ip35_disable_empty_cpu_slots(flash, IP35_FLASH_SIZE, 0xf);
    digest = ip35_position_one_digest(flash);
    g_assert_cmpstr(digest, ==, blank);
    g_assert_cmpstr(digest, ==, "43c4f084dba77a98430155b2a168a759"
                    "dbf029f9e831abe156c989c1ea2c17a3");
}

/* An IP30 flash holds the payload, then erased bytes, and nothing else. */
static void test_ip30(void)
{
    const size_t size = 0x2345;
    g_autofree uint8_t *payload = make_payload(size);
    g_autofree uint8_t *flash = g_malloc0(IP30_FLASH_SIZE);
    size_t i;

    sgi_ip30_initial_flash(flash, IP30_FLASH_SIZE, payload, size);
    g_assert_cmpmem(flash, size, payload, size);
    for (i = size; i < IP30_FLASH_SIZE; i++) {
        g_assert_cmphex(flash[i], ==, 0xff);
    }
    /* No payload: an erased part. */
    sgi_ip30_initial_flash(flash, IP30_FLASH_SIZE, NULL, 0);
    for (i = 0; i < IP30_FLASH_SIZE; i++) {
        g_assert_cmphex(flash[i], ==, 0xff);
    }
}

/*
 * The IP35 configuration block: the stock image's factory block (400 MHz
 * mode word 0x5219a785, machine type 0, check_sum_adj 0) configured for
 * Origin 300 gets check_sum_adj 0x9c, the value Origin 300 runs have
 * always flashed and the PROM accepts; for Fuel's machine type 2 it gets
 * 0x9b. Either way the block's byte sum is unchanged.
 */
static void test_ip35_configure(void)
{
    static const struct {
        uint32_t machine_type;
        uint32_t adjustment;
    } cases[] = { { 1, 0x9c }, { 2, 0x9b } };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree uint8_t *flash = g_malloc0(0x200);
        const SGIIP35FlashValues values = {
            .machine_type = cases[i].machine_type,
            .cpu_mode_word = 0x549aa985,
            .cpu_clock_hz = 500000000,
        };
        uint8_t before = 0, after = 0;
        size_t j;

        stl_be_p(flash + CONFIG + 0x04, 0x5219a785);
        stq_be_p(flash + CONFIG + 0x08, CONFIG_MAGIC);
        stq_be_p(flash + CONFIG + 0x10, 400000000);
        for (j = 0; j < CONFIG_SIZE; j++) {
            before += flash[CONFIG + j];
        }
        sgi_ip35_flash_configure(flash, &values);
        for (j = 0; j < CONFIG_SIZE; j++) {
            after += flash[CONFIG + j];
        }
        g_assert_cmphex(ldl_be_p(flash + CONFIG + 0x04), ==, 0x549aa985);
        g_assert_cmpuint(ldq_be_p(flash + CONFIG + 0x10), ==, 500000000);
        g_assert_cmpuint(ldl_be_p(flash + CONFIG + CONFIG_MACHINE_TYPE), ==,
                         cases[i].machine_type);
        g_assert_cmpuint(ldl_be_p(flash + CONFIG + 0x38), ==, 1);
        g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_CHECKSUM), ==,
                        cases[i].adjustment);
        g_assert_cmphex(after, ==, before);
    }
}

/* An image without the block's magic has code there, which must stay. */
static void test_ip35_unsigned_block(void)
{
    g_autofree uint8_t *payload = make_payload(0x200);
    g_autofree uint8_t *flash = NULL;

    stq_be_p(payload + CONFIG + 0x08, 0);
    flash = g_memdup2(payload, 0x200);
    sgi_ip35_flash_configure(flash, &(SGIIP35FlashValues) {
        .machine_type = 1,
        .cpu_mode_word = 0x549aa985,
        .cpu_clock_hz = 500000000,
    });
    g_assert_cmpmem(flash, 0x200, payload, 0x200);
}

/* A signed little-endian image keeps bit 15 clear in the product's word. */
static void test_image_byte_order(void)
{
    const size_t size = 0x400;
    const SGIIP35FlashValues ip35 = {
        .machine_type = 1,
        .cpu_mode_word = 0x549aa985,
        .cpu_clock_hz = 500000000,
    };
    g_autofree uint8_t *payload = make_payload(size);
    g_autofree uint8_t *flash = g_malloc(IP27_FLASH_SIZE);
    uint8_t sum;

    stl_be_p(payload + CONFIG + CONFIG_MODE, 0x12112785);
    sum = byte_sum(payload + CONFIG, CONFIG_SIZE);

    sgi_ip27_initial_flash(flash, IP27_FLASH_SIZE,
                           &(SGIIP27FlashValues) {
                               .cpu_mode_bits = 0x1213ab85,
                           }, payload, size);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_MODE), ==, 0x12132b85);
    g_assert_cmphex(byte_sum(flash + CONFIG, CONFIG_SIZE), ==, sum);

    memcpy(flash, payload, size);
    sgi_ip35_flash_configure(flash, &ip35);
    g_assert_cmphex(ldl_be_p(flash + CONFIG + CONFIG_MODE), ==, 0x549a2985);
    g_assert_cmphex(byte_sum(flash + CONFIG, CONFIG_SIZE), ==, sum);
}

/* The I/O PROM part holds the file as given, then erased bytes. */
static void test_io6(void)
{
    const size_t size = 0x1234;
    g_autofree uint8_t *file = make_payload(size);
    g_autofree uint8_t *flash = g_malloc0(IO6_FLASH_SIZE);
    size_t i;

    sgi_io6_initial_flash(flash, IO6_FLASH_SIZE, file, size);
    g_assert_cmpmem(flash, size, file, size);
    for (i = size; i < IO6_FLASH_SIZE; i++) {
        g_assert_cmphex(flash[i], ==, 0xff);
    }
}

static void assert_erased(const uint8_t *flash, size_t from, size_t to)
{
    size_t i;

    for (i = from; i < to; i++) {
        g_assert_cmphex(flash[i], ==, 0xff);
    }
}

/* One variable: the type byte, the name, the value 16 bytes in, rest erased. */
static void assert_altix_record(const uint8_t *flash, size_t at,
                                const char *name, const char *value)
{
    size_t name_end = 1 + strlen(name) + 1;
    size_t value_end = 0x10 + strlen(value) + 1;

    g_assert_cmphex(flash[at], ==, 1);
    g_assert_cmpstr((const char *)flash + at + 1, ==, name);
    assert_erased(flash, at + name_end, at + 0x10);
    g_assert_cmpstr((const char *)flash + at + 0x10, ==, value);
    assert_erased(flash, at + value_end, at + 0x40);
}

/* The firmware at 0x200000, the IOLP header at 0x10, records from 0x100. */
static void test_altix350(void)
{
    static const SGIAltix350PromVariable variables[] = {
        { "NoACPIIO", "1" },
        { "console", "d" },
    };
    g_autofree uint8_t *firmware = make_payload(ALTIX_FIRMWARE);
    g_autofree uint8_t *flash = g_malloc0(ALTIX_FLASH_SIZE);

    g_assert_true(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE, firmware,
                                             ALTIX_FIRMWARE, variables,
                                             G_N_ELEMENTS(variables),
                                             &error_abort));
    assert_erased(flash, 0, 0x10);
    g_assert_cmpmem(flash + 0x10, 12, "IOLP\x01\0\0\0\xff\xff\xff\xff", 12);
    assert_erased(flash, 0x1c, 0x100);
    assert_altix_record(flash, 0x100, "NoACPIIO", "1");
    assert_altix_record(flash, 0x140, "console", "d");
    assert_erased(flash, 0x180, 0x200000);
    g_assert_cmpmem(flash + 0x200000, ALTIX_FIRMWARE, firmware, ALTIX_FIRMWARE);
}

/* No variables: the area below the firmware is the header and erased bytes. */
static void test_altix350_no_variables(void)
{
    g_autofree uint8_t *firmware = make_payload(ALTIX_FIRMWARE);
    g_autofree uint8_t *flash = g_malloc0(ALTIX_FLASH_SIZE);

    g_assert_true(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE, firmware,
                                             ALTIX_FIRMWARE, NULL, 0,
                                             &error_abort));
    g_assert_cmpmem(flash + 0x10, 4, "IOLP", 4);
    assert_erased(flash, 0x1c, 0x200000);
}

/* The SHub 2 flash: the 350's header with generation 1, a NoACPIIO record. */
static void test_shub2_flash(void)
{
    g_autofree uint8_t *flash = g_malloc0(SGI_SHUB2_VARIABLE_FLASH_SIZE);

    sgi_shub2_initial_flash(flash);
    assert_erased(flash, 0, 0x10);
    g_assert_cmpmem(flash + 0x10, 12, "IOLP\x01\0\0\0\x01\0\0\0", 12);
    assert_erased(flash, 0x1c, 0x100);
    assert_altix_record(flash, 0x100, "NoACPIIO", "1");
    assert_erased(flash, 0x140, SGI_SHUB2_VARIABLE_FLASH_SIZE);
}

/* A bad image or variable is refused and leaves the buffer as it was. */
static void test_altix350_refused(void)
{
    static const SGIAltix350PromVariable long_name = {
        "FifteenCharsXXX", "1"
    };
    static const SGIAltix350PromVariable long_value = {
        "name", "012345678901234567890123456789012345678901234567"
    };
    static const SGIAltix350PromVariable fits[] = {
        { "FourteenCharsX", "01234567890123456789012345678901234567890123456" },
    };
    static const SGIAltix350PromVariable no_name = { "", "1" };
    /* A block holds 1020 records, from 0x100 to 0xffff. */
    static SGIAltix350PromVariable many[1021];
    g_autofree uint8_t *firmware = make_payload(ALTIX_FIRMWARE);
    g_autofree uint8_t *flash = g_malloc(ALTIX_FLASH_SIZE);
    g_autofree uint8_t *untouched = g_malloc(ALTIX_FLASH_SIZE);
    Error *err = NULL;

    for (size_t i = 0; i < G_N_ELEMENTS(many); i++) {
        many[i] = (SGIAltix350PromVariable){ "a", "b" };
    }
    memset(untouched, 0xa5, ALTIX_FLASH_SIZE);
    memcpy(flash, untouched, ALTIX_FLASH_SIZE);

    /* The firmware must be exactly 6 MiB. */
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE,
                                              firmware, ALTIX_FIRMWARE - 1,
                                              NULL, 0, &err));
    error_free_or_abort(&err);
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE,
                                              firmware, ALTIX_FIRMWARE + 1,
                                              NULL, 0, &err));
    error_free_or_abort(&err);
    /* So must the flash be 8 MiB. */
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE - 1,
                                              firmware, ALTIX_FIRMWARE,
                                              NULL, 0, &err));
    error_free_or_abort(&err);
    /*
     * A name past 14 bytes would run into the value, a value past 47 over
     * the next record.
     */
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE,
                                              firmware, ALTIX_FIRMWARE,
                                              &long_name, 1, &err));
    error_free_or_abort(&err);
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE,
                                              firmware, ALTIX_FIRMWARE,
                                              &long_value, 1, &err));
    error_free_or_abort(&err);
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE,
                                              firmware, ALTIX_FIRMWARE,
                                              &no_name, 1, &err));
    error_free_or_abort(&err);
    g_assert_false(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE,
                                              firmware, ALTIX_FIRMWARE,
                                              many, G_N_ELEMENTS(many), &err));
    error_free_or_abort(&err);
    g_assert_cmpmem(flash, ALTIX_FLASH_SIZE, untouched, ALTIX_FLASH_SIZE);

    /* A full block ends where block 1 begins, and block 1 stays erased. */
    g_assert_true(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE, firmware,
                                             ALTIX_FIRMWARE, many,
                                             G_N_ELEMENTS(many) - 1,
                                             &error_abort));
    assert_altix_record(flash, 0xffc0, "a", "b");
    assert_erased(flash, 0x10000, 0x200000);

    /* The longest name and value that fit are taken. */
    g_assert_true(sgi_altix350_initial_flash(flash, ALTIX_FLASH_SIZE, firmware,
                                             ALTIX_FIRMWARE, fits, 1,
                                             &error_abort));
    assert_altix_record(flash, 0x100, fits[0].name, fits[0].value);
}

#define O2_FLASH_SIZE   (512 * KiB)
#define O2_DEFAULTS \
    "AutoLoad=Yes|console=g|diskless=0|dbaud=9600|volume=80|sgilogo=y|" \
    "monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|crt_option=1"

static const uint8_t o2_tag[4] = { 0x53, 0x48, 0x44, 0x52 };

static uint32_t word_sum(const uint8_t *p, size_t len)
{
    uint32_t sum = 0;

    for (size_t i = 0; i < len; i += 4) {
        sum += ldl_be_p(p + i);
    }
    return sum;
}

/*
 * Read the record at 0x4000 without the code under test: the strings joined
 * with '|', or NULL if the magic, length or either zero-sum rule fails.
 */
static char *o2_decode(const uint8_t *flash)
{
    const uint8_t *rec = flash + 0x4000;
    uint32_t length = ldl_be_p(rec + 0xc);
    GString *out = g_string_new(NULL);
    size_t at = 0x40;

    if (memcmp(rec + 8, o2_tag, 4) || length < 0x44 || length > 0x400 ||
        word_sum(rec, 0x40) || word_sum(rec + 0x40, length - 0x40)) {
        g_string_free(out, true);
        return NULL;
    }
    while (at < length - 4 && rec[at]) {
        size_t n = strlen((const char *)rec + at);

        g_string_append_printf(out, "%s%s", out->len ? "|" : "",
                               (const char *)rec + at);
        at += n + 1;
    }
    return g_string_free(out, false);
}

static void o2_set(uint8_t *flash, const SGIAltix350PromVariable *v, size_t n)
{
    g_assert_true(sgi_o2_prom_env_set(flash, O2_FLASH_SIZE, v, n,
                                      &error_abort));
}

/*
 * No record: the defaults, laid out as a PROM writes it. The checksum words
 * are those of model-PROM records, so they check the rule, not the encoder.
 */
static void test_o2_env_layout(void)
{
    static const SGIAltix350PromVariable console_d = { "console", "d" };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);
    g_autofree char *seen = NULL;

    memset(flash + 0x3fff, 0xa5, 1);
    memset(flash + 0x4400, 0xa5, 1);
    o2_set(flash, NULL, 0);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==, O2_DEFAULTS);
    g_assert_cmpmem(flash + 0x4000, 0x10,
                    "\0\0\0\0\0\0\0\0\x53\x48\x44\x52\0\0\x03\xf0", 0x10);
    g_assert_cmpmem(flash + 0x4010, 4, "\x03\x04\0\0", 4);
    g_assert_cmpstr((char *)flash + 0x4014, ==, "env");
    g_assert_cmpstr((char *)flash + 0x4034, ==, "v1.0");
    g_assert_cmphex((uint32_t)ldl_be_p(flash + 0x403c), ==, 0xce14138e);
    g_assert_cmphex((uint32_t)ldl_be_p(flash + 0x43ec), ==, 0xc11fb2ba);
    for (int i = 0x43f0; i < 0x4400; i++) {
        g_assert_cmphex(flash[i], ==, 0xff);
    }
    g_assert_cmphex(flash[0x3fff], ==, 0xa5);
    g_assert_cmphex(flash[0x4400], ==, 0xa5);

    o2_set(flash, &console_d, 1);
    g_free(seen);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==,
                    "AutoLoad=Yes|console=d|diskless=0|dbaud=9600|volume=80|"
                    "sgilogo=y|monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|"
                    "crt_option=1");
    g_assert_cmphex((uint32_t)ldl_be_p(flash + 0x43ec), ==, 0xc122b2ba);
}

/* Replace in place, append new names in order, keep what is there, repeat. */
static void test_o2_env_replace_add_keep(void)
{
    static const SGIAltix350PromVariable first[] = {
        { "volume", "90" }, { "bootfile", "a b" }, { "console", "d" },
        { "volume", "91" }, { "vol", "1" },
    };
    static const SGIAltix350PromVariable second = { "diskless", "1" };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);
    g_autofree uint8_t *again = g_malloc(O2_FLASH_SIZE);
    g_autofree char *seen = NULL;

    o2_set(flash, first, G_N_ELEMENTS(first));
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==,
                    "AutoLoad=Yes|console=d|diskless=0|dbaud=9600|volume=91|"
                    "sgilogo=y|monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|"
                    "crt_option=1|bootfile=a b|vol=1");

    /* A second run keeps the first run's variables and is repeatable. */
    memcpy(again, flash, O2_FLASH_SIZE);
    o2_set(flash, first, G_N_ELEMENTS(first));
    g_assert_cmpmem(flash, O2_FLASH_SIZE, again, O2_FLASH_SIZE);
    o2_set(flash, &second, 1);
    g_free(seen);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==,
                    "AutoLoad=Yes|console=d|diskless=1|dbaud=9600|volume=91|"
                    "sgilogo=y|monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|"
                    "crt_option=1|bootfile=a b|vol=1");
}

/* A record whose body or header checksum fails is what the PROM replaces. */
static void test_o2_env_corrupt_record(void)
{
    static const SGIAltix350PromVariable console_d = { "console", "d" };
    static const SGIAltix350PromVariable volume = { "volume", "90" };
    static const int flips[] = { 0x4048, 0x4012 };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);

    for (size_t i = 0; i < G_N_ELEMENTS(flips); i++) {
        g_autofree char *seen = NULL;

        o2_set(flash, &console_d, 1);
        flash[flips[i]] ^= 1;
        g_assert_null(o2_decode(flash));
        o2_set(flash, &volume, 1);
        seen = o2_decode(flash);
        g_assert_cmpstr(seen, ==,
                        "AutoLoad=Yes|console=g|diskless=0|dbaud=9600|"
                        "volume=90|sgilogo=y|monitor=h|TimeZone=PST8PDT|"
                        "netaddr=192.0.2.1|crt_option=1");
    }
}

/* A checksummed 0x400-form record at 0x4000 holding @body. */
static void o2_record(uint8_t *flash, const void *body, size_t len)
{
    uint8_t *rec = flash + 0x4000;

    memset(rec, 0, 0x400);
    memcpy(rec + 8, o2_tag, 4);
    stl_be_p(rec + 0xc, 0x400);
    memcpy(rec + 0x10, "\x03\x03\0\0env", 8);
    memcpy(rec + 0x34, "1.0", 3);
    stl_be_p(rec + 0x3c, -word_sum(rec, 0x3c));
    memcpy(rec + 0x40, body, len);
    stl_be_p(rec + 0x3fc, -word_sum(rec + 0x40, 0x3bc));
}

/* A record the image already carries, in the 0x400 form, is kept. */
static void test_o2_env_existing_record(void)
{
    static const SGIAltix350PromVariable console_d = { "console", "d" };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);
    g_autofree char *seen = NULL;
    const char body[] = "netaddr=10.0.0.9\0volume=7";

    o2_record(flash, body, sizeof(body));
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==, "netaddr=10.0.0.9|volume=7");

    o2_set(flash, &console_d, 1);
    g_free(seen);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==, "netaddr=10.0.0.9|volume=7|console=d");
}

/* A valid record with no variables, as the PROM seed holds, gets defaults. */
static void test_o2_env_empty_record(void)
{
    static const SGIAltix350PromVariable console_d = { "console", "d" };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);
    g_autofree char *seen = NULL;

    o2_record(flash, "", 0);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==, "");

    o2_set(flash, &console_d, 1);
    g_free(seen);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==,
                    "AutoLoad=Yes|console=d|diskless=0|dbaud=9600|volume=80|"
                    "sgilogo=y|monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|"
                    "crt_option=1");
}

/* A checksummed record whose last string runs into the checksum word is bad. */
static void test_o2_env_unterminated(void)
{
    static const SGIAltix350PromVariable volume = { "volume", "90" };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);
    g_autofree char *body = g_strnfill(0x3bc, 'x');
    g_autofree char *seen = NULL;

    o2_record(flash, body, 0x3bc);
    o2_set(flash, &volume, 1);
    seen = o2_decode(flash);
    g_assert_cmpstr(seen, ==,
                    "AutoLoad=Yes|console=g|diskless=0|dbaud=9600|volume=90|"
                    "sgilogo=y|monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|"
                    "crt_option=1");
}

static void test_o2_env_refused(void)
{
    static const SGIAltix350PromVariable bad[] = {
        { "", "d" }, { "con=sole", "d" }, { "con sole", "d" },
        { "console", "d\n" }, { "console", "\xc3\xa9" }, { "con-sole", "d" },
    };
    g_autofree uint8_t *flash = g_malloc(O2_FLASH_SIZE);
    g_autofree uint8_t *untouched = g_malloc(O2_FLASH_SIZE);
    g_autofree char *big = g_strnfill(0x3ac, 'x');
    SGIAltix350PromVariable too_big = { "big", big };
    size_t fits;
    Error *err = NULL;

    memset(untouched, 0xa5, O2_FLASH_SIZE);
    memcpy(flash, untouched, O2_FLASH_SIZE);
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_assert_false(sgi_o2_prom_variable_check(&bad[i], &err));
        error_free_or_abort(&err);
        g_assert_false(sgi_o2_prom_env_set(flash, O2_FLASH_SIZE, &bad[i], 1,
                                           &err));
        error_free_or_abort(&err);
    }
    /* A record that cannot hold the defaults and the new text is refused. */
    g_assert_false(sgi_o2_prom_env_set(flash, O2_FLASH_SIZE, &too_big, 1,
                                       &err));
    error_free_or_abort(&err);
    g_assert_false(sgi_o2_prom_env_set(flash, O2_FLASH_SIZE - 1, NULL, 0,
                                       &err));
    error_free_or_abort(&err);
    g_assert_cmpmem(flash, O2_FLASH_SIZE, untouched, O2_FLASH_SIZE);

    /* One byte over the room left is refused, the longest that fits taken. */
    fits = 0x3ac - strlen(O2_DEFAULTS) - 1 - strlen("big=") - 1 - 1;
    big[fits + 1] = '\0';
    g_assert_false(sgi_o2_prom_env_set(flash, O2_FLASH_SIZE, &too_big, 1,
                                       &err));
    error_free_or_abort(&err);
    big[fits] = '\0';
    g_assert_true(sgi_o2_prom_env_set(flash, O2_FLASH_SIZE, &too_big, 1,
                                      &error_abort));
}

/* Reading gives the strings the encoder wrote; a dropped record reads empty. */
static void test_o2_env_get(void)
{
    static const SGIAltix350PromVariable console_d = { "console", "d" };
    g_autofree uint8_t *flash = g_malloc0(O2_FLASH_SIZE);
    g_autoptr(GPtrArray) vars = NULL;
    g_autofree char *joined = NULL;
    Error *err = NULL;

    /* No record at all, and a flash of the wrong size, are refused. */
    g_assert_null(sgi_o2_prom_env_get(flash, O2_FLASH_SIZE, &err));
    error_free_or_abort(&err);
    g_assert_null(sgi_o2_prom_env_get(flash, O2_FLASH_SIZE - 1, &err));
    error_free_or_abort(&err);

    o2_set(flash, &console_d, 1);
    vars = sgi_o2_prom_env_get(flash, O2_FLASH_SIZE, &error_abort);
    g_ptr_array_add(vars, NULL);
    joined = g_strjoinv("|", (char **)vars->pdata);
    g_assert_cmpstr(joined, ==,
                    "AutoLoad=Yes|console=d|diskless=0|dbaud=9600|volume=80|"
                    "sgilogo=y|monitor=h|TimeZone=PST8PDT|netaddr=192.0.2.1|"
                    "crt_option=1");

    /* A failed checksum is a record the PROM replaces: no variables. */
    flash[0x4048] ^= 1;
    g_ptr_array_unref(vars);
    vars = sgi_o2_prom_env_get(flash, O2_FLASH_SIZE, &error_abort);
    g_assert_cmpuint(vars->len, ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi-initial-flash/ip27-payload", test_ip27_payload);
    g_test_add_func("/sgi-initial-flash/ip27-template", test_ip27_template);
    g_test_add_func("/sgi-initial-flash/ip27-no-magic", test_ip27_no_magic);
    g_test_add_func("/sgi-initial-flash/ip30", test_ip30);
    g_test_add_func("/sgi-initial-flash/ip35", test_ip35);
    g_test_add_func("/sgi-initial-flash/ip35-disable-two-cpus",
                    test_ip35_disable_two_cpus);
    g_test_add_func("/sgi-initial-flash/ip35-disable-four-cpus",
                    test_ip35_disable_four_cpus);
    g_test_add_func("/sgi-initial-flash/ip35-configure", test_ip35_configure);
    g_test_add_func("/sgi-initial-flash/ip35-unsigned-block",
                    test_ip35_unsigned_block);
    g_test_add_func("/sgi-initial-flash/image-byte-order",
                    test_image_byte_order);
    g_test_add_func("/sgi-initial-flash/io6", test_io6);
    g_test_add_func("/sgi-initial-flash/altix350", test_altix350);
    g_test_add_func("/sgi-initial-flash/altix350-no-variables",
                    test_altix350_no_variables);
    g_test_add_func("/sgi-initial-flash/altix350-refused",
                    test_altix350_refused);
    g_test_add_func("/sgi-initial-flash/shub2-flash", test_shub2_flash);
    g_test_add_func("/sgi-initial-flash/o2-env-layout", test_o2_env_layout);
    g_test_add_func("/sgi-initial-flash/o2-env-replace-add-keep",
                    test_o2_env_replace_add_keep);
    g_test_add_func("/sgi-initial-flash/o2-env-corrupt-record",
                    test_o2_env_corrupt_record);
    g_test_add_func("/sgi-initial-flash/o2-env-existing-record",
                    test_o2_env_existing_record);
    g_test_add_func("/sgi-initial-flash/o2-env-empty-record",
                    test_o2_env_empty_record);
    g_test_add_func("/sgi-initial-flash/o2-env-unterminated",
                    test_o2_env_unterminated);
    g_test_add_func("/sgi-initial-flash/o2-env-refused", test_o2_env_refused);
    g_test_add_func("/sgi-initial-flash/o2-env-get", test_o2_env_get);
    return g_test_run();
}
