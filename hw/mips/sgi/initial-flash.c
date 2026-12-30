/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The contents a new machine's flash parts start with. Only plain values
 * go in, so the machine and a host tool build the same bytes.
 *
 * Copyright (c) 2026 James Braid
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qapi/error.h"
#include "hw/mips/sgi/initial-flash.h"

/*
 * The IP27 PROM jump table at flash offset zero: ten entries, real
 * hardware's own layout.
 */
#define SGI_IP27_FLASH_ENTRIES          10
#define SGI_IP27_FLASH_ENTRY_STRIDE     8

/*
 * The default IP27 flash template: entry zero spins (an unprogrammed reset
 * vector), the rest return, plus a configuration block and factory-fresh
 * environment log in the real IP27 firmware's own layout. A payload
 * shorter than the flash overlays only its own bytes, so a short image
 * still finds these pre-formatted underneath.
 */
static void sgi_ip27_flash_template(uint8_t *flash, size_t flash_size,
                                    const SGIIP27FlashValues *values)
{
    static const uint32_t jr_ra = 0x03e00008;          /* jr $31 */
    static const uint32_t branch_to_self = 0x1000ffff; /* b . */
    uint8_t *config = flash + SGI_IP27_CONFIG_OFFSET;
    uint8_t *log;
    int i;

    g_assert(flash_size >=
             (SGI_IP27_PROMLOG_SECTOR + 1) * SGI_IP27_FLASH_SECTOR_SIZE);
    memset(flash, 0xff, flash_size);

    for (i = 0; i < SGI_IP27_FLASH_ENTRIES; i++) {
        uint8_t *entry = flash + i * SGI_IP27_FLASH_ENTRY_STRIDE;

        stl_be_p(entry, i == 0 ? branch_to_self : jr_ra);
        stl_be_p(entry + 4, 0);                    /* the delay slot */
    }

    /* The field order and widths are the IP27 firmware's. */
    stl_be_p(config + 0x00, 0xb);                  /* timing constant */
    stl_be_p(config + SGI_IP27_CONFIG_MODE_WORD_OFFSET, values->cpu_mode_bits);
    stq_be_p(config + SGI_IP27_CONFIG_MAGIC_OFFSET, SGI_IP27_CONFIG_MAGIC);
    stq_be_p(config + 0x10, values->cpu_clock_hz);
    stq_be_p(config + 0x18, SN0_HUB_CLOCK_HZ);
    stq_be_p(config + 0x20, SN0_HUB_RTC_CLOCK_HZ);
    stl_be_p(config + 0x28, 1);                    /* error correction on */
    stl_be_p(config + SGI_IP27_CONFIG_FPROM_CYC_OFFSET, values->read_cycles);
    stl_be_p(config + SGI_IP27_CONFIG_MACHINE_TYPE_OFFSET,
             values->machine_type);
    /* checksum adjustment */
    stl_be_p(config + SGI_IP27_CONFIG_CHECKSUM_OFFSET, 0);
    stl_be_p(config + 0x38, 0);                    /* flash program count */
    stl_be_p(config + SGI_IP27_CONFIG_FPROM_WR_OFFSET, values->write_cycles);
    stl_be_p(config + 0x40, 6);                    /* firmware version */
    stl_be_p(config + 0x44, 11);                   /* firmware revision */
    stl_be_p(config + 0x48, 0);                    /* configuration flags */

    /* The factory-fresh environment log; an erased first entry ends it. */
    log = flash + SGI_IP27_PROMLOG_SECTOR * SGI_IP27_FLASH_SECTOR_SIZE;
    stl_be_p(log + 0x10, SGI_IP27_PROMLOG_MAGIC);
    stl_be_p(log + 0x14, SGI_IP27_PROMLOG_VERSION);
    stl_be_p(log + 0x18, 1);                       /* initial sequence */
}

static uint8_t sgi_ip27_config_byte_sum(const uint8_t *config)
{
    uint8_t sum = 0;
    unsigned int i;

    for (i = 0; i < SGI_IP27_CONFIG_SIZE; i++) {
        sum += config[i];
    }
    return sum;
}

/* @word with bit 15, the byte order the image's code is built for, kept. */
static uint32_t sgi_ip27_image_mode_word(const uint8_t *config, uint32_t word)
{
    return deposit32(word, 15, 1, extract32(
        ldl_be_p(config + SGI_IP27_CONFIG_MODE_WORD_OFFSET), 15, 1));
}

/*
 * The flasher's contract: the three product values and the fitted
 * processor's mode word and clock in, every other field and the old block
 * sum preserved; no IP27 signature, no touch. Runs whether the
 * configuration block present is the default template's or a real PROM
 * image's -- every stock PROM image carries one at this same offset with
 * this same magic. A stock image is built for 180 MHz with 1 MiB of cache,
 * so the processor fields are those the PROM's own reconfiguration writes
 * for any other module.
 */
static void sgi_ip27_flash_configure(uint8_t *flash,
                                     const SGIIP27FlashValues *values)
{
    uint8_t *config = flash + SGI_IP27_CONFIG_OFFSET;
    uint8_t old_sum;
    uint8_t new_sum;

    if (ldq_be_p(config + SGI_IP27_CONFIG_MAGIC_OFFSET) !=
        SGI_IP27_CONFIG_MAGIC) {
        return;
    }

    old_sum = sgi_ip27_config_byte_sum(config);
    stl_be_p(config + SGI_IP27_CONFIG_CHECKSUM_OFFSET, 0);
    stl_be_p(config + SGI_IP27_CONFIG_MODE_WORD_OFFSET,
             sgi_ip27_image_mode_word(config, values->cpu_mode_bits));
    stq_be_p(config + 0x10, values->cpu_clock_hz);
    stl_be_p(config + SGI_IP27_CONFIG_FPROM_CYC_OFFSET, values->read_cycles);
    stl_be_p(config + SGI_IP27_CONFIG_MACHINE_TYPE_OFFSET,
             values->machine_type);
    stl_be_p(config + SGI_IP27_CONFIG_FPROM_WR_OFFSET, values->write_cycles);
    new_sum = sgi_ip27_config_byte_sum(config);
    stl_be_p(config + SGI_IP27_CONFIG_CHECKSUM_OFFSET,
             (uint8_t)(old_sum - new_sum));
}

/*
 * Origin 300 runs have always flashed check_sum_adj 0x9c over the stock
 * image's 0, which is exactly the byte-sum-preserving value for the fields
 * below; a Fuel run with machine type 2 and that same 0x9c failed the
 * PROM's checksum, and one with 0x9b passed.
 */
void sgi_ip35_flash_configure(uint8_t *flash,
                              const SGIIP35FlashValues *values)
{
    uint8_t *config = flash + SGI_IP27_CONFIG_OFFSET;
    uint8_t old_sum;
    uint8_t new_sum;

    if (ldq_be_p(config + SGI_IP27_CONFIG_MAGIC_OFFSET) !=
        SGI_IP27_CONFIG_MAGIC) {
        return;
    }

    old_sum = sgi_ip27_config_byte_sum(config);
    stl_be_p(config + SGI_IP27_CONFIG_CHECKSUM_OFFSET, 0);
    stl_be_p(config + SGI_IP27_CONFIG_MODE_WORD_OFFSET,
             sgi_ip27_image_mode_word(config, values->cpu_mode_word));
    /* The low word of the 64-bit processor frequency. */
    stl_be_p(config + 0x14, values->cpu_clock_hz);
    stl_be_p(config + SGI_IP27_CONFIG_MACHINE_TYPE_OFFSET,
             values->machine_type);
    stl_be_p(config + 0x38, 1);                    /* flash program count */
    new_sum = sgi_ip27_config_byte_sum(config);
    stl_be_p(config + SGI_IP27_CONFIG_CHECKSUM_OFFSET,
             (uint8_t)(old_sum - new_sum));
}

void sgi_ip27_initial_flash(uint8_t *flash, size_t flash_size,
                            const SGIIP27FlashValues *values,
                            const uint8_t *payload, size_t payload_size)
{
    g_assert(payload_size <= flash_size);
    sgi_ip27_flash_template(flash, flash_size, values);
    if (payload) {
        memcpy(flash, payload, payload_size);
    }
    sgi_ip27_flash_configure(flash, values);
}

void sgi_io6_initial_flash(uint8_t *flash, size_t flash_size,
                           const uint8_t *file, size_t file_size)
{
    g_assert(file_size <= flash_size);
    memset(flash, 0xff, flash_size);
    if (file) {
        memcpy(flash, file, file_size);
    }
}

void sgi_ip30_initial_flash(uint8_t *flash, size_t flash_size,
                            const uint8_t *payload, size_t payload_size)
{
    g_assert(payload_size <= flash_size);
    memset(flash, 0xff, flash_size);
    if (payload) {
        memcpy(flash, payload, payload_size);
    }
}

void sgi_ip35_initial_flash(uint8_t *flash, size_t flash_size,
                            const uint8_t *payload, size_t payload_size)
{
    size_t position = flash_size / SGI_IP35_FLASH_POSITIONS;
    uint8_t *label = flash + position + SGI_IP35_LABEL_OFFSET;

    g_assert(payload_size <= position);
    g_assert(SGI_IP35_LABEL_OFFSET + SGI_IP35_LABEL_SIZE <= position);
    memset(flash, 0xff, flash_size);
    if (payload) {
        memcpy(flash, payload, payload_size);
    }

    /* Bytes 0x00-0x0f of the record stay erased. */
    stl_be_p(label + 0x10, SGI_IP35_LABEL_MAGIC);
    stl_be_p(label + 0x14, SGI_IP35_LABEL_FORMAT);
    stl_be_p(label + 0x18, SGI_IP35_LABEL_GENERATION);
}

void sgi_ip35_disable_empty_cpu_slots(uint8_t *flash, size_t flash_size,
                                      unsigned int fitted)
{
    /* The value PROM 6.210 records when it gives up on a slot. */
    static const char value[] = "32: CPU failed early init.";
    size_t position = flash_size / SGI_IP35_FLASH_POSITIONS;
    uint8_t *record = flash + position + SGI_IP35_ENV_OFFSET;
    unsigned int slot;

    g_assert(fitted < (1U << SGI_IP35_CPU_SLOTS));
    g_assert(SGI_IP35_ENV_OFFSET +
             SGI_IP35_CPU_SLOTS * SGI_IP35_ENV_RECORD_SIZE <= position);
    for (slot = 0; slot < SGI_IP35_CPU_SLOTS; slot++) {
        if (fitted & (1U << slot)) {
            continue;
        }
        /* The PROM's own writer leaves stale buffer bytes; use zero. */
        memset(record, 0, SGI_IP35_ENV_RECORD_SIZE);
        record[0] = SGI_IP35_ENV_RECORD_ACTIVE;
        snprintf((char *)record + 1, SGI_IP35_ENV_NAME_SIZE - 1, "Disable%c",
                 'A' + slot);
        memcpy(record + SGI_IP35_ENV_NAME_SIZE, value, sizeof(value));
        record += SGI_IP35_ENV_RECORD_SIZE;
    }
}

/* Block 0's header: "IOLP", version 1, generation erased. */
static const uint8_t sgi_altix350_variables_header[] = {
    0x49, 0x4f, 0x4c, 0x50, 0x01, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
};

/* A name and its NUL end before the value, which with its NUL ends the slot. */
#define SGI_ALTIX350_NAME_MAX \
    (SGI_ALTIX350_VARIABLE_VALUE - 1 - 1)
#define SGI_ALTIX350_VALUE_MAX \
    (SGI_ALTIX350_VARIABLE_STRIDE - SGI_ALTIX350_VARIABLE_VALUE - 1)
#define SGI_ALTIX350_VARIABLES_MAX \
    ((SGI_ALTIX350_VARIABLES_BLOCK - SGI_ALTIX350_VARIABLES_FIRST) / \
     SGI_ALTIX350_VARIABLE_STRIDE)

bool sgi_altix350_prom_variable_check(const SGIAltix350PromVariable *variable,
                                      Error **errp)
{
    if (!variable->name[0]) {
        error_setg(errp, "a PROM variable needs a name");
        return false;
    }
    if (strlen(variable->name) > SGI_ALTIX350_NAME_MAX) {
        error_setg(errp, "PROM variable name '%s' is longer than %d bytes",
                   variable->name, SGI_ALTIX350_NAME_MAX);
        return false;
    }
    if (strlen(variable->value) > SGI_ALTIX350_VALUE_MAX) {
        error_setg(errp, "the value of PROM variable '%s' is longer than "
                   "%d bytes", variable->name, SGI_ALTIX350_VALUE_MAX);
        return false;
    }
    return true;
}

/* The variable log's header and @n records, over otherwise erased bytes. */
static void altix_write_variables(uint8_t *flash,
                                  const SGIAltix350PromVariable *variables,
                                  size_t n)
{
    memcpy(flash + SGI_ALTIX350_VARIABLES_HEADER, sgi_altix350_variables_header,
           sizeof(sgi_altix350_variables_header));
    for (size_t i = 0; i < n; i++) {
        uint8_t *record = flash + SGI_ALTIX350_VARIABLES_FIRST +
                          i * SGI_ALTIX350_VARIABLE_STRIDE;

        record[0] = SGI_ALTIX350_VARIABLE_TYPE;
        strcpy((char *)record + 1, variables[i].name);
        strcpy((char *)record + SGI_ALTIX350_VARIABLE_VALUE,
               variables[i].value);
    }
}

bool sgi_altix350_initial_flash(uint8_t *flash, size_t flash_size,
                                const uint8_t *firmware, size_t firmware_size,
                                const SGIAltix350PromVariable *variables,
                                size_t n_variables, Error **errp)
{
    size_t i;

    if (flash_size != SGI_ALTIX350_FLASH_SIZE) {
        error_setg(errp, "the Altix 350 PROM flash must be %d bytes, got %zu",
                   SGI_ALTIX350_FLASH_SIZE, flash_size);
        return false;
    }
    if (firmware_size != SGI_ALTIX350_FIRMWARE_SIZE) {
        error_setg(errp, "the Altix 350 firmware must be %d bytes, got %zu",
                   SGI_ALTIX350_FIRMWARE_SIZE, firmware_size);
        return false;
    }
    if (n_variables > SGI_ALTIX350_VARIABLES_MAX) {
        error_setg(errp, "the PROM flash holds at most %d variables",
                   SGI_ALTIX350_VARIABLES_MAX);
        return false;
    }
    for (i = 0; i < n_variables; i++) {
        if (!sgi_altix350_prom_variable_check(&variables[i], errp)) {
            return false;
        }
    }

    memset(flash, 0xff, flash_size);
    altix_write_variables(flash, variables, n_variables);
    memcpy(flash + SGI_ALTIX350_FIRMWARE_OFFSET, firmware, firmware_size);
    return true;
}

void sgi_shub2_initial_flash(uint8_t *flash)
{
    static const SGIAltix350PromVariable noacpiio = { "NoACPIIO", "1" };

    memset(flash, 0xff, SGI_SHUB2_VARIABLE_FLASH_SIZE);
    altix_write_variables(flash, &noacpiio, 1);
    /* initlog's generation; the shared 350 header leaves it erased. */
    stl_le_p(flash + SGI_SHUB2_VARIABLES_GENERATION, 1);
}

/*
 * Header, NAME=VALUE strings, padding and a last checksum word; header
 * and body each sum to zero as big-endian words (inferred from model runs).
 */
static const uint8_t sgi_o2_env_tag[4] = { 0x53, 0x48, 0x44, 0x52 };
#define SGI_O2_ENV_HEADER   0x40
#define SGI_O2_ENV_STRINGS  (SGI_O2_ENV_LENGTH - SGI_O2_ENV_HEADER - 4)

static const char *const sgi_o2_env_defaults[] = {
    "AutoLoad=Yes", "console=g", "diskless=0", "dbaud=9600", "volume=80",
    "sgilogo=y", "monitor=h", "TimeZone=PST8PDT", "netaddr=192.0.2.1",
    "crt_option=1",
};

static uint32_t sgi_o2_env_sum(const uint8_t *p, size_t len)
{
    uint32_t sum = 0;

    for (size_t i = 0; i < len; i += 4) {
        sum += ldl_be_p(p + i);
    }
    return sum;
}

bool sgi_o2_prom_variable_check(const SGIAltix350PromVariable *variable,
                                Error **errp)
{
    const char *c;

    if (!variable->name[0]) {
        error_setg(errp, "a PROM variable needs a name");
        return false;
    }
    for (c = variable->name; *c; c++) {
        if (!g_ascii_isalnum(*c) && *c != '_') {
            error_setg(errp, "PROM variable name '%s' must be letters, "
                       "digits and '_'", variable->name);
            return false;
        }
    }
    for (c = variable->value; *c; c++) {
        if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e) {
            error_setg(errp, "the value of PROM variable '%s' must be "
                       "printable ASCII", variable->name);
            return false;
        }
    }
    return true;
}

/* Whether @rec starts with an environment record's tag and name. */
static bool sgi_o2_env_tagged(const uint8_t *rec)
{
    return !memcmp(rec + 8, sgi_o2_env_tag, 4) && !memcmp(rec + 0x14, "env", 4);
}

/* The strings of the valid record at @rec, or NULL if it is not one. */
static GPtrArray *sgi_o2_env_read(const uint8_t *rec)
{
    uint32_t length = ldl_be_p(rec + 0xc);
    GPtrArray *vars;
    size_t at = SGI_O2_ENV_HEADER;

    if (!sgi_o2_env_tagged(rec) ||
        length < SGI_O2_ENV_HEADER + 4 || length > SGI_O2_ENV_SPAN ||
        (length & 3) || sgi_o2_env_sum(rec, SGI_O2_ENV_HEADER) ||
        sgi_o2_env_sum(rec + SGI_O2_ENV_HEADER, length - SGI_O2_ENV_HEADER)) {
        return NULL;
    }
    vars = g_ptr_array_new_with_free_func(g_free);
    while (at < length - 4 && rec[at]) {
        size_t n = strnlen((const char *)rec + at, length - 4 - at);

        if (at + n == length - 4) {
            g_ptr_array_free(vars, true);
            return NULL;
        }
        g_ptr_array_add(vars, g_strdup((const char *)rec + at));
        at += n + 1;
    }
    return vars;
}

/* Replace @variable's entry in place, or add it last. */
static void sgi_o2_env_put(GPtrArray *vars,
                           const SGIAltix350PromVariable *variable)
{
    size_t n = strlen(variable->name);
    char *text = g_strdup_printf("%s=%s", variable->name, variable->value);

    for (guint i = 0; i < vars->len; i++) {
        const char *have = g_ptr_array_index(vars, i);

        if (!strncmp(have, variable->name, n) && have[n] == '=') {
            g_free(vars->pdata[i]);
            vars->pdata[i] = text;
            return;
        }
    }
    g_ptr_array_add(vars, text);
}

static bool sgi_o2_flash_size_check(size_t flash_size, Error **errp)
{
    if (flash_size != SGI_O2_FLASH_SIZE) {
        error_setg(errp, "the O2 flash must be %d bytes, got %zu",
                   SGI_O2_FLASH_SIZE, flash_size);
        return false;
    }
    return true;
}

GPtrArray *sgi_o2_prom_env_get(const uint8_t *flash, size_t flash_size,
                               Error **errp)
{
    const uint8_t *rec = flash + SGI_O2_ENV_OFFSET;
    GPtrArray *vars;

    if (!sgi_o2_flash_size_check(flash_size, errp)) {
        return NULL;
    }
    if (!sgi_o2_env_tagged(rec)) {
        error_setg(errp, "the flash holds no PROM environment record");
        return NULL;
    }
    vars = sgi_o2_env_read(rec);
    return vars ?: g_ptr_array_new_with_free_func(g_free);
}

bool sgi_o2_prom_env_set(uint8_t *flash, size_t flash_size,
                         const SGIAltix350PromVariable *variables,
                         size_t n_variables, Error **errp)
{
    uint8_t *rec = flash + SGI_O2_ENV_OFFSET;
    g_autoptr(GPtrArray) vars = NULL;
    size_t used = 1, at = SGI_O2_ENV_HEADER;
    guint i;

    if (!sgi_o2_flash_size_check(flash_size, errp)) {
        return false;
    }
    for (i = 0; i < n_variables; i++) {
        if (!sgi_o2_prom_variable_check(&variables[i], errp)) {
            return false;
        }
    }
    vars = sgi_o2_env_read(rec);
    if (!vars || !vars->len) {
        if (vars) {
            g_ptr_array_free(vars, true);
        }
        vars = g_ptr_array_new_with_free_func(g_free);
        for (i = 0; i < G_N_ELEMENTS(sgi_o2_env_defaults); i++) {
            g_ptr_array_add(vars, g_strdup(sgi_o2_env_defaults[i]));
        }
    }
    for (i = 0; i < n_variables; i++) {
        sgi_o2_env_put(vars, &variables[i]);
    }
    for (i = 0; i < vars->len; i++) {
        used += strlen(g_ptr_array_index(vars, i)) + 1;
    }
    if (used > SGI_O2_ENV_STRINGS) {
        error_setg(errp, "the PROM variables need %zu bytes; the "
                   "environment record holds %d", used, SGI_O2_ENV_STRINGS);
        return false;
    }

    memset(rec, 0, SGI_O2_ENV_LENGTH);
    memset(rec + SGI_O2_ENV_LENGTH, 0xff, SGI_O2_ENV_SPAN - SGI_O2_ENV_LENGTH);
    memcpy(rec + 8, sgi_o2_env_tag, 4);
    stl_be_p(rec + 0xc, SGI_O2_ENV_LENGTH);
    memcpy(rec + 0x10, "\x03\x04\0\0env", 7);
    memcpy(rec + 0x34, "v1.0", 4);
    stl_be_p(rec + 0x3c, -sgi_o2_env_sum(rec, 0x3c));
    for (i = 0; i < vars->len; i++) {
        const char *text = g_ptr_array_index(vars, i);

        strcpy((char *)rec + at, text);
        at += strlen(text) + 1;
    }
    stl_be_p(rec + SGI_O2_ENV_LENGTH - 4,
             -sgi_o2_env_sum(rec + SGI_O2_ENV_HEADER, SGI_O2_ENV_STRINGS));
    return true;
}
