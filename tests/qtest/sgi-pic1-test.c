/* SPDX-License-Identifier: BSD-3-Clause */
/* Register-contract tests of the R3000 Indigo's PIC1, against pic1.rst. */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"

#define PIC1        UINT64_C(0x1fa00000)
#define PROM_SIZE   262144
#define MIB         UINT64_C(0x100000)
#define OPTION_SLOT UINT64_C(0x1f400000)

#define CPUCTRL         0x00000
#define MODE            0x00004
#define SYSID           0x00008
#define MEMCFG0         0x10000
#define MEMCFG1         0x10004
#define PARITY_ERROR    0x10200
#define PARITY_CLEAR    0x10210
#define GIO_SLOT0       0x20000
#define GIO_SLOT1       0x20004
#define GIO_BURST       0x20008
#define GIO_DELAY       0x2000c
#define TW_MASK         0x80008
#define TW_SUBS         0x8000c
#define DABR            0xa0000
#define GDMA_START      0xa0100

#define CPUCTRL_MPR         (1u << 10)
#define CPUCTRL_GFX_RESET_N (1u << 15)
#define SYSID_FP_PIN        (1u << 0)
#define SYSID_GDMA_DONE     (1u << 3)
#define SYSID_REV_SHIFT     6

#define OUT_BUS_ERROR   0
#define OUT_GFX_RESET   1

/* The PROM's own words: the probe windows, and a settled layout. */
#define MEMCFG_ABSENT   0x003f003f
#define BANKS_PROBE0    0x0f000f10
#define BANKS_PROBE1    0x0f200f30

typedef struct {
    QTestState *qts;
    char *dir, *prom, *log;
} Pic1;

static Pic1 *start(unsigned ram_mib, const char *extra)
{
    Pic1 *p = g_new0(Pic1, 1);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);

    p->dir = g_dir_make_tmp("sgi-pic1-XXXXXX", NULL);
    p->prom = g_build_filename(p->dir, "prom.bin", NULL);
    p->log = g_build_filename(p->dir, "log.txt", NULL);
    g_assert_true(g_file_set_contents(p->prom, (char *)image, PROM_SIZE,
                                      NULL));
    p->qts = qtest_initf("-M indigo-r3000 -m %uM -bios %s "
                         "-d guest_errors,unimp -D %s %s",
                         ram_mib, p->prom, p->log, extra);
    return p;
}

/* Stop the machine and return its log. */
static char *finish(Pic1 *p)
{
    char *text = NULL;

    qtest_quit(p->qts);
    g_assert_true(g_file_get_contents(p->log, &text, NULL, NULL));
    unlink(p->log);
    unlink(p->prom);
    rmdir(p->dir);
    g_free(p->log);
    g_free(p->prom);
    g_free(p->dir);
    g_free(p);
    return text;
}

static void quit(Pic1 *p)
{
    g_free(finish(p));
}

static uint32_t rd(Pic1 *p, uint64_t off)
{
    return qtest_readl(p->qts, PIC1 + off);
}

static void wr(Pic1 *p, uint64_t off, uint32_t v)
{
    qtest_writel(p->qts, PIC1 + off, v);
}

static uint32_t mem_rd(Pic1 *p, uint64_t addr)
{
    return qtest_readl(p->qts, addr);
}

static void mem_wr(Pic1 *p, uint64_t addr, uint32_t v)
{
    qtest_writel(p->qts, addr, v);
}

static void test_reset_values(void)
{
    Pic1 *p = start(32, "");
    uint32_t sysid = rd(p, SYSID);

    g_assert_cmphex(rd(p, CPUCTRL), ==, 0);
    g_assert_cmphex(rd(p, MODE), ==, 0);
    g_assert_cmphex(rd(p, MEMCFG0), ==, 0);
    g_assert_cmphex(rd(p, MEMCFG1), ==, 0);
    g_assert_cmphex(rd(p, GIO_SLOT0), ==, 0);
    g_assert_cmphex(rd(p, GIO_BURST), ==, 0);
    g_assert_cmphex(rd(p, DABR), ==, 0);
    /* FPPRES reads clear with the R3010 fitted; the revision is non-zero. */
    g_assert_cmphex(sysid & SYSID_FP_PIN, ==, 0);
    g_assert_cmphex(sysid >> SYSID_REV_SHIFT & 7, ==, 2);
    g_assert_cmphex(sysid & SYSID_GDMA_DONE, ==, 0);
    quit(p);
}

static void test_cpuctrl(void)
{
    Pic1 *p = start(32, "");

    /* The PROM's first store, then single bits by read-modify-write. */
    wr(p, CPUCTRL, 0x0c00);
    g_assert_cmphex(rd(p, CPUCTRL), ==, 0x0c00);
    wr(p, CPUCTRL, rd(p, CPUCTRL) & ~CPUCTRL_MPR);
    g_assert_cmphex(rd(p, CPUCTRL), ==, 0x0800);
    wr(p, CPUCTRL, rd(p, CPUCTRL) | CPUCTRL_MPR);
    g_assert_cmphex(rd(p, CPUCTRL), ==, 0x0c00);
    /* Sixteen bits are named, and no more are kept. */
    wr(p, CPUCTRL, 0xffffffff);
    g_assert_cmphex(rd(p, CPUCTRL), ==, 0xffff);
    quit(p);
}

static void test_read_only_registers(void)
{
    Pic1 *p = start(32, "");
    uint32_t sysid = rd(p, SYSID);
    g_autofree char *log = NULL;

    wr(p, MODE, 0xffffffff);
    wr(p, SYSID, 0xffffffff);
    g_assert_cmphex(rd(p, MODE), ==, 0);
    g_assert_cmphex(rd(p, SYSID), ==, sysid);
    g_assert_cmphex(rd(p, PARITY_ERROR), ==, 0);
    log = finish(p);
    g_assert_nonnull(strstr(log, "write at 0x4 refused: ReadOnly"));
    g_assert_nonnull(strstr(log, "write at 0x8 refused: ReadOnly"));
}

/* The PROM stores 0xf in dabr and requires its first byte to read zero. */
static void test_byte_lanes(void)
{
    Pic1 *p = start(32, "");

    wr(p, DABR, 0xf);
    g_assert_cmphex(qtest_readb(p->qts, PIC1 + DABR), ==, 0);
    g_assert_cmphex(qtest_readb(p->qts, PIC1 + DABR + 3), ==, 0xf);
    g_assert_cmphex(qtest_readw(p->qts, PIC1 + DABR + 2), ==, 0xf);
    /* A byte store takes its own lane and leaves the others. */
    qtest_writeb(p->qts, PIC1 + DABR + 1, 0xa5);
    g_assert_cmphex(rd(p, DABR), ==, 0x00a5000f);
    quit(p);
}

static void test_gio_registers(void)
{
    Pic1 *p = start(32, "");

    /* Two bits of each slot register are implemented. */
    wr(p, GIO_SLOT0, 3);
    g_assert_cmphex(rd(p, GIO_SLOT0), ==, 3);
    wr(p, GIO_SLOT0, 0xfffffffc);
    g_assert_cmphex(rd(p, GIO_SLOT0), ==, 0);
    wr(p, GIO_SLOT1, 1);
    g_assert_cmphex(rd(p, GIO_SLOT1), ==, 1);
    /* The timing registers keep a byte. */
    wr(p, GIO_BURST, 0xa5);
    wr(p, GIO_DELAY, 0xf2);
    g_assert_cmphex(rd(p, GIO_BURST), ==, 0xa5);
    g_assert_cmphex(rd(p, GIO_DELAY), ==, 0xf2);
    wr(p, GIO_BURST, 0x1ff);
    g_assert_cmphex(rd(p, GIO_BURST), ==, 0xff);
    /* The diagnostic's pattern test of the three-way registers. */
    wr(p, TW_MASK, 0xa5a5a5a5);
    wr(p, TW_SUBS, 0x5a5a5a5a);
    g_assert_cmphex(rd(p, TW_MASK), ==, 0xa5a5a5a5);
    g_assert_cmphex(rd(p, TW_SUBS), ==, 0x5a5a5a5a);
    quit(p);
}

static const char *bank_prop(unsigned bank)
{
    static const char *const names[] = {
        "bank0-mib", "bank1-mib", "bank2-mib"
    };

    return names[bank];
}

static unsigned bank_mib(Pic1 *p, unsigned bank)
{
    QDict *r = qtest_qmp(p->qts, "{'execute': 'qom-get', 'arguments': "
                         "{'path': '/machine/pic1', 'property': %s}}",
                         bank_prop(bank));
    unsigned mib = qdict_get_int(r, "return");

    qobject_unref(r);
    return mib;
}

/* The RAM size is split into at most three banks, the largest first. */
static void test_bank_split(void)
{
    static const struct { unsigned ram, bank[3]; } cases[] = {
        { 32, { 32, 0, 0 } }, { 24, { 16, 8, 0 } }, { 48, { 32, 16, 0 } },
        { 80, { 32, 32, 16 } }, { 96, { 32, 32, 32 } }, { 12, { 8, 4, 0 } },
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        Pic1 *p = start(cases[i].ram, "");

        for (unsigned b = 0; b < 3; b++) {
            g_assert_cmpuint(bank_mib(p, b), ==, cases[i].bank[b]);
        }
        quit(p);
    }
}

/* Descriptors of zero claim 4 MiB at physical zero, and nothing above it. */
static void test_zero_descriptors_at_reset(void)
{
    Pic1 *p = start(32, "");

    mem_wr(p, 0x1000, 0x600df00d);
    g_assert_cmphex(mem_rd(p, 0x1000), ==, 0x600df00d);
    mem_wr(p, 4 * MIB, 0x600df00d);
    g_assert_cmphex(mem_rd(p, 4 * MIB), ==, 0);
    quit(p);
}

/* Banks of 32 and 16 MiB sit largest first from physical 0. */
static void test_placed_banks(void)
{
    Pic1 *p = start(48, "");

    /* Bank 0: 32 MiB at 0 (size code 7); bank 1: 16 MiB at 32 MiB (code 3). */
    wr(p, MEMCFG0, 0x07000308);
    wr(p, MEMCFG1, MEMCFG_ABSENT);
    g_assert_cmphex(rd(p, MEMCFG0), ==, 0x07000308);
    mem_wr(p, 0, 0x11111111);
    mem_wr(p, 32 * MIB - 4, 0x22222222);
    mem_wr(p, 32 * MIB, 0x33333333);
    mem_wr(p, 48 * MIB - 4, 0x44444444);
    g_assert_cmphex(mem_rd(p, 0), ==, 0x11111111);
    g_assert_cmphex(mem_rd(p, 32 * MIB - 4), ==, 0x22222222);
    g_assert_cmphex(mem_rd(p, 32 * MIB), ==, 0x33333333);
    g_assert_cmphex(mem_rd(p, 48 * MIB - 4), ==, 0x44444444);
    /* No alias at the R4000 board's 128 MiB. */
    g_assert_cmphex(mem_rd(p, 0x08000000), ==, 0);
    /* Memory ends where the banks do. */
    mem_wr(p, 48 * MIB, 0x55555555);
    g_assert_cmphex(mem_rd(p, 48 * MIB), ==, 0);
    quit(p);
}

/* The PROM's probe maps four 64 MiB windows; each wraps at its fitted size. */
static void test_probe_windows(void)
{
    Pic1 *p = start(24, "");
    const uint64_t bank1 = 64 * MIB;

    wr(p, MEMCFG0, BANKS_PROBE0);
    wr(p, MEMCFG1, BANKS_PROBE1);
    g_assert_cmphex(rd(p, MEMCFG0), ==, BANKS_PROBE0);
    g_assert_cmphex(rd(p, MEMCFG1), ==, BANKS_PROBE1);
    /* Bank 0 holds 16 MiB: +4 MiB survives and +16 MiB lands on the base. */
    mem_wr(p, 0, 0x3366cc99);
    mem_wr(p, 4 * MIB, 0xcc993366);
    g_assert_cmphex(mem_rd(p, 0), ==, 0x3366cc99);
    mem_wr(p, 16 * MIB, 0xcc993366);
    g_assert_cmphex(mem_rd(p, 0), ==, 0xcc993366);
    /* Bank 1 holds 8 MiB, so +8 MiB wraps onto its base. */
    mem_wr(p, bank1, 0x3366cc99);
    mem_wr(p, bank1 + 8 * MIB, 0xcc993366);
    g_assert_cmphex(mem_rd(p, bank1), ==, 0xcc993366);
    /* The banks are separate RAM. */
    g_assert_cmphex(mem_rd(p, 0), ==, 0xcc993366);
    mem_wr(p, 0, 0x01234567);
    g_assert_cmphex(mem_rd(p, bank1), ==, 0xcc993366);
    /* Bank 2 has no SIMMs: its window reads zero and drops writes. */
    mem_wr(p, 128 * MIB, 0x3366cc99);
    g_assert_cmphex(mem_rd(p, 128 * MIB), ==, 0);
    mem_wr(p, 192 * MIB, 0x3366cc99);
    g_assert_cmphex(mem_rd(p, 192 * MIB), ==, 0);
    /* Marking a bank absent takes its window away again. */
    wr(p, MEMCFG0, 0x0f00003f);
    g_assert_cmphex(mem_rd(p, bank1), ==, 0);
    g_assert_cmphex(mem_rd(p, 0), ==, 0x01234567);
    quit(p);
}

/* A descriptor's unused bits are not kept. */
static void test_bank_word_mask(void)
{
    Pic1 *p = start(32, "");

    wr(p, MEMCFG0, 0xffffffff);
    g_assert_cmphex(rd(p, MEMCFG0), ==, 0x0f3f0f3f);
    quit(p);
}

/* An access nothing answers raises INT5; parity_clear drops it. */
static void test_bus_error_interrupt(void)
{
    Pic1 *p = start(32, "");

    qtest_irq_intercept_out(p->qts, "/machine/pic1");
    g_assert_false(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    /* A read of an empty option slot, as the kernel's probe does. */
    mem_rd(p, OPTION_SLOT);
    g_assert_true(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    wr(p, PARITY_CLEAR, 0);
    g_assert_false(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    /* So does a write to one, and a byte store clears it too. */
    mem_wr(p, OPTION_SLOT + 0x100, 1);
    g_assert_true(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    qtest_writeb(p->qts, PIC1 + PARITY_CLEAR, 0);
    g_assert_false(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    /* The second HPC1's slot is empty too. */
    mem_rd(p, 0x1fb00000);
    g_assert_true(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    wr(p, PARITY_CLEAR, 0);
    /* The graphics window, which the PROM probes for boards, stays silent. */
    mem_rd(p, 0x1f06a07c);
    mem_wr(p, 0x1f3f8000, 1);
    g_assert_false(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    quit(p);
}

/* The graphics reset line is active while cpuctrl bit 15 is clear. */
static void test_graphics_reset(void)
{
    Pic1 *p = start(32, "");

    qtest_irq_intercept_out(p->qts, "/machine/pic1");
    wr(p, CPUCTRL, CPUCTRL_GFX_RESET_N);
    g_assert_false(qtest_get_irq(p->qts, OUT_GFX_RESET));
    wr(p, CPUCTRL, 0);
    g_assert_true(qtest_get_irq(p->qts, OUT_GFX_RESET));
    wr(p, CPUCTRL, CPUCTRL_GFX_RESET_N);
    g_assert_false(qtest_get_irq(p->qts, OUT_GFX_RESET));
    quit(p);
}

/* What the model leaves out says so, once the guest asks for it. */
static void test_unmodelled_is_logged(void)
{
    Pic1 *p = start(32, "");
    g_autofree char *log = NULL;

    wr(p, CPUCTRL, 1u << 13);
    /* An offset no register uses reads zero and drops writes. */
    g_assert_cmphex(rd(p, 0x40), ==, 0);
    wr(p, 0x40, 1);
    g_assert_cmphex(rd(p, 0x40), ==, 0);
    log = finish(p);
    g_assert_nonnull(strstr(log, "parity is neither generated nor checked"));
    g_assert_nonnull(strstr(log, "read at 0x40 refused: Unmapped"));
}

/* A reset clears the registers, the bank map, INT5 and the graphics line. */
static void test_reset(void)
{
    Pic1 *p = start(48, "");

    qtest_irq_intercept_out(p->qts, "/machine/pic1");
    wr(p, MEMCFG0, 0x07000308);
    wr(p, CPUCTRL, CPUCTRL_GFX_RESET_N);
    wr(p, GIO_BURST, 0xa5);
    mem_wr(p, 32 * MIB, 0x600df00d);
    mem_rd(p, OPTION_SLOT);
    g_assert_true(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    g_assert_false(qtest_get_irq(p->qts, OUT_GFX_RESET));

    qtest_system_reset(p->qts);
    g_assert_cmphex(rd(p, MEMCFG0), ==, 0);
    g_assert_cmphex(rd(p, CPUCTRL), ==, 0);
    g_assert_cmphex(rd(p, GIO_BURST), ==, 0);
    g_assert_cmphex(mem_rd(p, 32 * MIB), ==, 0);
    g_assert_false(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    g_assert_true(qtest_get_irq(p->qts, OUT_GFX_RESET));
    quit(p);
}

static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-pic1-mig-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    Pic1 *from = start(48, "-S");
    Pic1 *to = start(48, "-S -incoming defer");

    wr(from, MEMCFG0, 0x07000308);
    wr(from, CPUCTRL, 0x0c00);
    wr(from, GIO_BURST, 0xa5);
    mem_wr(from, 32 * MIB, 0x600df00d);
    mem_rd(from, OPTION_SLOT);

    /* Intercept before the load, so the line the load drives is seen. */
    qtest_irq_intercept_out(to->qts, "/machine/pic1");
    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");

    g_assert_cmphex(rd(to, MEMCFG0), ==, 0x07000308);
    g_assert_cmphex(rd(to, CPUCTRL), ==, 0x0c00);
    g_assert_cmphex(rd(to, GIO_BURST), ==, 0xa5);
    /* The bank map came across with the registers. */
    g_assert_cmphex(mem_rd(to, 32 * MIB), ==, 0x600df00d);
    mem_wr(to, 48 * MIB, 1);
    g_assert_cmphex(mem_rd(to, 48 * MIB), ==, 0);
    /* So did the pending interrupt: it is high until parity_clear. */
    g_assert_true(qtest_get_irq(to->qts, OUT_BUS_ERROR));
    wr(to, PARITY_CLEAR, 0);
    g_assert_false(qtest_get_irq(to->qts, OUT_BUS_ERROR));

    quit(to);
    quit(from);
    unlink(socket);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-pic1/reset-values", test_reset_values);
    qtest_add_func("/sgi-pic1/cpuctrl", test_cpuctrl);
    qtest_add_func("/sgi-pic1/read-only", test_read_only_registers);
    qtest_add_func("/sgi-pic1/byte-lanes", test_byte_lanes);
    qtest_add_func("/sgi-pic1/gio-registers", test_gio_registers);
    qtest_add_func("/sgi-pic1/bank-split", test_bank_split);
    qtest_add_func("/sgi-pic1/zero-descriptors-at-reset",
                   test_zero_descriptors_at_reset);
    qtest_add_func("/sgi-pic1/placed-banks", test_placed_banks);
    qtest_add_func("/sgi-pic1/probe-windows", test_probe_windows);
    qtest_add_func("/sgi-pic1/bank-word-mask", test_bank_word_mask);
    qtest_add_func("/sgi-pic1/bus-error-interrupt", test_bus_error_interrupt);
    qtest_add_func("/sgi-pic1/graphics-reset", test_graphics_reset);
    qtest_add_func("/sgi-pic1/unmodelled-is-logged", test_unmodelled_is_logged);
    qtest_add_func("/sgi-pic1/reset", test_reset);
    qtest_add_func("/sgi-pic1/migration", test_migration);
    return g_test_run();
}
