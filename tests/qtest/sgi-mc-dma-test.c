/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo MC's graphics DMA engine against a RAM-backed test board in the
 * GIO slave window. Expected values are those of hardware/mc.rst.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-migrate.h"
#include "sgi-mc-regs.h"

#define MC_BASE     UINT64_C(0x1fa00000)
#define RAM_BASE    UINT64_C(0x08000000)
#define PROM_SIZE   524288
#define MIB         UINT64_C(0x100000)
#define BOARD       UINT64_C(0x1f06a000)
#define BOARD_REGS  UINT64_C(0x1f800000)
#define GIO_ADDR    (BOARD + 0x68)
#define SEGMENT     UINT32_C(0x00400000)
#define TABLE       (RAM_BASE + 0x100000)
#define SLICE       (64 * 1024)

#define MODE_H2B    0x54
#define MODE_B2H    0x56
#define MODE_FILL   0x5a
#define PTE_VALID   0x2
#define PTE_DIRTY   0x4

typedef struct {
    QTestState *qts;
    char *dir, *prom, *log;
} Mc;

static Mc *mc_start(const char *extra)
{
    Mc *m = g_new0(Mc, 1);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);

    m->dir = g_dir_make_tmp("sgi-mc-dma-XXXXXX", NULL);
    m->prom = g_build_filename(m->dir, "prom.bin", NULL);
    m->log = g_build_filename(m->dir, "log.txt", NULL);
    g_assert_true(g_file_set_contents(m->prom, (char *)image, PROM_SIZE,
                                      NULL));
    m->qts = qtest_initf("-M indigo-r4000 -m 32 -bios %s -S "
                         "-d guest_errors,unimp -D %s "
                         "-device sgi-mc-gdma-test %s", m->prom, m->log, extra);
    /* A stopped machine keeps the virtual clock's timers off. */
    qtest_clock_timers(m->qts, true);
    qtest_writel(m->qts, MC_BASE + MC_MEMCFG0_OFFSET, 0x67200000);
    return m;
}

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

static uint32_t board_reg(Mc *m, unsigned reg)
{
    return qtest_readl(m->qts, BOARD_REGS + reg);
}

static bool running(Mc *m)
{
    return rd(m, MC_DMA_RUN_OFFSET) & MC_DMA_RUN_RUNNING_INPLACE;
}

/* Let virtual time pass until the engine stops, never more than 8 s of it. */
static void wait_stopped(Mc *m)
{
    for (int i = 0; i < 8000 && running(m); i++) {
        qtest_clock_step(m->qts, 1000000);
    }
    g_assert_false(running(m));
}

/* The registers the PROM and the kernel program, then the start store. */
static void dma_start(Mc *m, uint32_t ctl, uint32_t mode, uint32_t mem,
                      uint32_t width, uint32_t lines, int16_t stride,
                      uint32_t gio)
{
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    wr(m, MC_DMA_CTL_OFFSET, ctl);
    wr(m, MC_DMA_MEMADR_OFFSET, mem);
    wr(m, MC_DMA_MODE_OFFSET, mode);
    wr(m, MC_DMA_SIZE_OFFSET, lines << 16 | width);
    wr(m, MC_DMA_STRIDE_OFFSET, 1u << 16 | (uint16_t)stride);
    wr(m, MC_DMA_GIO_ADRS_OFFSET, gio);
}

static void pattern(uint8_t *buf, size_t len, unsigned seed)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = (i * 7 + seed) & 0xff;
    }
}

static void mem_put(Mc *m, uint64_t addr, const uint8_t *buf, size_t len)
{
    qtest_memwrite(m->qts, addr, buf, len);
}

static void mem_get(Mc *m, uint64_t addr, uint8_t *buf, size_t len)
{
    qtest_memread(m->qts, addr, buf, len);
}

/* A table of four-byte entries mapping SEGMENT's first pages to @phys[]. */
static void map_pages(Mc *m, const uint64_t *phys, int n, uint32_t flags)
{
    for (int i = 0; i < n; i++) {
        qtest_writel(m->qts, TABLE + 4 * i, (phys[i] >> 12) << 6 | flags);
    }
    wr(m, MC_DMA_TLB_HI_OFFSET, SEGMENT);
    wr(m, MC_DMA_TLB_LO_OFFSET, (uint32_t)(TABLE >> 6) | PTE_VALID);
    /* The spare entry the kernel always fills. */
    wr(m, MC_DMA_TLB_HI_OFFSET + MC_DMA_TLB_HI_STRIDE, SEGMENT + 0x400000);
    wr(m, MC_DMA_TLB_LO_OFFSET + MC_DMA_TLB_LO_STRIDE, PTE_VALID);
}

#define INT2_LOCAL0_STATUS  UINT64_C(0x1fb801c3)

/* The completion interrupt reaches INT2 local 0 bit 4. */
static void test_completion_reaches_int2(void)
{
    Mc *m = mc_start("");

    dma_start(m, MC_DMA_CTL_IRQ_ENABLE_INPLACE, MODE_FILL, RAM_BASE, 0x20, 1, 0,
              0);
    wait_stopped(m);
    g_assert_cmphex(qtest_readb(m->qts, INT2_LOCAL0_STATUS) & 0x10, ==, 0x10);
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    g_assert_cmphex(qtest_readb(m->qts, INT2_LOCAL0_STATUS) & 0x10, ==, 0);
    /* Without the enable bit a transfer ends quietly. */
    dma_start(m, 0, MODE_FILL, RAM_BASE, 0x20, 1, 0, 0);
    wait_stopped(m);
    g_assert_cmphex(qtest_readb(m->qts, INT2_LOCAL0_STATUS) & 0x10, ==, 0);
    g_free(mc_finish(m));
}

/* A transfer is not instant: it is running when the store returns. */
static void test_fill_runs_in_time(void)
{
    const uint32_t total = 32 * MIB;
    Mc *m = mc_start("");

    qtest_writel(m->qts, RAM_BASE + total - 4, 0x33333333);
    dma_start(m, 0, MODE_FILL, RAM_BASE, 0x8000, total / 0x8000, 0, 0);
    g_assert_true(running(m));
    g_assert_cmphex(qtest_readl(m->qts, RAM_BASE + total - 4), ==, 0x33333333);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, 0);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_assert_cmphex(qtest_readl(m->qts, RAM_BASE + total - 4), ==, 0);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, RAM_BASE + total);
    g_free(mc_finish(m));
}

/* One GIO transaction per line, with the line's length and the address. */
static void test_host_to_board(void)
{
    uint8_t src[0x80], got[0x80], want[0x80];
    Mc *m = mc_start("");

    pattern(src, sizeof(src), 3);
    mem_put(m, RAM_BASE + 0x2000, src, sizeof(src));
    /* Three lines of 0x20 bytes, 0x10 bytes skipped between lines. */
    dma_start(m, 0, MODE_H2B, RAM_BASE + 0x2000, 0x20, 3, 0x10, GIO_ADDR);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_assert_cmpuint(board_reg(m, 0), ==, 3);
    g_assert_cmphex(board_reg(m, 4), ==, GIO_ADDR);
    g_assert_cmpuint(board_reg(m, 8), ==, 0x20);
    /* Every line goes to the programmed address, so the last one is left. */
    mem_get(m, BOARD + 0x68, got, 0x20);
    memcpy(want, src + 0x60, 0x20);
    g_assert_cmpmem(got, 0x20, want, 0x20);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, RAM_BASE + 0x2000 + 0x80);
    /* The Entry board's pixel path writes 0x50 and 0x52: no sync bit. */
    dma_start(m, 0, 0x50, RAM_BASE + 0x2000, 0x20, 1, 0, GIO_ADDR);
    wait_stopped(m);
    mem_get(m, BOARD + 0x68, got, 0x20);
    g_assert_cmpmem(got, 0x20, src, 0x20);
    mem_put(m, BOARD + 0x200, src + 0x20, 0x20);
    dma_start(m, 0, 0x52, RAM_BASE + 0x4000, 0x20, 1, 0, BOARD + 0x200);
    wait_stopped(m);
    mem_get(m, RAM_BASE + 0x4000, got, 0x20);
    g_assert_cmpmem(got, 0x20, src + 0x20, 0x20);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_free(mc_finish(m));
}

/* Board to host, bottom to top: a negative stride from the last line. */
static void test_board_to_host_negative_stride(void)
{
    uint8_t src[0x40], got[0x40];
    Mc *m = mc_start("");

    pattern(src, sizeof(src), 9);
    mem_put(m, BOARD + 0x100, src, sizeof(src));
    dma_start(m, 0, MODE_B2H, RAM_BASE + 0x3040, 0x10, 4, -0x20, BOARD + 0x100);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_assert_cmpuint(board_reg(m, 0), ==, 4);
    /* Every line asks the board at the same address, so each gets its first
     * 16 bytes, laid down from 0x3040 upwards by -0x10 per line. */
    for (int i = 0; i < 4; i++) {
        mem_get(m, RAM_BASE + 0x3040 - 0x10 * i, got, 0x10);
        g_assert_cmpmem(got, 0x10, src, 0x10);
    }
    g_free(mc_finish(m));
}

/* Virtual addresses: pages scattered in memory, a transfer across them. */
static void test_translation(void)
{
    const uint64_t page[4] = { RAM_BASE + 0x40000, RAM_BASE + 0x10000,
                               RAM_BASE + 0x30000, RAM_BASE + 0x20000 };
    uint8_t src[0x3000], got[0x3000], want[0x3000];
    Mc *m = mc_start("");

    pattern(want, sizeof(want), 5);
    map_pages(m, page, 4, PTE_VALID | PTE_DIRTY);
    mem_put(m, page[0] + 0xf00, want, 0x100);
    mem_put(m, page[1], want + 0x100, 0x1000);
    mem_put(m, page[2], want + 0x1100, 0x1000);
    mem_put(m, page[3], want + 0x2100, 0xf00);
    /* 0x3000 bytes from 0xf00 into the segment: pages 0 to 3, with a split. */
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_H2B, SEGMENT + 0xf00,
              0x3000, 1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    mem_get(m, BOARD, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), want, sizeof(want));

    /* And back, into a different set of scattered pages. */
    pattern(src, sizeof(src), 11);
    mem_put(m, BOARD, src, sizeof(src));
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_B2H, SEGMENT + 0x1000,
              0x3000, 1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    for (int i = 1; i < 4; i++) {
        mem_get(m, page[i], got, 0x1000);
        g_assert_cmpmem(got, 0x1000, src + 0x1000 * (i - 1), 0x1000);
    }
    g_free(mc_finish(m));
}

/* Kernel flags above the frame number do not move the frame. */
static void test_translation_ignores_software_bits(void)
{
    const uint64_t page[1] = { RAM_BASE + 0x40000 };
    uint8_t want[0x100], got[0x100];
    Mc *m = mc_start("");

    pattern(want, sizeof(want), 3);
    map_pages(m, page, 1, PTE_VALID | PTE_DIRTY | 0xf8000000u);
    mem_put(m, page[0], want, sizeof(want));
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_H2B, SEGMENT,
              sizeof(want), 1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_COMPLETE_INPLACE);
    mem_get(m, BOARD, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), want, sizeof(want));
    g_free(mc_finish(m));
}

/* Each way a translated transfer stops, and the repair the kernel makes. */
static void test_translation_faults(void)
{
    const uint64_t page[2] = { RAM_BASE + 0x40000, RAM_BASE + 0x10000 };
    uint8_t src[0x2000], got[0x2000];
    Mc *m = mc_start("");

    pattern(src, sizeof(src), 1);
    mem_put(m, page[0], src, 0x1000);
    mem_put(m, page[1], src + 0x1000, 0x1000);
    map_pages(m, page, 2, PTE_VALID | PTE_DIRTY);

    /* No entry for the segment. */
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_H2B, 0x00c00010, 0x10,
              1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_TLB_MISS_INPLACE);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, 0x00c00010);

    /* An entry whose valid bit is clear stops at that page; the repair is a
     * valid entry, a zero cause and a one in dma_stdma. */
    qtest_writel(m->qts, TABLE + 4, (page[1] >> 12) << 6);
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_H2B, SEGMENT, 0x2000, 1,
              0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_PTE_INVALID_INPLACE);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, SEGMENT + 0x1000);
    g_assert_cmpuint(board_reg(m, 0), ==, 0);
    qtest_writel(m->qts, TABLE + 4, (page[1] >> 12) << 6 | PTE_VALID | PTE_DIRTY);
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    wr(m, MC_DMA_STDMA_OFFSET, 1);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, MC_DMA_CAUSE_COMPLETE_INPLACE);
    mem_get(m, BOARD, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), src, sizeof(src));

    /* A clean entry is refused for a write to memory, not for a read of it. */
    qtest_writel(m->qts, TABLE + 4, (page[1] >> 12) << 6 | PTE_VALID);
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_H2B, SEGMENT + 0x1000,
              0x10, 1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, MC_DMA_CAUSE_COMPLETE_INPLACE);
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_B2H, SEGMENT + 0x1000,
              0x10, 1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_PTE_NOT_DIRTY_INPLACE);

    /* A frame with no memory, and a table with none. */
    qtest_writel(m->qts, TABLE + 4, (0x00100000u >> 12) << 6 | PTE_VALID | PTE_DIRTY);
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_B2H, SEGMENT + 0x1000,
              0x10, 1, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_PHYS_NOT_MEMORY_INPLACE);
    wr(m, MC_DMA_TLB_LO_OFFSET, (0x01000000u >> 6) | PTE_VALID);
    dma_start(m, MC_DMA_CTL_TLB_TRANSLATE_INPLACE, MODE_H2B, SEGMENT, 0x10, 1,
              0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==,
                    MC_DMA_CAUSE_TABLE_NOT_MEMORY_INPLACE);
    g_free(mc_finish(m));
}

/* A zero in dma_stdma stops a transfer where it is; a one finishes it. */
static void test_stop_and_resume(void)
{
    const uint32_t total = 32 * MIB;
    uint32_t at;
    Mc *m = mc_start("");

    qtest_writel(m->qts, RAM_BASE, 0x11111111);
    qtest_writel(m->qts, RAM_BASE + total - 4, 0x33333333);
    dma_start(m, 0, MODE_FILL, RAM_BASE, 0x8000, total / 0x8000, 0, 0);
    qtest_clock_step(m->qts, 2000000);
    wr(m, MC_DMA_STDMA_OFFSET, 0);
    g_assert_false(running(m));
    at = rd(m, MC_DMA_MEMADR_OFFSET);
    g_assert_cmpuint(at, >, RAM_BASE);
    g_assert_cmpuint(at, <, RAM_BASE + total);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, 0);
    qtest_clock_step(m->qts, 5000000);
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, at);
    g_assert_cmphex(qtest_readl(m->qts, RAM_BASE), ==, 0);
    g_assert_cmphex(qtest_readl(m->qts, RAM_BASE + total - 4), ==, 0x33333333);
    wr(m, MC_DMA_STDMA_OFFSET, 1);
    g_assert_true(running(m));
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_assert_cmphex(qtest_readl(m->qts, RAM_BASE + total - 4), ==, 0);
    g_free(mc_finish(m));
}

/* A board that is absent or refuses ends the transfer without a cause. */
static void test_board_absent_or_refusing(void)
{
    Mc *m = mc_start("");

    dma_start(m, 0, MODE_H2B, RAM_BASE, 0x10, 2, 0, 0x1f200000);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, 0);
    g_assert_cmphex(rd(m, MC_GIO_ERR_STAT_OFFSET), ==, MC_GIO_ERR_STAT_TIME_INPLACE);
    g_assert_cmphex(rd(m, MC_GIO_ERR_ADDR_OFFSET), ==, 0x1f200000);
    qtest_writel(m->qts, BOARD_REGS + 0xc, 1);
    dma_start(m, 0, MODE_B2H, RAM_BASE, 0x10, 2, 0, BOARD);
    wait_stopped(m);
    g_assert_cmphex(rd(m, MC_DMA_CAUSE_OFFSET), ==, 0);
    g_assert_cmpuint(board_reg(m, 0), ==, 1);
    g_free(mc_finish(m));
}

/* The completion interrupt follows the cause bits while its enable is on. */
static void test_completion_interrupt(void)
{
    Mc *m = mc_start("");
    QDict *resp = qtest_qmp(m->qts, "{'execute': 'qom-list', 'arguments': "
                            "{'path': '/machine/unattached'}}");
    QList *list = qobject_to(QList, qdict_get(resp, "return"));
    g_autofree char *path = NULL;

    for (const QListEntry *e = qlist_first(list); e; e = qlist_next(e)) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(item, "type"), "child<sgi-mc>")) {
            path = g_strdup_printf("/machine/unattached/%s",
                                   qdict_get_str(item, "name"));
        }
    }
    qobject_unref(resp);
    g_assert_nonnull(path);
    qtest_irq_intercept_out(m->qts, path);
    dma_start(m, MC_DMA_CTL_IRQ_ENABLE_INPLACE, MODE_FILL, RAM_BASE, 0x20, 1, 0,
              0);
    g_assert_false(qtest_get_irq(m->qts, 6));
    wait_stopped(m);
    g_assert_true(qtest_get_irq(m->qts, 6));
    wr(m, MC_DMA_CAUSE_OFFSET, 0);
    g_assert_false(qtest_get_irq(m->qts, 6));
    g_free(mc_finish(m));
}

/* The largest transfer (4 GiB) must not run inside the store. */
static void test_huge_transfer_is_bounded(void)
{
    const int64_t start = g_get_monotonic_time();
    Mc *m = mc_start("");
    uint32_t at;

    dma_start(m, 0, MODE_FILL, RAM_BASE, 0xffff, 0xffff, 0, 0);
    g_assert_true(running(m));
    g_assert_cmphex(rd(m, MC_DMA_MEMADR_OFFSET), ==, RAM_BASE);
    qtest_clock_step(m->qts, 100000);
    at = rd(m, MC_DMA_MEMADR_OFFSET);
    g_assert_cmpuint(at - RAM_BASE, <=, 3 * SLICE);
    g_assert_true(running(m));
    qtest_clock_step(m->qts, 1000000);
    g_assert_cmpuint(rd(m, MC_DMA_MEMADR_OFFSET) - RAM_BASE, <=, 8 * SLICE);
    wr(m, MC_DMA_STDMA_OFFSET, 0);
    g_assert_false(running(m));
    /* The same lines over and over: one 32 KiB line rewritten 65535 times. */
    dma_start(m, 0, MODE_FILL, RAM_BASE, 0x8000, 0xffff, -0x8000, 0);
    g_assert_true(running(m));
    qtest_clock_step(m->qts, 100000);
    wr(m, MC_DMA_STDMA_OFFSET, 0);
    g_assert_false(running(m));
    g_assert_cmpuint(g_get_monotonic_time() - start, <, 20 * G_USEC_PER_SEC);
    g_free(mc_finish(m));
}

static uint32_t rng_next(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8 | *s << 24;
}

/* Hostile registers and tables: the engine stays inside main memory. */
static void test_hostile_registers(void)
{
    static const uint32_t aims[] = {
        0x1fa00000, 0x1fb80000, 0x1f000000, 0x1f400000, 0xfffff000, 0x00000000,
        0x18000000, 0x2ffff000, 0x30000000, 0x08000000, 0x17fff000,
    };
    uint32_t rng = 0x5eed1234;
    g_autofree char *log = NULL;
    uint32_t cpuctrl0;
    Mc *m = mc_start("");
    int unimp = 0;

    cpuctrl0 = rd(m, MC_CPUCTRL0_OFFSET);
    for (int i = 0; i < 400; i++) {
        uint32_t ctl = rng_next(&rng) & (MC_DMA_CTL_TLB_TRANSLATE_INPLACE | 3 |
                                         0x200 | MC_DMA_CTL_IRQ_ENABLE_INPLACE);
        uint32_t mode = rng_next(&rng) & 0x7f;
        uint32_t mem = rng_next(&rng) & 1 ? SEGMENT + (rng_next(&rng) & 0x3fffff)
                                          : rng_next(&rng);

        for (int e = 0; e < 16; e++) {
            qtest_writel(m->qts, TABLE + 4 * e,
                         (aims[rng_next(&rng) % ARRAY_SIZE(aims)] >> 12) << 6 |
                         (rng_next(&rng) & 0x3e));
        }
        for (int t = 0; t < 4; t++) {
            wr(m, MC_DMA_TLB_HI_OFFSET + t * MC_DMA_TLB_HI_STRIDE,
               t ? rng_next(&rng) : SEGMENT);
            wr(m, MC_DMA_TLB_LO_OFFSET + t * MC_DMA_TLB_LO_STRIDE,
               t ? rng_next(&rng) : (uint32_t)(TABLE >> 6) | PTE_VALID);
        }
        wr(m, MC_DMA_CAUSE_OFFSET, 0);
        wr(m, MC_DMA_CTL_OFFSET, ctl);
        wr(m, MC_DMA_MEMADR_OFFSET, mem);
        wr(m, MC_DMA_MODE_OFFSET, mode);
        wr(m, MC_DMA_SIZE_OFFSET, rng_next(&rng));
        wr(m, MC_DMA_STRIDE_OFFSET, rng_next(&rng));
        wr(m, MC_DMA_GIO_ADRS_OFFSET, rng_next(&rng));
        qtest_clock_step(m->qts, 200000);
        wr(m, MC_DMA_STDMA_OFFSET, rng_next(&rng) & 1);
        qtest_clock_step(m->qts, 100000);
        wr(m, MC_DMA_STDMA_OFFSET, 0);
        g_assert_false(running(m));
    }
    /* The MC's own registers were never a target. */
    g_assert_cmphex(rd(m, MC_CPUCTRL0_OFFSET), ==, cpuctrl0);
    g_assert_cmphex(rd(m, MC_MEMCFG0_OFFSET), ==, 0x67200000);
    log = mc_finish(m);
    for (const char *p = log; (p = strstr(p, "DMA with")); p++) {
        unimp++;
    }
    g_assert_cmpint(unimp, <=, 16);
}

/* A reset stops a transfer for good. */
static void test_reset_stops(void)
{
    Mc *m = mc_start("");

    qtest_writel(m->qts, RAM_BASE + 0x100000, 0x44444444);
    dma_start(m, 0, MODE_FILL, RAM_BASE, 0xffff, 0xffff, 0, 0);
    g_assert_true(running(m));
    qtest_clock_step(m->qts, 1000000);
    qtest_qmp_assert_success(m->qts, "{'execute': 'system_reset'}");
    g_assert_false(running(m));
    wr(m, MC_MEMCFG0_OFFSET, 0x67200000);
    qtest_clock_step(m->qts, 10000000);
    g_assert_cmphex(qtest_readl(m->qts, RAM_BASE + 0x100000), ==, 0x44444444);
    g_free(mc_finish(m));
}

/* A transfer in flight comes across a migration and finishes. */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-mc-dma-mig-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    const uint32_t total = 32 * MIB;
    Mc *from = mc_start("");
    Mc *to = mc_start("-incoming defer");

    qtest_writel(from->qts, RAM_BASE + total - 4, 0x33333333);
    dma_start(from, 0, MODE_FILL, RAM_BASE, 0x8000, total / 0x8000, 0, 0);
    qtest_clock_step(from->qts, 1000000);
    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");

    g_assert_true(running(to));
    wait_stopped(to);
    g_assert_cmphex(rd(to, MC_DMA_CAUSE_OFFSET), ==, MC_DMA_CAUSE_COMPLETE_INPLACE);
    g_assert_cmphex(qtest_readl(to->qts, RAM_BASE + total - 4), ==, 0);
    g_free(mc_finish(to));
    g_free(mc_finish(from));
    unlink(socket);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/sgi-mc-dma/fill-runs-in-time", test_fill_runs_in_time);
    qtest_add_func("/sgi-mc-dma/host-to-board", test_host_to_board);
    qtest_add_func("/sgi-mc-dma/board-to-host-negative-stride",
                   test_board_to_host_negative_stride);
    qtest_add_func("/sgi-mc-dma/translation", test_translation);
    qtest_add_func("/sgi-mc-dma/translation-software-bits",
                   test_translation_ignores_software_bits);
    qtest_add_func("/sgi-mc-dma/translation-faults", test_translation_faults);
    qtest_add_func("/sgi-mc-dma/stop-and-resume", test_stop_and_resume);
    qtest_add_func("/sgi-mc-dma/board-absent-or-refusing",
                   test_board_absent_or_refusing);
    qtest_add_func("/sgi-mc-dma/completion-interrupt",
                   test_completion_interrupt);
    qtest_add_func("/sgi-mc-dma/completion-reaches-int2",
                   test_completion_reaches_int2);
    qtest_add_func("/sgi-mc-dma/huge-transfer-is-bounded",
                   test_huge_transfer_is_bounded);
    qtest_add_func("/sgi-mc-dma/hostile-registers", test_hostile_registers);
    qtest_add_func("/sgi-mc-dma/reset-stops", test_reset_stops);
    qtest_add_func("/sgi-mc-dma/migration", test_migration);
    return g_test_run();
}
