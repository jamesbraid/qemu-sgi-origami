/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The contents a new machine's flash parts start with, built from plain
 * values and a decoded PROM payload. Nothing here touches QOM, devices or
 * machine state, so a host tool can build the same bytes the machine does.
 *
 * Copyright (c) 2026 James Braid
 */

#ifndef HW_MIPS_SGI_INITIAL_FLASH_H
#define HW_MIPS_SGI_INITIAL_FLASH_H

/* The Hub's two fixed clock rates: hardwired, not configuration. */
#define SN0_HUB_CLOCK_HZ     0x55d4a80ULL
#define SN0_HUB_RTC_CLOCK_HZ 0x1312d0ULL

/* The IP27 boot flash's erase sector. */
#define SGI_IP27_FLASH_SECTOR_SIZE 0x10000

/* The IP27 configuration block, at flash offset 0x60. */
#define SGI_IP27_CONFIG_OFFSET              0x60
#define SGI_IP27_CONFIG_SIZE                0x50
/* "ip27conf" */
#define SGI_IP27_CONFIG_MAGIC               0x69703237636f6e66ULL
#define SGI_IP27_CONFIG_MAGIC_OFFSET        0x08
#define SGI_IP27_CONFIG_MODE_WORD_OFFSET    0x04
#define SGI_IP27_CONFIG_FPROM_CYC_OFFSET    0x2c
#define SGI_IP27_CONFIG_MACHINE_TYPE_OFFSET 0x30
#define SGI_IP27_CONFIG_CHECKSUM_OFFSET     0x34
#define SGI_IP27_CONFIG_FPROM_WR_OFFSET     0x3c

/* The factory-fresh IP27 environment log: its sector and label. */
#define SGI_IP27_PROMLOG_SECTOR     14
#define SGI_IP27_PROMLOG_MAGIC      0x504c4f47      /* "PLOG" */
#define SGI_IP27_PROMLOG_VERSION    1

/*
 * The IP35 boot flash's two 8 MiB PROM positions back the lower and upper
 * halves of its 16 MiB storage. The PROM's blank-media formatter writes a
 * 28-byte outer label into position one, at this position-relative offset.
 */
#define SGI_IP35_FLASH_POSITIONS        2
#define SGI_IP35_LABEL_OFFSET           0x1e0000
#define SGI_IP35_LABEL_SIZE             28
#define SGI_IP35_LABEL_MAGIC            0x504c4f49  /* "PLOI" */
#define SGI_IP35_LABEL_FORMAT           1
#define SGI_IP35_LABEL_GENERATION       1

/* Environment records follow the label: type, name at 1, value at 16. */
#define SGI_IP35_ENV_OFFSET             0x1e0100
#define SGI_IP35_ENV_RECORD_SIZE        64
#define SGI_IP35_ENV_RECORD_ACTIVE      0x10
#define SGI_IP35_ENV_NAME_SIZE          16
/* A Bedrock's four processor slots, A to D. */
#define SGI_IP35_CPU_SLOTS              4

/*
 * What a product and its fitted processor put into the IP27 configuration
 * block, the default template's or a supplied PROM image's alike.
 */
typedef struct SGIIP27FlashValues {
    uint32_t machine_type;
    uint32_t read_cycles;
    uint32_t write_cycles;
    uint32_t cpu_mode_bits;
    uint64_t cpu_clock_hz;
} SGIIP27FlashValues;

/*
 * Fill @flash_size bytes at @flash: the default template, then the first
 * @payload_size bytes of @payload over it (none when @payload is NULL),
 * then the product's and processor's configuration-block values patched
 * into whichever configuration block is present, its byte order kept.
 */
void sgi_ip27_initial_flash(uint8_t *flash, size_t flash_size,
                            const SGIIP27FlashValues *values,
                            const uint8_t *payload, size_t payload_size);

/*
 * What a product and its processor module put into the IP35 configuration
 * block, which sits where the IP27 one does and has its layout.
 */
typedef struct SGIIP35FlashValues {
    uint32_t machine_type;
    uint32_t cpu_mode_word;
    uint32_t cpu_clock_hz;
} SGIIP35FlashValues;

/*
 * Write @values into the IP35 configuration block of the PROM image at
 * @flash, with a flash program count of one, and set the block's
 * check_sum_adj so its byte sum is what it was: the PROM checks that sum,
 * as IP27 firmware does. An image without the block's magic is left alone.
 */
void sgi_ip35_flash_configure(uint8_t *flash,
                              const SGIIP35FlashValues *values);

/*
 * Fill @flash_size bytes at @flash as a blank IP35 boot flash holding
 * @payload in position zero and the formatter's outer label in position
 * one, everything else erased.
 */
void sgi_ip35_initial_flash(uint8_t *flash, size_t flash_size,
                            const uint8_t *payload, size_t payload_size);

/*
 * Add an active Disable<slot> record to the IP35 flash at @flash, as
 * sgi_ip35_initial_flash() left it, for each slot whose bit in @fitted
 * is clear (bit 0 is A), in slot order. An initialization approximation,
 * not a factory image.
 */
void sgi_ip35_disable_empty_cpu_slots(uint8_t *flash, size_t flash_size,
                                      unsigned int fitted);

/*
 * Fill @flash_size bytes at @flash as a new IP30 boot flash: @payload at
 * offset zero and every other byte erased. IP30 flash carries no
 * configuration block or label the machine formats for the PROM.
 */
void sgi_ip30_initial_flash(uint8_t *flash, size_t flash_size,
                            const uint8_t *payload, size_t payload_size);

/*
 * Altix 350 PROM flash: firmware at the top, variable blocks below. Inferred;
 * the PROM's own first record is at 0x140 and it also reads one at 0x100.
 */
#define SGI_ALTIX350_FLASH_SIZE         0x800000
#define SGI_ALTIX350_FIRMWARE_SIZE      0x600000
#define SGI_ALTIX350_FIRMWARE_OFFSET    0x200000
#define SGI_ALTIX350_VARIABLES_BLOCK    0x10000
#define SGI_ALTIX350_VARIABLES_HEADER   0x10        /* the magic */
#define SGI_ALTIX350_VARIABLES_FIRST    0x100
#define SGI_ALTIX350_VARIABLE_STRIDE    0x40
#define SGI_ALTIX350_VARIABLE_TYPE      0x01        /* a live variable */
#define SGI_ALTIX350_VARIABLE_VALUE     0x10

/* One PROM variable; both strings are NUL-terminated text. */
typedef struct SGIAltix350PromVariable {
    const char *name;
    const char *value;
} SGIAltix350PromVariable;

/* Whether @variable's name and value fit a record; sets @errp if not. */
bool sgi_altix350_prom_variable_check(const SGIAltix350PromVariable *variable,
                                      Error **errp);

/*
 * Fill @flash (SGI_ALTIX350_FLASH_SIZE bytes) as a new Altix 350 PROM flash:
 * the 6 MiB @firmware at its offset, block 0's header with the generation
 * left erased, @variables as records from its first slot, every other byte,
 * block 1 included, erased. Returns false and sets @errp, leaving @flash
 * untouched, if any argument is unusable.
 */
bool sgi_altix350_initial_flash(uint8_t *flash, size_t flash_size,
                                const uint8_t *firmware, size_t firmware_size,
                                const SGIAltix350PromVariable *variables,
                                size_t n_variables, Error **errp);

/* The SHub 2 PROM keeps the same log in the first 4 MiB of its flash. */
#define SGI_SHUB2_VARIABLE_FLASH_SIZE   0x400000
#define SGI_SHUB2_VARIABLES_GENERATION  0x18        /* little-endian word */

/*
 * Fill @flash (SGI_SHUB2_VARIABLE_FLASH_SIZE bytes) as an Altix 4700 variable
 * store: generation 1, NoACPIIO=1 at 0x100, the rest erased.
 */
void sgi_shub2_initial_flash(uint8_t *flash);

/* O2 PROM environment: a checksummed flash record, as the PROM writes it. */
#define SGI_O2_FLASH_SIZE       0x80000
#define SGI_O2_ENV_OFFSET       0x4000
#define SGI_O2_ENV_SPAN         0x400   /* four 256-byte flash sectors */
#define SGI_O2_ENV_LENGTH       0x3f0

/* Whether @variable's name and value suit the record; sets @errp if not. */
bool sgi_o2_prom_variable_check(const SGIAltix350PromVariable *variable,
                                Error **errp);

/*
 * Rewrite the O2 environment record in @flash with @variables replaced or
 * appended; false, @errp set and @flash untouched on an unusable argument.
 */
bool sgi_o2_prom_env_set(uint8_t *flash, size_t flash_size,
                         const SGIAltix350PromVariable *variables,
                         size_t n_variables, Error **errp);

/*
 * The "NAME=VALUE" strings of the environment record in @flash, in order, as
 * g_free'd strings (empty if the PROM discards it); NULL and @errp if none.
 */
GPtrArray *sgi_o2_prom_env_get(const uint8_t *flash, size_t flash_size,
                               Error **errp);

/* The BASEIO and GIGAchannel I/O PROM flash part. */
#define SGI_IO6_FLASH_SIZE  0x100000

/*
 * Fill @flash_size bytes at @flash with @file, the I/O PROM exactly as
 * supplied -- container header and compressed payload included, the form
 * the IP27 PROM's loader reads from the part -- and erased bytes after it.
 */
void sgi_io6_initial_flash(uint8_t *flash, size_t flash_size,
                           const uint8_t *file, size_t file_size);

#endif /* HW_MIPS_SGI_INITIAL_FLASH_H */
