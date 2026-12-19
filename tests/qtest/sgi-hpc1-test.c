/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo's HPC1 on a stand-in PROM, the EEPROM driven bit by bit. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-hpc1-regs.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

#define HPC1        UINT64_C(0x1fb80000)
#define PROM_SIZE   524288
#define RAM_BASE    UINT64_C(0x08000000)
/* The auxiliary register's low byte, which a big-endian processor reaches. */
#define AUX         (HPC1 + HPC1_AUX_OFFSET + 3)
#define PIN_LED     HPC1_AUX_LED_PRE_INPLACE
#define PIN_CS      HPC1_AUX_EEPROM_CS_INPLACE
#define PIN_SK      HPC1_AUX_EEPROM_SK_INPLACE
#define PIN_DI      HPC1_AUX_EEPROM_DI_INPLACE
#define PIN_DO      HPC1_AUX_EEPROM_DO_INPLACE
#define WORDS       (HPC1_NVRAM_SIZE / 2)
/* The machine's station address, 08:00:69:e1:00:00 by default, is words 125 to 127. */
#define STATION_WORD 125
static const uint16_t station_words[] = { 0x0800, 0x69e1, 0x0000 };

static char *tmpdir;

static const uint32_t spin_code[] = {
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* The general exception vector: store a marker and spin. */
static const uint32_t vector_code[] = {
    0x3c0ea800,     /* lui   t6, 0xa800 */
    0x3c0fe0e0,     /* lui   t7, 0xe0e0 */
    0x35efe0e0,     /* ori   t7, t7, 0xe0e0 */
    0xadcf0020,     /* sw    t7, 0x20(t6) */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

static char *write_prom(const char *name, const uint32_t *code, size_t words)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(tmpdir, name, NULL);

    for (size_t i = 0; i < words; i++) {
        stl_be_p(image + 4 * i, code[i]);
    }
    for (size_t i = 0; i < ARRAY_SIZE(vector_code); i++) {
        stl_be_p(image + 0x380 + 4 * i, vector_code[i]);
    }
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

static QTestState *start(const char *extra)
{
    g_autofree char *prom = write_prom("spin.bin", spin_code,
                                       ARRAY_SIZE(spin_code));

    return qtest_initf("-M indigo -bios %s %s", prom, extra);
}

/* Start with refused accesses logged; read the log after @qts quits. */
static QTestState *start_logged(const char *log)
{
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);

    return start(extra);
}

static char *finish_log(QTestState *qts, const char *log)
{
    char *text = NULL;

    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    return text;
}

static unsigned count(const char *text, const char *needle)
{
    unsigned n = 0;

    for (const char *p = strstr(text, needle); p; p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

static uint32_t rd(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, HPC1 + off);
}

static void wr(QTestState *qts, unsigned off, uint32_t value)
{
    qtest_writel(qts, HPC1 + off, value);
}

/*
 * The serial EEPROM cycle as the PROM drives it: pins change one at a time,
 * 11 instruction bits MSB first. @led is the bit 0 value kept around it.
 */
static void pins(QTestState *qts, unsigned value)
{
    qtest_writeb(qts, AUX, value);
}

static void ee_start(QTestState *qts, unsigned led)
{
    pins(qts, led);
    pins(qts, led | PIN_CS);
    pins(qts, led | PIN_CS | PIN_SK);
}

/* Shift @bits of @value out, MSB first: set DI, clear SK, set SK. */
static void ee_shift(QTestState *qts, unsigned led, uint32_t value,
                     int from, int to)
{
    for (int i = from; i >= to; i--) {
        unsigned di = (value >> i & 1) ? PIN_DI : 0;

        pins(qts, led | PIN_CS | PIN_SK | di);
        pins(qts, led | PIN_CS | di);
        pins(qts, led | PIN_CS | PIN_SK | di);
    }
}

static void ee_instruction(QTestState *qts, unsigned led, uint16_t op,
                           unsigned word)
{
    ee_shift(qts, led, (op | word << 5) >> 5, 10, 0);
    pins(qts, led | PIN_CS | PIN_SK);
}

/* Clear SK, clear CS, set SK. */
static void ee_drop_cs(QTestState *qts, unsigned led)
{
    pins(qts, led | PIN_CS);
    pins(qts, led);
    pins(qts, led | PIN_SK);
}

static unsigned do_pin(QTestState *qts)
{
    return qtest_readb(qts, AUX) >> 4 & 1;
}

static uint16_t ee_sample(QTestState *qts, unsigned led)
{
    uint16_t value = 0;

    for (int i = 0; i < 16; i++) {
        pins(qts, led | PIN_CS);
        pins(qts, led | PIN_CS | PIN_SK);
        value = value << 1 | do_pin(qts);
    }
    return value;
}

static uint16_t ee_read(QTestState *qts, unsigned word)
{
    uint16_t value;

    ee_start(qts, 0);
    ee_instruction(qts, 0, HPC1_EEPROM_OP_READ, word);
    value = ee_sample(qts, 0);
    ee_drop_cs(qts, 0);
    return value;
}

static void ee_command(QTestState *qts, uint16_t op)
{
    ee_start(qts, 0);
    ee_instruction(qts, 0, op, 0);
    ee_drop_cs(qts, 0);
}

/* A write-type instruction as the PROM issues it; returns DO afterwards. */
static unsigned ee_cycle(QTestState *qts, uint16_t op, unsigned word,
                         uint16_t value)
{
    unsigned ready;

    ee_start(qts, 0);
    ee_instruction(qts, 0, op, word);
    ee_shift(qts, 0, value, 15, 0);
    pins(qts, PIN_CS | PIN_SK);
    g_assert_cmpuint(do_pin(qts), ==, 0);
    ee_drop_cs(qts, 0);
    pins(qts, PIN_SK | PIN_CS);
    ready = do_pin(qts);
    ee_drop_cs(qts, 0);
    return ready;
}

static unsigned ee_write_cycle(QTestState *qts, unsigned word, uint16_t value)
{
    return ee_cycle(qts, HPC1_EEPROM_OP_WRITE, word, value);
}

static void ee_write(QTestState *qts, unsigned word, uint16_t value)
{
    ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
    g_assert_cmpuint(ee_write_cycle(qts, word, value), ==, 1);
    ee_command(qts, HPC1_EEPROM_OP_WRITE_DISABLE);
}

/* The store file nvram0 is the EEPROM: read whole, kept current per word. */
static char *write_store(const char *name, const uint8_t *bytes)
{
    g_autofree uint8_t *zeros = g_malloc0(256);
    char *path = g_build_filename(tmpdir, name, NULL);

    g_assert_true(g_file_set_contents(path,
                                      (const char *)(bytes ? bytes : zeros),
                                      256, NULL));
    return path;
}

static void read_store(const char *path, uint8_t *out)
{
    g_autofree char *data = NULL;
    gsize len;

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, 256);
    memcpy(out, data, 256);
}

static const char *store_args(const char *path, GString *out)
{
    g_string_append_printf(out,
                           "-blockdev driver=file,node-name=nv,filename=%s",
                           path);
    return out->str;
}

static QTestState *start_store(const char *path, const char *machine)
{
    g_autofree char *prom = write_prom("spin.bin", spin_code,
                                       ARRAY_SIZE(spin_code));
    g_autoptr(GString) blockdev = g_string_new("");

    return qtest_initf("-M indigo,nvram0=nv%s -bios %s %s", machine, prom,
                       store_args(path, blockdev));
}

static char *qom_string(QTestState *qts, const char *path, const char *prop)
{
    QDict *resp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                            "{'path': %s, 'property': %s}}", path, prop);
    char *value = g_strdup(qdict_get_str(resp, "return"));

    qobject_unref(resp);
    return value;
}

static void test_eeprom_store(void)
{
    static const uint8_t default_mac[6] = {
        0x08, 0x00, 0x69, 0xe1, 0x00, 0x00
    };
    g_autofree char *path = write_store("store.bin", NULL);
    uint8_t file[256];
    QTestState *qts;

    /* A new store is zeros: the file wins over the part's all-ones default. */
    qts = start_store(path, "");
    read_store(path, file);
    g_assert_cmpint(memcmp(file + 250, default_mac, 6), ==, 0);
    g_assert_cmpuint(ee_read(qts, 0), ==, 0);
    g_assert_cmpuint(ee_read(qts, 1), ==, 0);
    g_assert_cmphex(ee_read(qts, STATION_WORD), ==, 0x0800);

    /* A programmed word reaches the file. */
    ee_write(qts, 7, 0xbeef);
    read_store(path, file);
    g_assert_cmphex(file[14], ==, 0xbe);
    g_assert_cmphex(file[15], ==, 0xef);
    /* Write-all rewrites every word, the address bytes with them. */
    ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
    g_assert_cmpuint(ee_cycle(qts, HPC1_EEPROM_OP_WRITE_ALL, 0, 0x5a5a), ==, 1);
    ee_command(qts, HPC1_EEPROM_OP_WRITE_DISABLE);
    read_store(path, file);
    for (unsigned i = 0; i < 256; i++) {
        g_assert_cmphex(file[i], ==, 0x5a);
    }
    /* What the PROM leaves after it finds the image invalid, via the pins. */
    ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
    g_assert_cmpuint(ee_cycle(qts, HPC1_EEPROM_OP_WRITE_ALL, 0, 0), ==, 1);
    g_assert_cmpuint(ee_write_cycle(qts, 0, 0xa306), ==, 1);
    ee_command(qts, HPC1_EEPROM_OP_WRITE_DISABLE);
    read_store(path, file);
    g_assert_cmphex(file[0], ==, 0xa3);
    g_assert_cmphex(file[1], ==, 0x06);
    for (unsigned i = 2; i < 256; i++) {
        g_assert_cmphex(file[i], ==, 0);
    }
    /* A reset keeps the contents, in the part and in the file. */
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(ee_read(qts, 0), ==, 0xa306);
    qtest_quit(qts);

    /* The next start reads the file back; its blank address is seeded again. */
    qts = start_store(path, "");
    g_assert_cmphex(ee_read(qts, 0), ==, 0xa306);
    g_assert_cmphex(ee_read(qts, 1), ==, 0);
    g_assert_cmphex(ee_read(qts, STATION_WORD), ==, 0x0800);
    qtest_quit(qts);
    unlink(path);
}

/* A store that holds an address keeps it; mac= may only agree with it. */
static void test_eeprom_store_address(void)
{
    static const uint8_t held[6] = { 0x08, 0x00, 0x69, 0xaa, 0xbb, 0xcc };
    g_autofree uint8_t *image = g_malloc0(256);
    g_autofree char *prom = write_prom("spin.bin", spin_code,
                                       ARRAY_SIZE(spin_code));
    g_autofree char *path = NULL;
    g_autofree char *mac = NULL;
    g_autofree char *seeded = NULL;
    g_autofree char *blockdev = NULL;
    uint8_t before[256], after[256];
    QTestState *qts;

    memcpy(image, "\xa3\x06", 2);
    memcpy(image + 250, held, 6);
    path = write_store("held.bin", image);
    read_store(path, before);

    /* No mac=: the NIC and the machine take the file's address, which stays. */
    qts = start_store(path, "");
    mac = qom_string(qts, "/machine/enet", "mac");
    g_assert_cmpstr(mac, ==, "08:00:69:aa:bb:cc");
    g_free(mac);
    mac = qom_string(qts, "/machine", "mac");
    g_assert_cmpstr(mac, ==, "08:00:69:aa:bb:cc");
    g_assert_cmphex(ee_read(qts, STATION_WORD + 1), ==, 0x69aa);
    qtest_quit(qts);
    read_store(path, after);
    g_assert_cmpint(memcmp(before, after, 256), ==, 0);

    /* The same address given as mac= is fine. */
    qts = start_store(path, ",mac=08:00:69:aa:bb:cc");
    qtest_quit(qts);

    /* Another one is refused, and the file stays as it was. */
    blockdev = g_strdup_printf("driver=file,node-name=nv,filename=%s", path);
    {
        const char *refused[] = {
            qtest_qemu_binary(NULL), "-M",
            "indigo,nvram0=nv,mac=08:00:69:11:22:33", "-bios", prom,
            "-blockdev", blockdev, "-display", "none", "-S", "-qmp", "stdio",
            NULL,
        };

        assert_qtest_launch_rejected(refused,
            "conflicts with the station address 08:00:69:aa:bb:cc that "
            "nvram0 holds");
    }
    read_store(path, after);
    g_assert_cmpint(memcmp(before, after, 256), ==, 0);

    /* A blank file takes an explicit mac= and keeps it. */
    unlink(path);
    g_free(path);
    path = write_store("blank.bin", NULL);
    qts = start_store(path, ",mac=08:00:69:11:22:33");
    read_store(path, after);
    seeded = g_strdup_printf("%02x:%02x:%02x:%02x:%02x:%02x", after[250],
                             after[251], after[252], after[253], after[254],
                             after[255]);
    g_assert_cmpstr(seeded, ==, "08:00:69:11:22:33");
    qtest_quit(qts);
    unlink(path);
}

static void test_endian(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "endian.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);

    /* Every channel big-endian, and an HPC1: revision bits 7:6 are not 1. */
    g_assert_cmphex(rd(qts, HPC1_ENDIAN_OFFSET), ==, 0);
    wr(qts, HPC1_ENDIAN_OFFSET, 0x1f);
    g_assert_cmphex(rd(qts, HPC1_ENDIAN_OFFSET), ==, 0x1f);
    wr(qts, HPC1_ENDIAN_OFFSET, 0);
    g_assert_cmphex(rd(qts, HPC1_ENDIAN_OFFSET), ==, 0);
    /* The revision survives any store. */
    wr(qts, HPC1_ENDIAN_OFFSET, 0xdf);
    g_assert_cmphex(rd(qts, HPC1_ENDIAN_OFFSET), ==, 0x1f);
    /* The byte the PROM and kernel store to is the low one. */
    qtest_writeb(qts, HPC1 + HPC1_ENDIAN_OFFSET + 3, 0);
    g_assert_cmphex(qtest_readb(qts, HPC1 + HPC1_ENDIAN_OFFSET + 3), ==, 0);
    qtest_writeb(qts, HPC1 + HPC1_ENDIAN_OFFSET + 3, 0x0a);
    g_assert_cmphex(rd(qts, HPC1_ENDIAN_OFFSET), ==, 0x0a);
    /* Another byte of the word, or bit 5, is not a register bit. */
    qtest_writeb(qts, HPC1 + HPC1_ENDIAN_OFFSET, 0xff);
    wr(qts, HPC1_ENDIAN_OFFSET, 0x20);
    g_assert_cmphex(rd(qts, HPC1_ENDIAN_OFFSET), ==, 0);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "write at 0xc0: ReservedBits"), ==, 1);
}

static void test_parallel_pointer(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "parallel.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);

    /* The PROM's walking one, from bit 27 down to bit 0. */
    for (uint32_t bit = 1u << 27; bit; bit >>= 1) {
        wr(qts, HPC1_PAR_CBP_OFFSET, bit);
        g_assert_cmphex(rd(qts, HPC1_PAR_CBP_OFFSET), ==, bit);
    }
    wr(qts, HPC1_PAR_CBP_OFFSET, 0x0fffffff);
    g_assert_cmphex(rd(qts, HPC1_PAR_CBP_OFFSET), ==, 0x0fffffff);
    /* Bits above 27 are not stored. */
    wr(qts, HPC1_PAR_CBP_OFFSET, 0xf0000000);
    g_assert_cmphex(rd(qts, HPC1_PAR_CBP_OFFSET), ==, 0);
    /* The rest of the channel is a logged placeholder. */
    wr(qts, HPC1_PAR_CTRL_OFFSET, 0x90);
    g_assert_cmphex(rd(qts, HPC1_PAR_CTRL_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, HPC1_PAR_BC_OFFSET), ==, 0);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "write at 0xac: ReservedBits"), ==, 1);
    g_assert_cmpuint(count(text, "write at 0xb4: Unimplemented"), ==, 1);
    g_assert_cmpuint(count(text, "read at 0xb4: Unimplemented"), ==, 1);
    g_assert_cmpuint(count(text, "read at 0xa8: Unimplemented"), ==, 1);
}

static void test_eeprom_blank(void)
{
    QTestState *qts = start("");

    /* A blank part reads all ones, so the PROM finds its checksum wrong. */
    for (unsigned w = 0; w < WORDS; w++) {
        bool station = w >= STATION_WORD && w < STATION_WORD + 3;

        g_assert_cmphex(ee_read(qts, w), ==,
                        station ? station_words[w - STATION_WORD] : 0xffff);
    }
    qtest_quit(qts);
}

static void test_eeprom_write(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "eeprom.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);

    /* Without write-enable a write does not stick. */
    ee_write_cycle(qts, 3, 0x1234);
    g_assert_cmphex(ee_read(qts, 3), ==, 0xffff);

    ee_write(qts, 3, 0x1234);
    ee_write(qts, 0, 0xa55a);
    ee_write(qts, WORDS - 1, 0x8001);
    g_assert_cmphex(ee_read(qts, 3), ==, 0x1234);
    g_assert_cmphex(ee_read(qts, 0), ==, 0xa55a);
    g_assert_cmphex(ee_read(qts, WORDS - 1), ==, 0x8001);
    g_assert_cmphex(ee_read(qts, 4), ==, 0xffff);

    /* Write-disable locks it again; write-all fills it (inferred). */
    ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
    ee_command(qts, HPC1_EEPROM_OP_WRITE_DISABLE);
    ee_write_cycle(qts, 3, 0);
    g_assert_cmphex(ee_read(qts, 3), ==, 0x1234);
    ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
    ee_start(qts, 0);
    ee_instruction(qts, 0, HPC1_EEPROM_OP_WRITE_ALL, 0);
    ee_shift(qts, 0, 0x0f0f, 15, 0);
    pins(qts, PIN_CS | PIN_SK);
    ee_drop_cs(qts, 0);
    g_assert_cmphex(ee_read(qts, 77), ==, 0x0f0f);
    g_assert_cmphex(ee_read(qts, 3), ==, 0x0f0f);

    /* Instructions the model does not run change nothing and are logged. */
    ee_start(qts, 0);
    ee_instruction(qts, 0, 0xe000, 3);                    /* erase */
    ee_drop_cs(qts, 0);
    g_assert_cmphex(ee_read(qts, 3), ==, 0x0f0f);
    ee_start(qts, PIN_LED);
    ee_instruction(qts, PIN_LED, HPC1_EEPROM_OP_PROTECT_CLEAR, 0);
    ee_drop_cs(qts, PIN_LED);
    /* The protect register reads as eight ones, then zeros. */
    ee_start(qts, PIN_LED);
    ee_instruction(qts, PIN_LED, HPC1_EEPROM_OP_READ, 0);
    g_assert_cmphex(ee_sample(qts, PIN_LED), ==, 0xff00);
    ee_drop_cs(qts, PIN_LED);
    ee_start(qts, 0);
    ee_instruction(qts, 0, HPC1_EEPROM_OP_READ, WORDS);   /* past the end */
    g_assert_cmphex(ee_sample(qts, 0), ==, 0);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "write at 0x1bf: EepromOp(e060)"), ==, 1);
    g_assert_cmpuint(count(text, "write at 0x1bf: EepromOp(ffe0)"), ==, 1);
    g_assert_cmpuint(count(text, "write at 0x1bf: EepromOp(d000)"), ==, 1);
}

/* The PROM raises chip select, then clocks zeros while it polls for ready. */
static void test_eeprom_ready(void)
{
    QTestState *qts = start("");

    ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
    ee_start(qts, 0);
    ee_instruction(qts, 0, HPC1_EEPROM_OP_WRITE, 5);
    ee_shift(qts, 0, 0x1234, 15, 0);
    pins(qts, PIN_CS | PIN_SK);
    ee_drop_cs(qts, 0);
    pins(qts, 0);
    pins(qts, PIN_CS);
    g_assert_cmpuint(do_pin(qts), ==, 1);
    pins(qts, PIN_CS | PIN_SK);
    g_assert_cmpuint(do_pin(qts), ==, 1);
    pins(qts, PIN_CS);
    pins(qts, PIN_CS | PIN_SK);
    g_assert_cmpuint(do_pin(qts), ==, 1);
    /* Chip select cycled without a start bit still shows ready. */
    ee_drop_cs(qts, 0);
    pins(qts, 0);
    pins(qts, PIN_CS);
    g_assert_cmpuint(do_pin(qts), ==, 1);
    /* Only a start bit clears it. */
    pins(qts, PIN_CS | PIN_DI);
    pins(qts, PIN_CS | PIN_DI | PIN_SK);
    g_assert_cmpuint(do_pin(qts), ==, 0);
    /* Chip select cycled again reads busy: nothing is being programmed. */
    ee_drop_cs(qts, 0);
    pins(qts, 0);
    pins(qts, PIN_CS);
    g_assert_cmpuint(do_pin(qts), ==, 0);
    qtest_quit(qts);
}

/* A reference 93C56 in C, run against the model with a scripted sequence. */
static void test_eeprom_model(void)
{
    uint16_t ref[WORDS];
    bool enabled = false;
    QTestState *qts = start("");
    uint32_t seed = 12345;

    memset(ref, 0xff, sizeof(ref));
    memcpy(ref + STATION_WORD, station_words, sizeof(station_words));
    for (int i = 0; i < 60; i++) {
        unsigned word;
        uint16_t value;

        seed = seed * 1103515245 + 12345;
        word = seed >> 16 & (WORDS - 1);
        value = seed >> 8;
        switch (seed >> 28 & 3) {
        case 0:
            enabled = true;
            ee_command(qts, HPC1_EEPROM_OP_WRITE_ENABLE);
            break;
        case 1:
            enabled = false;
            ee_command(qts, HPC1_EEPROM_OP_WRITE_DISABLE);
            break;
        case 2:
            ee_write_cycle(qts, word, value);
            if (enabled) {
                ref[word] = value;
            }
            break;
        default:
            g_assert_cmphex(ee_read(qts, word), ==, ref[word]);
        }
    }
    for (unsigned w = 0; w < WORDS; w++) {
        g_assert_cmphex(ee_read(qts, w), ==, ref[w]);
    }
    qtest_quit(qts);
}

static void test_aux_pins(void)
{
    QTestState *qts = start("");

    /* Bit 0 is the console LED; the four pins read back as written. */
    pins(qts, PIN_LED);
    g_assert_cmphex(qtest_readb(qts, AUX), ==, PIN_LED);
    pins(qts, PIN_LED | PIN_CS | PIN_SK | PIN_DI);
    g_assert_cmphex(qtest_readb(qts, AUX), ==,
                    PIN_LED | PIN_CS | PIN_SK | PIN_DI);
    /* DO is read-only, and bits 7:5 are not there. */
    pins(qts, PIN_DO | 0xe0);
    g_assert_cmphex(qtest_readb(qts, AUX), ==, 0);
    qtest_quit(qts);
}

static void test_board_revision(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "rev.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);
    const char *refused[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", NULL,
        "-global", "sgi-hpc1.board-rev=8", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    g_autofree char *prom = write_prom("rev.bin", spin_code,
                                       ARRAY_SIZE(spin_code));

    /* The word is read inverted: strap 0 reads with bits 14:12 all set. */
    g_assert_cmphex(rd(qts, HPC1_BOARD_REV_OFFSET), ==, 0x7000);
    wr(qts, HPC1_BOARD_REV_OFFSET, 0);
    g_assert_cmphex(rd(qts, HPC1_BOARD_REV_OFFSET), ==, 0x7000);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "write at 0x50000: ReadOnly"), ==, 1);

    qts = qtest_initf("-M indigo -bios %s -global sgi-hpc1.board-rev=5",
                      prom);
    g_assert_cmphex(rd(qts, HPC1_BOARD_REV_OFFSET), ==, 0x2000);
    qtest_quit(qts);

    refused[4] = prom;
    assert_qtest_launch_rejected(refused, "board-rev must be 0 to 7");
}

/* Run @code on the processor; return the marker the guest left in memory. */
static uint32_t run_guest(const uint32_t *code, size_t words)
{
    g_autofree char *prom = write_prom("guest.bin", code, words);
    QTestState *qts = qtest_initf("-M indigo -bios %s -accel tcg", prom);
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    uint32_t marker = 0;

    while (g_get_monotonic_time() < deadline) {
        if (qtest_readl(qts, RAM_BASE) == 0x600df00d) {
            marker = 0x600df00d;
            break;
        }
        if (qtest_readl(qts, RAM_BASE + 0x20) == 0xe0e0e0e0) {
            marker = 0xe0e0e0e0;
            break;
        }
        g_usleep(1000);
    }
    qtest_quit(qts);
    return marker;
}

/* Map RAM, make one access at @base plus @insn's offset, then mark. */
static uint32_t access_outcome(uint32_t lui, uint32_t insn)
{
    const uint32_t code[] = {
        0x3c18bfa0,     /* lui   t8, 0xbfa0      the memory controller */
        0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
        0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
        lui,            /* lui   t0, base */
        insn,
        0x3c0aa800,     /* lui   t2, 0xa800      kseg1 view of RAM_BASE */
        0x3c0b600d,     /* lui   t3, 0x600d */
        0x356bf00d,     /* ori   t3, t3, 0xf00d */
        0xad4b0000,     /* sw    t3, 0(t2) */
        0x1000ffff,     /* b     . */
        0x00000000,     /* nop */
    };

    return run_guest(code, ARRAY_SIZE(code));
}

static void test_empty_slots(void)
{
    /* A guarded probe of an empty slot, a read or a write, bus-errors. */
    g_assert_cmphex(access_outcome(0x3c08bfb0, 0x8d090000), ==, 0xe0e0e0e0);
    g_assert_cmphex(access_outcome(0x3c08bfb0, 0xad000010), ==, 0xe0e0e0e0);
    g_assert_cmphex(access_outcome(0x3c08bf98, 0x8d090000), ==, 0xe0e0e0e0);
    g_assert_cmphex(access_outcome(0x3c08bf98, 0xad000010), ==, 0xe0e0e0e0);
    /* The first controller answers the same probes. */
    g_assert_cmphex(access_outcome(0x3c08bfb8, 0x8d090000), ==, 0x600df00d);
    g_assert_cmphex(access_outcome(0x3c08bfb8, 0xad000010), ==, 0x600df00d);
}

static void test_placeholders(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "placeholder.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);

    /* A polling loop logs once; a walk through unmodelled words is capped. */
    for (int i = 0; i < 1000; i++) {
        g_assert_cmphex(rd(qts, HPC1_SCSI_FIFO_PTR_OFFSET), ==, 0);
    }
    wr(qts, HPC1_SCSI_FIFO_PTR_OFFSET, 0);
    for (unsigned off = 0x20000; off < 0x30000; off += 4) {
        wr(qts, off, 0xffffff);
    }
    /* INT2's bytes inside the window are not the HPC1's. */
    qtest_writeb(qts, HPC1 + 0x1c7, 0x5a);
    g_assert_cmphex(qtest_readb(qts, HPC1 + 0x1c7), ==, 0x5a);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "read at 0x98: Unimplemented"), ==, 1);
    g_assert_cmpuint(count(text, "write at 0x98: Unimplemented"), ==, 1);
    g_assert_cmpuint(count(text, "sgi-hpc1:"), <=, 258);
    g_assert_cmpuint(count(text, "further refused accesses"), ==, 1);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "hpc1.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    wr(from, HPC1_ENDIAN_OFFSET, 0x15);
    wr(from, HPC1_PAR_CBP_OFFSET, 0x0123456);
    ee_write(from, 7, 0xbeef);
    /* In the middle of a read instruction: start bit and three more. */
    ee_start(from, 0);
    ee_shift(from, 0, (HPC1_EEPROM_OP_READ | 7 << 5) >> 5, 10, 7);

    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    g_assert_cmphex(rd(to, HPC1_ENDIAN_OFFSET), ==, 0x15);
    g_assert_cmphex(rd(to, HPC1_PAR_CBP_OFFSET), ==, 0x0123456);
    ee_shift(to, 0, (HPC1_EEPROM_OP_READ | 7 << 5) >> 5, 6, 0);
    pins(to, PIN_CS | PIN_SK);
    g_assert_cmphex(ee_sample(to, 0), ==, 0xbeef);
    ee_drop_cs(to, 0);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

/* After a migration the destination's store holds what came across. */
static void test_migration_store(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "hpc1.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *a = write_store("from.bin", NULL);
    g_autofree char *b = write_store("to.bin", NULL);
    QTestState *from = start_store(a, "");
    g_autoptr(GString) blockdev = g_string_new("-incoming defer ");
    g_autofree char *prom = write_prom("spin.bin", spin_code,
                                       ARRAY_SIZE(spin_code));
    QTestState *to;
    uint8_t fa[256], fb[256];

    ee_write(from, 9, 0x1111);
    to = qtest_initf("-M indigo,nvram0=nv -bios %s -incoming defer "
                     "-blockdev driver=file,node-name=nv,filename=%s", prom, b);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");
    g_assert_cmphex(ee_read(to, 9), ==, 0x1111);
    read_store(a, fa);
    read_store(b, fb);
    g_assert_cmpint(memcmp(fa, fb, 256), ==, 0);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    unlink(a);
    unlink(b);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = {
        "spin.bin", "guest.bin", "rev.bin", "endian.log", "parallel.log",
        "eeprom.log", "rev.log", "placeholder.log", "hpc1.sock",
    };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-hpc1-XXXXXX", NULL);
    qtest_add_func("/sgi-hpc1/endian", test_endian);
    qtest_add_func("/sgi-hpc1/parallel-pointer", test_parallel_pointer);
    qtest_add_func("/sgi-hpc1/eeprom-blank", test_eeprom_blank);
    qtest_add_func("/sgi-hpc1/eeprom-write", test_eeprom_write);
    qtest_add_func("/sgi-hpc1/eeprom-ready", test_eeprom_ready);
    qtest_add_func("/sgi-hpc1/eeprom-model", test_eeprom_model);
    qtest_add_func("/sgi-hpc1/eeprom-store", test_eeprom_store);
    qtest_add_func("/sgi-hpc1/eeprom-store-address", test_eeprom_store_address);
    qtest_add_func("/sgi-hpc1/aux-pins", test_aux_pins);
    qtest_add_func("/sgi-hpc1/board-revision", test_board_revision);
    qtest_add_func("/sgi-hpc1/empty-slots", test_empty_slots);
    qtest_add_func("/sgi-hpc1/placeholders", test_placeholders);
    qtest_add_func("/sgi-hpc1/migration", test_migration);
    qtest_add_func("/sgi-hpc1/migration-store", test_migration_store);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
