/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The Visual Workstation's access log: a flash image makes known port and
 * memory accesses, and the log has to hold them without changing any answer.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "hw/core/registerfields.h"
#include "../../hw/i386/sgi/lithium.h"

#define FLASH_SIZE (512 * 1024)
#define BOOT_AT 0x7c000
#define RESULTS 0x700
#define DONE 0x6ff

typedef struct {
    bool port;
    bool write;
    uint32_t addr;
    unsigned size;
    uint32_t value;
} Probe;

static const Probe probes[] = {
    { true, true, 0x21, 1, 0x55 },          /* master 8259 mask */
    { true, false, 0x21, 1 },
    { true, true, 0xcf8, 4, 0x80002000 },   /* PCI 0:4.0, vendor and device */
    { true, false, 0xcfc, 4 },
    { true, false, 0xcf8, 4 },
    { true, false, 0xcfa, 1 },              /* a byte of the address port */
    { true, false, 0xcfe, 2 },              /* half of the data port */
    { true, false, 0x7e, 1 },               /* the VAPIC port, in a gap */
    { true, false, 0x100, 2 },              /* nothing there */
    { true, false, 0x8000, 4 },             /* bridge A, nothing there */
    { false, false, 0xfc000000, 4 },        /* Lithium bridge window */
    { false, false, 0xfc000002, 2 },
    { false, false, 0xc2000008, 4 },        /* Cobalt processor block */
    { false, false, 0xfee00020, 4 },        /* local APIC id */
    { false, true, 0xfee00080, 4, 0x20 },   /* task priority */
    { false, false, 0xfee00080, 4 },
    { false, false, 0xe0000000, 4 },        /* nothing there */
    { false, false, 0xf0000000, 4 },        /* PCI memory window, empty */
};

static void put(GByteArray *code, const void *bytes, unsigned len)
{
    g_byte_array_append(code, bytes, len);
}

static void put_mov_eax(GByteArray *code, uint32_t value)
{
    uint8_t op[] = { 0x66, 0xb8, 0, 0, 0, 0 };

    stl_le_p(op + 2, value);
    put(code, op, sizeof(op));
}

/* Real-mode code: every probe's result goes to RESULTS + 4 * index. */
static GByteArray *build_code(void)
{
    GByteArray *code = g_byte_array_new();
    static const uint8_t cli = 0xfa, opsize = 0x66, addr32 = 0x67;

    put(code, &cli, 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(probes); i++) {
        const Probe *p = &probes[i];
        uint8_t mov_dx[] = { 0xba, 0, 0 };
        uint8_t store[] = { 0x66, 0xa3, 0, 0 };

        if (p->write) {
            put_mov_eax(code, p->value);
        } else {
            static const uint8_t zero[] = { 0x66, 0x31, 0xc0 };

            put(code, zero, sizeof(zero));
        }
        if (p->port) {
            uint8_t op = p->size == 1 ? (p->write ? 0xee : 0xec)
                                      : (p->write ? 0xef : 0xed);

            stw_le_p(mov_dx + 1, p->addr);
            put(code, mov_dx, sizeof(mov_dx));
            if (p->size == 4) {
                put(code, &opsize, 1);
            }
            put(code, &op, 1);
        } else {
            uint8_t op[5] = { p->size == 1 ? (p->write ? 0xa2 : 0xa0)
                                           : (p->write ? 0xa3 : 0xa1) };

            /* 32-bit offset in real mode; mov to or from %al, %ax or %eax. */
            put(code, &addr32, 1);
            if (p->size == 4) {
                put(code, &opsize, 1);
            }
            stl_le_p(op + 1, p->addr);
            put(code, op, sizeof(op));
        }
        if (!p->write) {
            stw_le_p(store + 2, RESULTS + 4 * i);
            put(code, store, sizeof(store));
        }
    }
    {
        static const uint8_t done[] = { 0xc6, 0x06, DONE & 0xff, DONE >> 8,
                                        0x01, 0xf4 };

        put(code, done, sizeof(done));
    }
    return code;
}

static char *write_flash(const char *dir)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autoptr(GByteArray) code = build_code();
    char *path = g_strdup_printf("%s/probe.bin", dir);

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + BOOT_AT, code->data, code->len);
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    return path;
}

/* Run the image to its marker, and return what each read probe saw. */
static void run(const char *flash, const char *trace, uint32_t *results)
{
    QTestState *qts = qtest_initf("-machine visws320 -nic none -accel tcg "
                                  "-bios %s %s%s", flash,
                                  trace ? "-machine io-trace=" : "",
                                  trace ? trace : "");

    for (unsigned i = 0; i < 500 && !qtest_readb(qts, DONE); i++) {
        g_usleep(20000);
    }
    g_assert_cmphex(qtest_readb(qts, DONE), ==, 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(probes); i++) {
        results[i] = qtest_readl(qts, RESULTS + 4 * i);
    }
    /* Stopping the machine flushes the log. */
    g_free(qtest_hmp(qts, "stop"));
    if (trace) {
        g_autofree char *log = NULL;

        g_assert_true(g_file_get_contents(trace, &log, NULL, NULL));
        g_assert_true(g_str_has_prefix(log, "# visws-io-trace 1 machine="));
    }
    qtest_quit(qts);
}

static bool log_has(const char *log, const Probe *p, uint32_t value)
{
    g_autofree char *line = g_strdup_printf(
        " %s 0x%x %u 0x%x", p->port ? (p->write ? "IOW" : "IOR") :
        (p->write ? "MW" : "MR"), p->addr, p->size, value);

    return strstr(log, line) != NULL;
}

/* One run without the log and one with; the log must hold each access. */
static void access_log(void)
{
    g_autofree char *dir = g_dir_make_tmp("visws-io-trace-XXXXXX", NULL);
    g_autofree char *flash = write_flash(dir);
    g_autofree char *trace = g_strdup_printf("%s/io.trc", dir);
    g_autofree char *log = NULL;
    uint32_t plain[G_N_ELEMENTS(probes)], logged[G_N_ELEMENTS(probes)];

    run(flash, NULL, plain);
    run(flash, trace, logged);
    g_assert_true(g_file_get_contents(trace, &log, NULL, NULL));
    for (unsigned i = 0; i < G_N_ELEMENTS(probes); i++) {
        const Probe *p = &probes[i];
        uint32_t want = p->write ? p->value : plain[i];

        g_assert_cmphex(logged[i], ==, plain[i]);
        g_assert_true(log_has(log, p, want));
    }
    /* The probe values the contract names. */
    g_assert_cmphex(plain[3], ==, 0x71108086);
    g_assert_cmphex(plain[12], ==, 0xa4);
    g_assert_cmphex(plain[16], ==, 0xffffffff);
    g_assert_nonnull(strstr(log, " 0xe0000000 4 0xffffffff unclaimed"));
    /* A write is logged before the read it precedes. */
    g_assert_true(strstr(log, "IOW 0xcf8 4 0x80002000") <
                  strstr(log, "IOR 0xcfc 4 0x71108086"));
    g_assert_nonnull(strstr(log, "# tap port 0x0 0x10000 io"));
    g_assert_nonnull(strstr(log, " apic"));
    unlink(trace);
    unlink(flash);
    rmdir(dir);
}

/* A line into Cobalt logs once per change; a quiet line restated, never. */
static void line_log(void)
{
    g_autofree char *dir = g_dir_make_tmp("visws-io-trace-XXXXXX", NULL);
    g_autofree char *trace = g_strdup_printf("%s/io.trc", dir);
    g_autofree char *log = NULL;
    QTestState *qts = qtest_initf("-machine visws320 -nic none "
                                  "-machine io-trace=%s", trace);
    const char *up, *down, *first;

    qtest_writew(qts, 0xfc000000ULL + A_LITHIUM_INT_ENABLE, 0x00ff);
    qtest_set_irq_in(qts, "/machine/lithium", "unnamed-gpio-in", 4, 1);
    qtest_set_irq_in(qts, "/machine/lithium", "unnamed-gpio-in", 4, 0);
    g_free(qtest_hmp(qts, "stop"));
    g_assert_true(g_file_get_contents(trace, &log, NULL, NULL));
    up = strstr(log, " IRQ+ 0x4 0 0x1 cobalt\n");
    g_assert_nonnull(up);
    down = strstr(up, " IRQ- 0x4 0 0x0 cobalt\n");
    g_assert_nonnull(down);
    g_assert_null(strstr(up + 1, " IRQ+ 0x4 0 0x1 cobalt\n"));
    /* The Super I/O's lines into the 8259 pair log too. */
    g_assert_nonnull(strstr(log, " 0 0x0 isa\n"));
    /* Reset states the 8259's output low again and again. */
    first = strstr(log, " IRQ- 0xc 0 0x0 lithium\n");
    g_assert_nonnull(first);
    g_assert_null(strstr(first + 1, " IRQ- 0xc 0 0x0 lithium\n"));
    qtest_quit(qts);
    unlink(trace);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    if (!qtest_has_accel("tcg")) {
        g_test_message("no TCG");
        return g_test_run();
    }
    qtest_add_func("/visws/io-trace/access-log", access_log);
    qtest_add_func("/visws/io-trace/line-log", line_log);
    return g_test_run();
}
