/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Register-contract tests of the Indigo's MC memory controller, run with the
 * CPU stopped. Expected values are those of hardware/mc.rst.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-migrate.h"
#include "sgi-mc-regs.h"

#define MC_BASE     UINT64_C(0x1fa00000)
#define RAM_BASE    UINT64_C(0x08000000)
#define HIGH_BASE   UINT64_C(0x20000000)
#define PROM_SIZE   524288
#define MIB         UINT64_C(0x100000)
#define ERR_ADDR    (MC_CPU_ERR_STAT_ADDR_INPLACE)
#define GIO_TIME    (MC_GIO_ERR_STAT_TIME_INPLACE)
#define GFX_BASE    UINT64_C(0x1f000000)
#define OPTION_BASE UINT64_C(0x1f400000)
#define OPTION_END  UINT64_C(0x1fa00000)
#define SLOT1_TOP   UINT64_C(0x1f980000)
#define INT2_BASE   UINT64_C(0x1fb801c0)
#define OUT_BUS_ERROR   8
#define OUT_GFX_RESET   9

/* Bank 0 words: a probe window, the same with two sub-banks, a sized bank. */
#define BANK0_PROBE     UINT32_C(0x3f200000)
#define BANK0_PROBE_2   UINT32_C(0x7f200000)

typedef struct {
    QTestState *qts;
    char *dir, *prom, *log;
} Mc;

static Mc *mc_start(unsigned ram_mib, const char *extra)
{
    Mc *m = g_new0(Mc, 1);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);

    m->dir = g_dir_make_tmp("sgi-mc-XXXXXX", NULL);
    m->prom = g_build_filename(m->dir, "prom.bin", NULL);
    m->log = g_build_filename(m->dir, "log.txt", NULL);
    g_assert_true(g_file_set_contents(m->prom, (char *)image, PROM_SIZE,
                                      NULL));
    m->qts = qtest_initf("-M indigo-r4000 -m %uM -bios %s "
                         "-d guest_errors,unimp,invalid_mem -D %s %s",
                         ram_mib, m->prom, m->log, extra);
    /* A stopped machine keeps the virtual clock's timers off. */
    qtest_clock_timers(m->qts, true);
    return m;
}

/* Stop the machine and return its log. */
static char *mc_finish(Mc *m)
{
    char *text = NULL;

    qtest_quit(m->qts);
    g_assert_true(g_file_get_contents(m->log, &text, NULL, NULL));
    unlink(m->log);
    unlink(m->prom);
    rmdir(m->dir);
    g_free(m->log);
    g_free(m->prom);
    g_free(m->dir);
    g_free(m);
    return text;
}

static uint32_t rd(Mc *m, uint64_t off)
{
    return qtest_readl(m->qts, MC_BASE + off);
}

static void wr(Mc *m, uint64_t off, uint32_t v)
{
    qtest_writel(m->qts, MC_BASE + off, v);
}

static uint32_t ram_rd(Mc *m, uint64_t addr)
{
    return qtest_readl(m->qts, addr);
}

static void ram_wr(Mc *m, uint64_t addr, uint32_t v)
{
    qtest_writel(m->qts, addr, v);
}

/* The bank error the controller latched, then cleared for the next check. */
static bool take_bank_error(Mc *m, uint64_t *addr)
{
    bool set = rd(m, MC_CPU_ERR_STAT_OFFSET) & ERR_ADDR;

    if (addr) {
        *addr = rd(m, MC_CPU_ERR_ADDR_OFFSET);
    }
    wr(m, MC_CPU_ERR_STAT_OFFSET, 0);
    return set;
}

/* The DMA engine moves a slice of a transfer per timer tick. */
static void dma_wait(Mc *m)
{
    for (int i = 0; i < 4000 && rd(m, MC_DMA_RUN_OFFSET) &
                                MC_DMA_RUN_RUNNING_INPLACE; i++) {
        qtest_clock_step(m->qts, 1000000);
    }
    g_assert_cmphex(rd(m, MC_DMA_RUN_OFFSET) & MC_DMA_RUN_RUNNING_INPLACE, ==, 0);
}

static void test_reset_values(void)
{
    static const struct {
        uint64_t off;
        uint32_t want;
    } regs[] = {
        { MC_CPUCTRL0_OFFSET, 0x100012 },
        { MC_CPUCTRL1_OFFSET, 0xc },
        { MC_DOGC_OFFSET, 0 },
        { MC_SYSID_OFFSET, 3 },
        { MC_RPSS_DIVIDER_OFFSET, 0x104 },
        { MC_EEROM_OFFSET, 0 },
        { MC_CTRLD_OFFSET, 0xc30 },
        { MC_GIO64_ARB_OFFSET, 0x400 },
        { MC_CPU_TIME_OFFSET, 0x100 },
        { MC_LB_TIME_OFFSET, 0x200 },
        { MC_MEMCFG0_OFFSET, 0 },
        { MC_MEMCFG1_OFFSET, 0 },
        { MC_CPU_MEMACC_OFFSET, 0x1454333 },
        { MC_GIO_MEMACC_OFFSET, 0x4333 },
        { MC_CPU_ERR_ADDR_OFFSET, 0 },
        { MC_CPU_ERR_STAT_OFFSET, 0 },
        { MC_GIO_ERR_ADDR_OFFSET, 0 },
        { MC_GIO_ERR_STAT_OFFSET, 0 },
        { MC_LOCK_MEMORY_OFFSET, 1 },
        { MC_EISA_LOCK_OFFSET, 1 },
        { MC_RPSS_CTR_OFFSET, 0 },
        { MC_DMA_CAUSE_OFFSET, 0 },
        { MC_DMA_RUN_OFFSET, 0 },
    };
    Mc *m = mc_start(32, "-S");
    g_autofree char *log = NULL;

    for (size_t i = 0; i < ARRAY_SIZE(regs); i++) {
        g_test_message("offset 0x%" PRIx64, regs[i].off);
        g_assert_cmphex(rd(m, regs[i].off), ==, regs[i].want);
    }
    log = mc_finish(m);
    g_assert_null(strstr(log, "sgi-mc"));
}

/* Each register answers at the higher address for a big-endian CPU. */
static void test_byte_order_addresses(void)
{
    Mc *m = mc_start(32, "");
    g_autofree char *log = NULL;
    uint64_t addr;

    g_assert_cmphex(rd(m, MC_CPUCTRL1_OFFSET), ==, 0xc);
    g_assert_false(take_bank_error(m, NULL));

    rd(m, MC_CPUCTRL1_OFFSET - 4);
    g_assert_true(take_bank_error(m, &addr));
    g_assert_cmphex(addr, ==, MC_BASE + MC_CPUCTRL1_OFFSET - 4);
    g_assert_false(take_bank_error(m, NULL));
    wr(m, MC_CPUCTRL1_OFFSET - 4, 0x1234);
    g_assert_true(take_bank_error(m, NULL));
    g_assert_cmphex(rd(m, MC_CPUCTRL1_OFFSET), ==, 0xc);

    /* With the little-endian select set the lower addresses are right. */
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_LITTLE_INPLACE);
    g_assert_cmphex(rd(m, MC_CPUCTRL1_OFFSET - 4), ==, 0xc);
    g_assert_cmphex(rd(m, MC_CPU_ERR_STAT_OFFSET - 4), ==, 0);
    rd(m, MC_CPUCTRL1_OFFSET);
    g_assert_cmphex(rd(m, MC_CPU_ERR_STAT_OFFSET - 4), ==, ERR_ADDR);
    g_assert_cmphex(rd(m, MC_CPU_ERR_ADDR_OFFSET - 4), ==,
                    MC_BASE + MC_CPUCTRL1_OFFSET);
    wr(m, MC_CPU_ERR_STAT_OFFSET - 4, 0);
    wr(m, MC_CPUCTRL0_OFFSET - 4, 0x100012);
    g_assert_cmphex(rd(m, MC_CPUCTRL0_OFFSET), ==, 0x100012);

    log = mc_finish(m);
    g_assert_nonnull(strstr(log, "uses the address of the other byte order"));
}

static void test_stored_fields(void)
{
    const uint32_t strobes = MC_CPUCTRL0_WRST_INPLACE |
                             MC_CPUCTRL0_WR_ST_INPLACE |
                             MC_CPUCTRL0_SIN_INPLACE;
    const uint32_t cpuctrl1 = MC_CPUCTRL1_EXP1_LITTLE_INPLACE |
        MC_CPUCTRL1_EXP1_FX_INPLACE | MC_CPUCTRL1_EXP0_LITTLE_INPLACE |
        MC_CPUCTRL1_EXP0_FX_INPLACE | MC_CPUCTRL1_HPC_LITTLE_INPLACE |
        MC_CPUCTRL1_HPC_FX_INPLACE | MC_CPUCTRL1_ABORT_EN_INPLACE |
        MC_CPUCTRL1_MC_HWM_INPLACE;
    const uint32_t all = ~strobes & ~MC_CPUCTRL0_LITTLE_INPLACE;
    Mc *m = mc_start(32, "-S");
    g_autofree char *log = NULL;

    /* All but reserved bit 17 and the strobes are stored; skip LE. */
    wr(m, MC_CPUCTRL0_OFFSET, all);
    g_assert_cmphex(rd(m, MC_CPUCTRL0_OFFSET), ==, all & ~(1u << 17));
    wr(m, MC_CPUCTRL0_OFFSET, 0x3c602014);
    g_assert_cmphex(rd(m, MC_CPUCTRL0_OFFSET), ==, 0x3c602014);

    wr(m, MC_CPUCTRL1_OFFSET, 0xffffffff);
    g_assert_cmphex(rd(m, MC_CPUCTRL1_OFFSET), ==, cpuctrl1);
    wr(m, MC_CPUCTRL1_OFFSET, 0x1016);
    g_assert_cmphex(rd(m, MC_CPUCTRL1_OFFSET), ==, 0x1016);

    /* The PROM's walking one through the CPU memory timing register. */
    for (int bit = 0; bit < 28; bit++) {
        wr(m, MC_CPU_MEMACC_OFFSET, 1u << bit);
        g_assert_cmphex(rd(m, MC_CPU_MEMACC_OFFSET), ==, 1u << bit);
    }
    wr(m, MC_CPU_MEMACC_OFFSET, 0x11453433);
    g_assert_cmphex(rd(m, MC_CPU_MEMACC_OFFSET), ==, 0x11453433);
    wr(m, MC_GIO_MEMACC_OFFSET, 0x34332);
    g_assert_cmphex(rd(m, MC_GIO_MEMACC_OFFSET), ==, 0x34332);

    wr(m, MC_EEROM_OFFSET, 0x1f);
    g_assert_cmphex(rd(m, MC_EEROM_OFFSET), ==, 0xf);
    wr(m, MC_CTRLD_OFFSET, 0xffffffff);
    g_assert_cmphex(rd(m, MC_CTRLD_OFFSET), ==, 0xffff);
    wr(m, MC_GIO64_ARB_OFFSET, 0xffffffff);
    g_assert_cmphex(rd(m, MC_GIO64_ARB_OFFSET), ==, 0xffff);
    wr(m, MC_CPU_TIME_OFFSET, 0x2b);
    wr(m, MC_LB_TIME_OFFSET, 0x34f);
    g_assert_cmphex(rd(m, MC_CPU_TIME_OFFSET), ==, 0x2b);
    g_assert_cmphex(rd(m, MC_LB_TIME_OFFSET), ==, 0x34f);
    wr(m, MC_LOCK_MEMORY_OFFSET, 0xfe);
    g_assert_cmphex(rd(m, MC_LOCK_MEMORY_OFFSET), ==, 0);
    wr(m, MC_EISA_LOCK_OFFSET, 0xff);
    g_assert_cmphex(rd(m, MC_EISA_LOCK_OFFSET), ==, 1);

    wr(m, MC_DMA_GIO_MASK_OFFSET, 0xa5a5a5a5);
    g_assert_cmphex(rd(m, MC_DMA_GIO_MASK_OFFSET), ==, 0xa5a5a5a5);
    for (int n = 0; n < MC_DMA_TLB_HI_COUNT; n++) {
        wr(m, MC_DMA_TLB_HI_OFFSET + n * MC_DMA_TLB_HI_STRIDE, 0x1000 * n);
        wr(m, MC_DMA_TLB_LO_OFFSET + n * MC_DMA_TLB_LO_STRIDE, 0x2000 + n);
    }
    for (int n = 0; n < MC_DMA_TLB_HI_COUNT; n++) {
        g_assert_cmphex(rd(m, MC_DMA_TLB_HI_OFFSET + n * MC_DMA_TLB_HI_STRIDE),
                        ==, 0x1000 * n);
        g_assert_cmphex(rd(m, MC_DMA_TLB_LO_OFFSET + n * MC_DMA_TLB_LO_STRIDE),
                        ==, 0x2000 + n);
    }

    /* The eerom EEPROM is logged, not silently accepted. */
    log = mc_finish(m);
    g_assert_nonnull(strstr(log, "no serial EEPROM"));
}

static void test_rejected_accesses(void)
{
    Mc *m = mc_start(32, "-S");
    g_autofree char *log = NULL;

    /* Read-only registers ignore a store. */
    wr(m, MC_SYSID_OFFSET, 0);
    g_assert_cmphex(rd(m, MC_SYSID_OFFSET), ==, 3);
    wr(m, MC_RPSS_CTR_OFFSET, 0x1234);
    g_assert_cmphex(rd(m, MC_RPSS_CTR_OFFSET), ==, 0);
    /* Reserved offsets, write-only registers and other widths are refused. */
    rd(m, 0x24);
    wr(m, 0x24, 1);
    rd(m, MC_DMA_GIO_ADRS_OFFSET);
    wr(m, MC_DMA_MEMADRD_OFFSET, 1);
    qtest_readb(m->qts, MC_BASE + MC_CPUCTRL1_OFFSET);
    qtest_readw(m->qts, MC_BASE + MC_CPUCTRL1_OFFSET);
    qtest_readq(m->qts, MC_BASE + MC_CPUCTRL1_OFFSET - 4);
    g_assert_cmphex(rd(m, MC_CPUCTRL1_OFFSET), ==, 0xc);
    log = mc_finish(m);
    g_assert_nonnull(strstr(log, "write to read-only register"));
    g_assert_nonnull(strstr(log, "read of unknown register"));
    g_assert_nonnull(strstr(log, "write to unknown register"));
    g_assert_nonnull(strstr(log, "read of write-only register"));
    g_assert_nonnull(strstr(log, "set-defaults write"));
    g_assert_nonnull(strstr(log, "region 'sgi-mc.regs', reason: invalid size"));
}

static void test_semaphores(void)
{
    Mc *m = mc_start(32, "-S");

    /* A read returns the bit and sets it; a write stores bit 0. */
    g_assert_cmphex(rd(m, MC_SYS_SEMAPHORE_OFFSET), ==, 0);
    g_assert_cmphex(rd(m, MC_SYS_SEMAPHORE_OFFSET), ==, 1);
    wr(m, MC_SYS_SEMAPHORE_OFFSET, 0);
    g_assert_cmphex(rd(m, MC_SYS_SEMAPHORE_OFFSET), ==, 0);
    for (int pass = 0; pass < 2; pass++) {
        for (int n = 0; n < MC_SEMAPHORE_COUNT; n++) {
            g_assert_cmphex(rd(m, MC_SEMAPHORE_OFFSET +
                               n * MC_SEMAPHORE_STRIDE), ==, pass);
        }
    }
    /* Clearing the even pages leaves the odd ones set. */
    for (int n = 0; n < MC_SEMAPHORE_COUNT; n += 2) {
        wr(m, MC_SEMAPHORE_OFFSET + n * MC_SEMAPHORE_STRIDE, 0xfe);
    }
    for (int n = 0; n < MC_SEMAPHORE_COUNT; n++) {
        g_assert_cmphex(rd(m, MC_SEMAPHORE_OFFSET + n * MC_SEMAPHORE_STRIDE),
                        ==, n & 1);
    }
    g_free(mc_finish(m));
}

/* The RPSS, watchdog and refresh counters follow the virtual clock. */
static void test_counters(void)
{
    Mc *m = mc_start(32, "-S");
    uint32_t a, b;

    a = rd(m, MC_RPSS_CTR_OFFSET);
    g_assert_cmphex(a, ==, 0);
    /* The PROM waits 625 ticks of 100 ns. */
    qtest_clock_step(m->qts, 62500);
    b = rd(m, MC_RPSS_CTR_OFFSET);
    g_assert_cmpint((int32_t)(b - a), ==, 625);
    qtest_clock_step(m->qts, 99);
    g_assert_cmpuint(rd(m, MC_RPSS_CTR_OFFSET), ==, b);
    qtest_clock_step(m->qts, 1);
    g_assert_cmpuint(rd(m, MC_RPSS_CTR_OFFSET), ==, b + 1);

    /* Divide by two, add two: 40 ns per tick, two counts each. */
    a = rd(m, MC_RPSS_CTR_OFFSET);
    wr(m, MC_RPSS_DIVIDER_OFFSET, 0x0201);
    g_assert_cmphex(rd(m, MC_RPSS_DIVIDER_OFFSET), ==, 0x0201);
    g_assert_cmpuint(rd(m, MC_RPSS_CTR_OFFSET), ==, a);
    qtest_clock_step(m->qts, 400);
    g_assert_cmpuint(rd(m, MC_RPSS_CTR_OFFSET), ==, a + 20);

    /* The watchdog counts refresh bursts (62.4 us) and a write clears it. */
    wr(m, MC_DOGC_OFFSET, 0);
    qtest_clock_step(m->qts, 3 * 62400);
    g_assert_cmpuint(rd(m, MC_DOGC_OFFSET), ==, 3);
    wr(m, MC_DOGC_OFFSET, 0);
    g_assert_cmpuint(rd(m, MC_DOGC_OFFSET), ==, 0);

    /* The refresh counter counts down and wraps to its preload. */
    a = rd(m, MC_REF_CTR_OFFSET);
    qtest_clock_step(m->qts, 20 * 10);
    b = rd(m, MC_REF_CTR_OFFSET);
    g_assert_cmpuint(a - b, ==, 10);
    g_assert_cmpuint(a, <=, 0xc30);
    g_free(mc_finish(m));
}

/* What the PROM's probe sees of bank 0 and of a bank with no SIMMs. */
static unsigned prom_sizes_bank0(Mc *m, bool *bank1_present)
{
    static const uint32_t pattern[4] = {
        0x11111111, 0x22222222, 0x44444444, 0x88888888
    };
    uint64_t distance = 0;
    bool all;

    /* Bank 0 as a 128 MiB window: the four SIMM lanes answer. */
    wr(m, MC_MEMCFG0_OFFSET, BANK0_PROBE);
    for (int i = 0; i < 4; i++) {
        ram_wr(m, RAM_BASE + 4 * i, pattern[i]);
        ram_wr(m, RAM_BASE + 16 + 4 * i, 0);
        g_assert_cmphex(ram_rd(m, RAM_BASE + 4 * i), ==, pattern[i]);
    }
    /* Grow a trial distance until the stores wrap onto the first words. */
    for (distance = 4 * MIB; distance < 64 * MIB; distance *= 4) {
        for (int i = 0; i < 4; i++) {
            ram_wr(m, RAM_BASE + 4 * i, 0);
        }
        for (int i = 0; i < 4; i++) {
            ram_wr(m, RAM_BASE + distance + 4 * i, pattern[i]);
        }
        all = true;
        for (int i = 0; i < 4; i++) {
            all = all && ram_rd(m, RAM_BASE + 4 * i) != 0;
        }
        if (all) {
            break;
        }
    }
    /* Set the two-sub-bank bit and probe 64 MiB up. */
    wr(m, MC_MEMCFG0_OFFSET, BANK0_PROBE_2);
    all = true;
    for (int i = 0; i < 4; i++) {
        ram_wr(m, RAM_BASE + 64 * MIB + 4 * i, pattern[i]);
        ram_wr(m, RAM_BASE + 64 * MIB + 16 + 4 * i, 0);
        all = all && ram_rd(m, RAM_BASE + 64 * MIB + 4 * i) == pattern[i];
    }
    /* Bank 1 has no SIMMs: none of its lanes may read back. */
    wr(m, MC_MEMCFG0_OFFSET, 0x3f20);
    *bank1_present = false;
    for (int i = 0; i < 4; i++) {
        ram_wr(m, RAM_BASE + 4 * i, pattern[i]);
        *bank1_present = *bank1_present ||
                         ram_rd(m, RAM_BASE + 4 * i) == pattern[i];
    }
    return (all ? 2 : 1) * distance / MIB;
}

static void test_bank_sizing(void)
{
    static const unsigned sizes[] = { 4, 8, 16, 32, 64, 128 };

    for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
        Mc *m = mc_start(sizes[i], "-S");
        bool bank1;

        g_test_message("%u MiB", sizes[i]);
        g_assert_cmpuint(prom_sizes_bank0(m, &bank1), ==, sizes[i]);
        g_assert_false(bank1);
        g_free(mc_finish(m));
    }
}

static void test_bank_windows(void)
{
    Mc *m = mc_start(32, "");
    g_autofree char *log = NULL;
    uint64_t addr;

    /* No bank is valid at reset: main memory bus-errors and latches. */
    ram_rd(m, RAM_BASE + 0x40);
    g_assert_true(take_bank_error(m, &addr));
    g_assert_cmphex(addr, ==, RAM_BASE + 0x40);
    ram_wr(m, HIGH_BASE + 8, 1);
    g_assert_true(take_bank_error(m, &addr));
    g_assert_cmphex(addr, ==, HIGH_BASE + 8);

    /* The final word of a 32 MiB, two-sub-bank bank at 0x08000000. */
    wr(m, MC_MEMCFG0_OFFSET, 0x67200000);
    ram_wr(m, RAM_BASE, 0x600df00d);
    ram_wr(m, RAM_BASE + 32 * MIB - 4, 0xcafef00d);
    g_assert_cmphex(ram_rd(m, RAM_BASE), ==, 0x600df00d);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 32 * MIB - 4), ==, 0xcafef00d);
    g_assert_cmphex(ram_rd(m, 0), ==, 0x600df00d);
    g_assert_false(take_bank_error(m, NULL));
    ram_rd(m, RAM_BASE + 32 * MIB);
    g_assert_true(take_bank_error(m, NULL));

    /* The two windows: a valid bank with nothing fitted reads zero. */
    wr(m, MC_MEMCFG1_OFFSET, 0x7f807fa0);
    ram_wr(m, HIGH_BASE + 4, 0x1234);
    g_assert_cmphex(ram_rd(m, HIGH_BASE + 4), ==, 0);
    g_assert_false(take_bank_error(m, NULL));

    /* Two valid banks on one address: the access does not complete. */
    wr(m, MC_MEMCFG1_OFFSET, 0);
    wr(m, MC_MEMCFG0_OFFSET, 0x67206720);
    ram_wr(m, RAM_BASE + 0x100, 0xdeadbeef);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x100), ==, 0);
    wr(m, MC_MEMCFG0_OFFSET, 0x67207f40);
    ram_wr(m, RAM_BASE + 0x100, 0xdeadbeef);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x100), ==, 0xdeadbeef);

    /* The PROM's readbacks of the placed banks. */
    wr(m, MC_MEMCFG0_OFFSET, 0x7f207f40);
    wr(m, MC_MEMCFG1_OFFSET, 0x7f807fa0);
    g_assert_cmphex(rd(m, MC_MEMCFG0_OFFSET), ==, 0x7f207f40);
    g_assert_cmphex(rd(m, MC_MEMCFG1_OFFSET), ==, 0x7f807fa0);

    /* A system reset invalidates every bank again. */
    qtest_qmp_assert_success(m->qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(rd(m, MC_MEMCFG0_OFFSET), ==, 0);
    ram_rd(m, RAM_BASE);
    g_assert_true(take_bank_error(m, NULL));

    log = mc_finish(m);
    g_assert_nonnull(strstr(log, "no valid bank"));
    g_assert_nonnull(strstr(log, "overlapping banks"));
}

static void test_dma_fill(void)
{
    const uint64_t total = 32 * MIB;
    Mc *m = mc_start(32, "-S");
    g_autofree char *log = NULL;

    wr(m, MC_MEMCFG0_OFFSET, 0x67200000);
    ram_wr(m, RAM_BASE, 0x11111111);
    ram_wr(m, RAM_BASE + total / 2, 0x22222222);
    ram_wr(m, RAM_BASE + total - 4, 0x33333333);

    /* The PROM's memory clear. */
    wr(m, MC_DMA_CTL_OFFSET, 0);
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    wr(m, MC_DMA_MEMADR_OFFSET, RAM_BASE);
    wr(m, MC_DMA_MODE_OFFSET, 0x5a);
    wr(m, MC_DMA_COUNT_OFFSET, 0x10000);
    wr(m, MC_DMA_STRIDE_OFFSET, 0x10000);
    wr(m, MC_DMA_SIZE_OFFSET, (total << 1) | 0x8000);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, 0);
    g_assert_cmphex(rd(m, MC_DMA_RUN_OFFSET) & MC_DMA_RUN_RUNNING_INPLACE,
                    ==, MC_DMA_RUN_RUNNING_INPLACE);
    dma_wait(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, RAM_BASE + total);
    g_assert_cmphex(ram_rd(m, RAM_BASE), ==, 0);
    g_assert_cmphex(ram_rd(m, RAM_BASE + total / 2), ==, 0);
    g_assert_cmphex(ram_rd(m, RAM_BASE + total - 4), ==, 0);
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, 0);

    /* Two lines of 32 KiB written with a constant, a line gap of 16 bytes. */
    wr(m, MC_DMA_MEMADR_OFFSET, RAM_BASE + 0x1000);
    wr(m, MC_DMA_STRIDE_OFFSET, 0x10010);
    wr(m, MC_DMA_SIZE_OFFSET, (2u << 16) | 0x20);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, 0xdeadbeef);
    dma_wait(m);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x1000), ==, 0xdeadbeef);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x101c), ==, 0xdeadbeef);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x1020), ==, 0);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x1030), ==, 0xdeadbeef);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, RAM_BASE + 0x1030 + 0x20);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);

    /* A fill that leaves the bank stops with the bad-memory cause. */
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    wr(m, MC_DMA_MEMADR_OFFSET, RAM_BASE + total - 0x10);
    wr(m, MC_DMA_STRIDE_OFFSET, 0x10000);
    wr(m, MC_DMA_SIZE_OFFSET, (1u << 16) | 0x20);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, 0);
    dma_wait(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_PHYS_NOT_MEMORY_INPLACE);

    /* A decrementing or 8-byte-entry transfer is logged and left. */
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    wr(m, MC_DMA_MEMADR_OFFSET, RAM_BASE + 0x2000);
    wr(m, MC_DMA_SIZE_OFFSET, (1u << 16) | 0x20);
    wr(m, MC_DMA_MODE_OFFSET, 0x4a);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, 0x5555aaaa);
    wr(m, MC_DMA_MODE_OFFSET, 0x5a);
    wr(m, MC_DMA_CTL_OFFSET, MC_DMA_CTL_TLB_TRANSLATE_INPLACE | 1);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, 0x5555aaaa);
    dma_wait(m);
    g_assert_cmphex(ram_rd(m, RAM_BASE + 0x2000), ==, 0);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, 0);

    /* A zero stored to dma_cause clears it and one bit can be left. */
    wr(m, MC_DMA_CAUSE_OFFSET, 0x3f);
    wr(m, MC_DMA_CAUSE_OFFSET, 0x3f & ~MC_DMA_CAUSE_TLB_MISS_INPLACE);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    0x3f & ~MC_DMA_CAUSE_TLB_MISS_INPLACE);
    wr(m, MC_DMA_CAUSE_OFFSET, 0);

    log = mc_finish(m);
    g_assert_nonnull(strstr(log, "a decrementing address"));
    g_assert_nonnull(strstr(log, "8-byte entries or 16 KiB pages"));
}

/* The qom path of the controller, found by its type. */
static char *mc_path(QTestState *qts)
{
    QDict *resp = qtest_qmp(qts, "{'execute': 'qom-list', 'arguments': "
                            "{'path': '/machine/unattached'}}");
    QList *list = qobject_to(QList, qdict_get(resp, "return"));
    char *path = NULL;

    for (const QListEntry *e = qlist_first(list); e; e = qlist_next(e)) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(item, "type"), "child<sgi-mc>")) {
            path = g_strdup_printf("/machine/unattached/%s",
                                   qdict_get_str(item, "name"));
        }
    }
    qobject_unref(resp);
    g_assert_nonnull(path);
    return path;
}

static void test_irq_lines(void)
{
    Mc *m = mc_start(32, "-S");
    g_autofree char *path = mc_path(m->qts);

    qtest_irq_intercept_out(m->qts, path);
    /* INT2's lines reach the CPU whether INT_EN is set or not. */
    qtest_set_irq_in(m->qts, path, NULL, 0, 1);
    qtest_set_irq_in(m->qts, path, NULL, 3, 1);
    for (int i = 0; i < 6; i++) {
        g_assert_cmpint(qtest_get_irq(m->qts, i), ==, i == 0 || i == 3);
    }
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_INT_EN_INPLACE);
    for (int i = 0; i < 6; i++) {
        g_assert_cmpint(qtest_get_irq(m->qts, i), ==, i == 0 || i == 3);
    }
    qtest_set_irq_in(m->qts, path, NULL, 0, 0);
    g_assert_false(qtest_get_irq(m->qts, 0));
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012);
    g_assert_true(qtest_get_irq(m->qts, 3));
    qtest_set_irq_in(m->qts, path, NULL, 3, 0);
    g_assert_false(qtest_get_irq(m->qts, 3));

    /* The DMA-done line follows the cause bits while its interrupt is on. */
    wr(m, MC_MEMCFG0_OFFSET, 0x67200000);
    wr(m, MC_DMA_MEMADR_OFFSET, RAM_BASE);
    wr(m, MC_DMA_MODE_OFFSET, 0x5a);
    wr(m, MC_DMA_STRIDE_OFFSET, 0x10000);
    wr(m, MC_DMA_SIZE_OFFSET, (1u << 16) | 0x20);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, 0);
    g_assert_false(qtest_get_irq(m->qts, 6));
    dma_wait(m);
    wr(m, MC_DMA_CTL_OFFSET, MC_DMA_CTL_IRQ_ENABLE_INPLACE);
    g_assert_true(qtest_get_irq(m->qts, 6));
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    g_assert_false(qtest_get_irq(m->qts, 6));

    /* The strobe bits ask the machine to reset. */
    g_assert_cmpuint(qtest_get_irq_raise_count(m->qts, 7), ==, 0);
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_WR_ST_INPLACE);
    g_assert_cmpuint(qtest_get_irq_raise_count(m->qts, 7), ==, 1);
    g_assert_cmphex(rd(m, MC_CPUCTRL0_OFFSET), ==, 0x100012);
    g_free(mc_finish(m));
}

/* The option slots time out: status and address latch, the interrupt rises. */
static void test_gio_timeout(void)
{
    Mc *m = mc_start(32, "-S");
    g_autofree char *path = mc_path(m->qts);

    qtest_irq_intercept_out(m->qts, path);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, 0);
    qtest_readl(m->qts, OPTION_BASE);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, GIO_TIME);
    g_assert_cmphex(rd(m, MC_GIO_ERR_ADDR_OFFSET), ==, OPTION_BASE);
    /* The interrupt reaches the processor only while INT_EN is set. */
    g_assert_false(qtest_get_irq(m->qts, OUT_BUS_ERROR));
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_INT_EN_INPLACE);
    g_assert_true(qtest_get_irq(m->qts, OUT_BUS_ERROR));
    /* A store to the status register clears it and drops the interrupt. */
    wr(m, MC_GIO_ERR_STAT_OFFSET, 0);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, 0);
    g_assert_false(qtest_get_irq(m->qts, OUT_BUS_ERROR));
    /* A write times out too: the same latch and interrupt. */
    qtest_writel(m->qts, SLOT1_TOP - 4, 1);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, GIO_TIME);
    g_assert_cmphex(rd(m, MC_GIO_ERR_ADDR_OFFSET), ==, SLOT1_TOP - 4);
    g_assert_true(qtest_get_irq(m->qts, OUT_BUS_ERROR));
    wr(m, MC_GIO_ERR_STAT_OFFSET, 0);
    /* The address register is read-only. */
    wr(m, MC_GIO_ERR_ADDR_OFFSET, 0x1234);
    g_assert_cmphex(rd(m, MC_GIO_ERR_ADDR_OFFSET), ==, SLOT1_TOP - 4);
    g_free(mc_finish(m));
}

/* The graphics window completes with data and latches nothing. */
static void test_gio_graphics_window(void)
{
    Mc *m = mc_start(32, "-S");
    g_autofree char *path = mc_path(m->qts);

    qtest_irq_intercept_out(m->qts, path);
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_INT_EN_INPLACE);
    g_assert_cmphex(qtest_readl(m->qts, GFX_BASE + 0x6a07c), ==, 0);
    g_assert_cmphex(qtest_readl(m->qts, GFX_BASE + 0x3f0014), ==, 0);
    g_assert_cmphex(qtest_readl(m->qts, OPTION_BASE - 4), ==, 0);
    qtest_writel(m->qts, GFX_BASE + 0x6a07c, 0x12345678);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, 0);
    g_assert_cmphex(rd(m, MC_GIO_ERR_ADDR_OFFSET), ==, 0);
    g_assert_cmphex(rd(m, MC_CPU_ERR_STAT_OFFSET), ==, 0);
    g_assert_false(qtest_get_irq(m->qts, OUT_BUS_ERROR));
    g_free(mc_finish(m));
}

/* Guest-chosen addresses and widths across the slots: no hang, no log flood. */
static void test_gio_hostile(void)
{
    Mc *m = mc_start(32, "-S");
    g_autofree char *log = NULL;
    uint64_t addr = OPTION_BASE;
    unsigned lines = 0;

    for (int i = 0; i < 4000; i++) {
        addr = OPTION_BASE + (addr * 6364136223846793005ull + i) %
               (OPTION_END - OPTION_BASE);
        switch (i % 4) {
        case 0:
            qtest_readb(m->qts, addr);
            break;
        case 1:
            qtest_readw(m->qts, addr & ~1ull);
            break;
        case 2:
            qtest_readl(m->qts, addr & ~3ull);
            break;
        default:
            qtest_writel(m->qts, addr & ~3ull, i);
            break;
        }
        if (i % 500 == 0) {
            wr(m, MC_GIO_ERR_STAT_OFFSET, 0);
        }
    }
    /* The last bytes below the empty HPC1 slot at 0x1f980000. */
    qtest_readq(m->qts, SLOT1_TOP - 8);
    qtest_readb(m->qts, SLOT1_TOP - 1);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, GIO_TIME);
    g_assert_cmphex(rd(m, MC_GIO_ERR_ADDR_OFFSET) & ~0xfu, ==,
                    (SLOT1_TOP - 8) & ~0xfu);
    log = mc_finish(m);
    for (const char *p = log; (p = strchr(p, '\n')); p++) {
        lines++;
    }
    /* Reads log nothing; the dropped writes are capped. */
    g_assert_cmpuint(lines, <=, 70);
}

/* Pulsing cpuctrl0.grr low asserts the graphics reset line once. */
static void test_gfx_reset_line(void)
{
    Mc *m = mc_start(32, "-S");
    g_autofree char *path = mc_path(m->qts);
    uint32_t idle = 0x100012 | MC_CPUCTRL0_GRR_INPLACE;

    qtest_irq_intercept_out(m->qts, path);
    wr(m, MC_CPUCTRL0_OFFSET, idle);
    g_assert_false(qtest_get_irq(m->qts, OUT_GFX_RESET));
    wr(m, MC_CPUCTRL0_OFFSET, idle & ~MC_CPUCTRL0_GRR_INPLACE);
    g_assert_true(qtest_get_irq(m->qts, OUT_GFX_RESET));
    g_assert_cmpuint(qtest_get_irq_raise_count(m->qts, OUT_GFX_RESET), ==, 1);
    /* Other stores while it is held low are not new assertions. */
    wr(m, MC_CPUCTRL0_OFFSET, idle & ~MC_CPUCTRL0_GRR_INPLACE);
    g_assert_cmpuint(qtest_get_irq_raise_count(m->qts, OUT_GFX_RESET), ==, 1);
    wr(m, MC_CPUCTRL0_OFFSET, idle);
    g_assert_false(qtest_get_irq(m->qts, OUT_GFX_RESET));
    wr(m, MC_CPUCTRL0_OFFSET, idle & ~MC_CPUCTRL0_GRR_INPLACE);
    g_assert_cmpuint(qtest_get_irq_raise_count(m->qts, OUT_GFX_RESET), ==, 2);
    g_free(mc_finish(m));
}

/* Each GIO line is shared by the three slots and drives its INT2 source. */
static void test_gio_interrupt_lines(void)
{
    static const struct {
        const char *gate;
        uint64_t status, mask;
        uint8_t bit;
    } line[] = {
        { "/machine/gio-irq0", INT2_BASE + 0x03, INT2_BASE + 0x07, 0x01 },
        { "/machine/gio-irq1", INT2_BASE + 0x03, INT2_BASE + 0x07, 0x40 },
        { "/machine/gio-irq2", INT2_BASE + 0x0b, INT2_BASE + 0x0f, 0x80 },
    };
    Mc *m = mc_start(32, "-S");
    g_autofree char *path = mc_path(m->qts);

    qtest_irq_intercept_out(m->qts, path);
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_INT_EN_INPLACE);
    /* Line 2's bit is a latch that the port register's bit 3 arms. */
    qtest_writeb(m->qts, INT2_BASE + 0x1f, 0x08);
    for (int i = 0; i < 3; i++) {
        /* Local 0 bit 0 is the FIFO-full source: status hides it. */
        bool hidden = i == 0;
        int cpu_irq = i < 2 ? 0 : 1;

        qtest_writeb(m->qts, line[i].mask, line[i].bit);
        g_assert_cmphex(qtest_readb(m->qts, line[i].status) & line[i].bit,
                        ==, 0);
        g_assert_false(qtest_get_irq(m->qts, cpu_irq));
        /* Any one slot raises the line; it stays up until all let go. */
        qtest_set_irq_in(m->qts, line[i].gate, NULL, 2, 1);
        qtest_set_irq_in(m->qts, line[i].gate, NULL, 0, 1);
        g_assert_cmphex(qtest_readb(m->qts, line[i].status) & line[i].bit,
                        ==, hidden ? 0 : line[i].bit);
        g_assert_true(qtest_get_irq(m->qts, cpu_irq));
        qtest_set_irq_in(m->qts, line[i].gate, NULL, 2, 0);
        g_assert_true(qtest_get_irq(m->qts, cpu_irq));
        if (i < 2) {
            g_assert_cmphex(qtest_readb(m->qts, line[i].status) & line[i].bit,
                            ==, hidden ? 0 : line[i].bit);
        }
        qtest_set_irq_in(m->qts, line[i].gate, NULL, 0, 0);
        if (i < 2) {
            g_assert_cmphex(qtest_readb(m->qts, line[i].status) & line[i].bit,
                            ==, 0);
        }
        qtest_writeb(m->qts, line[i].mask, 0);
    }
    g_free(mc_finish(m));
}

static void test_system_init_resets(void)
{
    Mc *m = mc_start(32, "-S");
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    wr(m, MC_CTRLD_OFFSET, 0x1111);
    wr(m, MC_CPUCTRL0_OFFSET, 0x100012 | MC_CPUCTRL0_SIN_INPLACE);
    while (rd(m, MC_CTRLD_OFFSET) != 0xc30 &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(rd(m, MC_CTRLD_OFFSET), ==, 0xc30);
    g_free(mc_finish(m));
}

static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-mc-mig-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    Mc *from = mc_start(32, "-S");
    Mc *to = mc_start(32, "-S -incoming defer");
    uint32_t rpss;

    wr(from, MC_MEMCFG0_OFFSET, 0x67200000);
    ram_wr(from, RAM_BASE + 0x40, 0x600df00d);
    wr(from, MC_CPUCTRL0_OFFSET, 0x3c602014);
    wr(from, MC_DMA_TLB_LO_OFFSET + MC_DMA_TLB_LO_STRIDE, 0x4242);
    rd(from, MC_SEMAPHORE_OFFSET + 3 * MC_SEMAPHORE_STRIDE);
    rd(from, 0);
    /* The divider write snapshots 10 ticks; qtest migrates no clock. */
    qtest_clock_step(from->qts, 1000);
    wr(from, MC_RPSS_DIVIDER_OFFSET, 0x0201);
    rpss = 10;

    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");

    g_assert_cmphex(rd(to, MC_MEMCFG0_OFFSET), ==, 0x67200000);
    g_assert_cmphex(rd(to, MC_CPUCTRL0_OFFSET), ==, 0x3c602014);
    g_assert_cmphex(rd(to, MC_RPSS_DIVIDER_OFFSET), ==, 0x0201);
    g_assert_cmphex(rd(to, MC_DMA_TLB_LO_OFFSET + MC_DMA_TLB_LO_STRIDE), ==,
                    0x4242);
    g_assert_cmphex(rd(to, MC_SEMAPHORE_OFFSET + 3 * MC_SEMAPHORE_STRIDE),
                    ==, 1);
    g_assert_true(take_bank_error(to, NULL));
    g_assert_cmpuint(rd(to, MC_RPSS_CTR_OFFSET), ==, rpss);
    /* The bank map came across with the registers. */
    g_assert_cmphex(ram_rd(to, RAM_BASE + 0x40), ==, 0x600df00d);
    ram_rd(to, RAM_BASE + 32 * MIB);
    g_assert_true(take_bank_error(to, NULL));

    g_free(mc_finish(to));
    g_free(mc_finish(from));
    unlink(socket);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-mc/reset-values", test_reset_values);
    qtest_add_func("/sgi-mc/byte-order-addresses", test_byte_order_addresses);
    qtest_add_func("/sgi-mc/stored-fields", test_stored_fields);
    qtest_add_func("/sgi-mc/rejected-accesses", test_rejected_accesses);
    qtest_add_func("/sgi-mc/semaphores", test_semaphores);
    qtest_add_func("/sgi-mc/counters", test_counters);
    qtest_add_func("/sgi-mc/bank-sizing", test_bank_sizing);
    qtest_add_func("/sgi-mc/bank-windows", test_bank_windows);
    qtest_add_func("/sgi-mc/dma-fill", test_dma_fill);
    qtest_add_func("/sgi-mc/irq-lines", test_irq_lines);
    qtest_add_func("/sgi-mc/gio-timeout", test_gio_timeout);
    qtest_add_func("/sgi-mc/gio-graphics-window", test_gio_graphics_window);
    qtest_add_func("/sgi-mc/gio-hostile", test_gio_hostile);
    qtest_add_func("/sgi-mc/gfx-reset-line", test_gfx_reset_line);
    qtest_add_func("/sgi-mc/gio-interrupt-lines", test_gio_interrupt_lines);
    qtest_add_func("/sgi-mc/system-init-resets", test_system_init_resets);
    qtest_add_func("/sgi-mc/migration", test_migration);
    return g_test_run();
}
