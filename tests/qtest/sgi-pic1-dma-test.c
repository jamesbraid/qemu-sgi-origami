/* SPDX-License-Identifier: BSD-3-Clause */
/* Register-contract tests of the PIC1's graphics DMA, against pic1.rst. */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

#define PIC1        UINT64_C(0x1fa00000)
#define PROM_SIZE   262144
#define SYSID       0x00008
#define DABR        0xa0000
#define GDMA_START  0xa0100

#define SYSID_ERR   (1u << 2)
#define SYSID_DONE  (1u << 3)

/* The test board: 1 MiB of RAM on the graphics window, and its counters. */
#define BOARD       UINT64_C(0x1f100000)
#define BOARD_SIZE  0x100000
#define BOARD_REGS  UINT64_C(0x1f3e0000)
#define B_COUNT     0x0
#define B_ADDR      0x4
#define B_LEN       0x8
#define B_REFUSE    0xc
#define BOARD_ARGS  "-device sgi-mc-gdma-test,gio-base=0x1f100000," \
                    "ram-size=0x100000,reg-base=0x1f3e0000"

#define CTL_GTOH    0x2000
#define CTL_LAST    0x8000
#define CTL_FULLPG  0x40000000u

/* The most descriptors, and bytes in one descriptor and in one start. */
#define MAX_DESCRIPTORS 4096
#define MAX_DESC_BYTES  (1 << 20)
#define MAX_BYTES       (16 << 20)

#define CHAIN       0x1000
#define HOST        0x2000
#define OUT_BUS_ERROR 0

typedef struct {
    QTestState *qts;
    char *dir, *prom, *log;
} Pic1;

static Pic1 *start(const char *extra)
{
    Pic1 *p = g_new0(Pic1, 1);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);

    p->dir = g_dir_make_tmp("sgi-pic1-dma-XXXXXX", NULL);
    p->prom = g_build_filename(p->dir, "prom.bin", NULL);
    p->log = g_build_filename(p->dir, "log.txt", NULL);
    g_assert_true(g_file_set_contents(p->prom, (char *)image, PROM_SIZE,
                                      NULL));
    p->qts = qtest_initf("-M indigo -cpu R3000A -m 32M -bios %s "
                         "-d guest_errors,unimp -D %s %s %s",
                         p->prom, p->log, BOARD_ARGS, extra);
    return p;
}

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

static uint32_t board(Pic1 *p, unsigned reg)
{
    return qtest_readl(p->qts, BOARD_REGS + reg);
}

/* The descriptor at @at: address, control, graphics address, stride, next. */
static void desc(Pic1 *p, uint32_t at, uint32_t host, uint32_t ctl,
                 uint32_t gio, uint32_t lines, uint32_t next)
{
    const uint32_t w[5] = { host, ctl, gio, lines, next };

    for (int i = 0; i < 5; i++) {
        qtest_writel(p->qts, at + 4 * i, w[i]);
    }
}

/* Point the chip at @first and start it, as the PROM does. */
static uint32_t run(Pic1 *p, uint32_t first)
{
    wr(p, DABR, first);
    wr(p, GDMA_START, 0);
    return rd(p, SYSID);
}

static void fill_host(Pic1 *p, uint32_t at, unsigned n)
{
    g_autofree uint8_t *b = g_malloc(n);

    for (unsigned i = 0; i < n; i++) {
        b[i] = i;
    }
    qtest_memwrite(p->qts, at, b, n);
}

/* A chain of two descriptors to the board, then back; one call for each. */
static void test_chain_both_ways(void)
{
    Pic1 *p = start("");
    uint8_t back[16], pattern[16];

    fill_host(p, HOST, 16);
    desc(p, CHAIN, HOST, 8, BOARD + 0x100, 0, CHAIN + 0x14);
    desc(p, CHAIN + 0x14, HOST + 8, 8 | CTL_LAST, BOARD + 0x108, 0, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_DONE);
    qtest_memread(p->qts, BOARD + 0x100, back, 16);
    qtest_memread(p->qts, HOST, pattern, 16);
    g_assert_cmpmem(back, 16, pattern, 16);
    /* Each descriptor is one transaction, whatever its length in words. */
    g_assert_cmpuint(board(p, B_COUNT), ==, 2);
    g_assert_cmphex(board(p, B_ADDR), ==, BOARD + 0x108);
    g_assert_cmpuint(board(p, B_LEN), ==, 8);

    desc(p, CHAIN, HOST + 0x100, CTL_GTOH | 16 | CTL_LAST, BOARD + 0x100, 0, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_DONE);
    qtest_memread(p->qts, HOST + 0x100, back, 16);
    g_assert_cmpmem(back, 16, pattern, 16);
    g_assert_cmpuint(board(p, B_COUNT), ==, 3);
    quit(p);
}

/* Lines are lines-field plus one, each count plus a signed stride apart. */
static void test_strides(void)
{
    Pic1 *p = start("");
    static const uint8_t forward[12] = { 0, 1, 2, 3, 16, 17, 18, 19,
                                         32, 33, 34, 35 };
    static const uint8_t backward[12] = { 0x40, 0x41, 0x42, 0x43,
                                          0x3c, 0x3d, 0x3e, 0x3f,
                                          0x38, 0x39, 0x3a, 0x3b };
    uint8_t got[12];

    fill_host(p, HOST, 0x80);
    desc(p, CHAIN, HOST, 4 | CTL_LAST, BOARD, 12 << 16 | 2, 0);
    g_assert_cmphex(run(p, CHAIN) & SYSID_DONE, ==, SYSID_DONE);
    qtest_memread(p->qts, BOARD, got, 12);
    g_assert_cmpmem(got, 12, forward, 12);
    g_assert_cmpuint(board(p, B_LEN), ==, 12);

    desc(p, CHAIN, HOST + 0x40, 4 | CTL_LAST, BOARD + 0x100,
         (0x10000 - 8) << 16 | 2, 0);
    g_assert_cmphex(run(p, CHAIN) & SYSID_DONE, ==, SYSID_DONE);
    qtest_memread(p->qts, BOARD + 0x100, got, 12);
    g_assert_cmpmem(got, 12, backward, 12);
    quit(p);
}

/* A zero count with bit 30 is a 4096-byte chunk. */
static void test_whole_page(void)
{
    Pic1 *p = start("");
    g_autofree uint8_t *got = g_malloc(4096);
    g_autofree uint8_t *want = g_malloc(4096);

    fill_host(p, HOST, 4096);
    desc(p, CHAIN, HOST, CTL_FULLPG | CTL_LAST, BOARD, 0, 0);
    g_assert_cmphex(run(p, CHAIN) & SYSID_DONE, ==, SYSID_DONE);
    g_assert_cmpuint(board(p, B_LEN), ==, 4096);
    qtest_memread(p->qts, BOARD, got, 4096);
    qtest_memread(p->qts, HOST, want, 4096);
    g_assert_cmpmem(got, 4096, want, 4096);
    quit(p);
}

/* What no software shows is refused and logged, and moves nothing. */
static void test_unimplemented_is_refused(void)
{
    static const uint32_t ctls[] = {
        0 | CTL_LAST,                   /* a zero count */
        CTL_FULLPG | 8 | CTL_LAST,      /* a count and the page bit */
        0x1000 | 8 | CTL_LAST,          /* accumulate */
        0x4000 | 8 | CTL_LAST,          /* line increment */
        0x80000000u | 8 | CTL_LAST,     /* stride increment */
    };
    Pic1 *p = start("");
    g_autofree char *log = NULL;

    for (int i = 0; i < ARRAY_SIZE(ctls); i++) {
        desc(p, CHAIN, HOST, ctls[i], BOARD, 0, 0);
        g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==,
                        SYSID_ERR);
    }
    g_assert_cmpuint(board(p, B_COUNT), ==, 0);
    log = finish(p);
    g_assert_nonnull(strstr(log, "graphics DMA with an accumulate, line-"
                            "increment or stride-increment descriptor"));
    g_assert_nonnull(strstr(log, "a zero or doubled count is not modelled"));
}

/* Each bound is the last size taken: a loop, one descriptor, one start. */
static void test_chain_bounds(void)
{
    /* A mebibyte as 2048 bytes by 512 lines; the board's window is that big. */
    const uint32_t mebi = 2048 | CTL_LAST, lines = 511;
    Pic1 *p = start("");

    /* A descriptor that is its own next: the 4097th would be one too many. */
    desc(p, CHAIN, HOST, 4, BOARD, 0, CHAIN);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    g_assert_cmpuint(board(p, B_COUNT), ==, MAX_DESCRIPTORS);

    /* One descriptor of a mebibyte goes, and one more line is refused. */
    desc(p, CHAIN, HOST, mebi, BOARD, lines, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_DONE);
    g_assert_cmpuint(board(p, B_LEN), ==, MAX_DESC_BYTES);
    desc(p, CHAIN, HOST, mebi, BOARD, lines + 1, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    g_assert_cmpuint(board(p, B_COUNT), ==, MAX_DESCRIPTORS + 1);

    /* A chain of exactly 16 MiB goes; a loop of mebibytes stops at 16 MiB. */
    for (int i = 0; i < MAX_BYTES / MAX_DESC_BYTES; i++) {
        desc(p, CHAIN + 0x14 * i, HOST, i == 15 ? mebi : 2048, BOARD, lines,
             CHAIN + 0x14 * (i + 1));
    }
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_DONE);
    desc(p, CHAIN, HOST, 2048, BOARD, lines, CHAIN);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    g_assert_cmpuint(board(p, B_COUNT), ==,
                     MAX_DESCRIPTORS + 1 + 2 * (MAX_BYTES / MAX_DESC_BYTES));
    quit(p);
}

/* A negative stride that runs below zero is an error, not a wrap to zero. */
static void test_stride_below_zero(void)
{
    Pic1 *p = start("");
    g_autofree char *log = NULL;

    qtest_writel(p->qts, 0, 0xdeadbeef);
    desc(p, CHAIN, 8, CTL_GTOH | 4 | CTL_LAST, BOARD, 0xfff0 << 16 | 2, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    g_assert_cmphex(qtest_readl(p->qts, 0), ==, 0xdeadbeef);
    log = finish(p);
    g_assert_nonnull(strstr(log, "no memory answers at 0x8"));
}

/* @n more test boards, each touching the last window and not overlapping. */
static char *more_boards(unsigned n)
{
    GString *s = g_string_new("");

    for (unsigned i = 1; i <= n; i++) {
        g_string_append_printf(s, " -device sgi-mc-gdma-test,gio-base=0x%x,"
                               "ram-size=0x1000,reg-base=0x%x",
                               0x1f200000 + (i - 1) * 0x1000,
                               0x1f3e0000 + i * 0x1000);
    }
    return g_string_free(s, false);
}

/* Windows may touch but not overlap, and the PIC1 takes four of them. */
static void test_targets(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-pic1-dma-XXXXXX", NULL);
    g_autofree char *prom = g_build_filename(dir, "prom.bin", NULL);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *three = more_boards(3), *four = more_boards(4);
    g_autofree char *clash = g_strdup_printf(
        "%s -device sgi-mc-gdma-test,gio-base=0x1f0ffff0,ram-size=0x14,"
        "reg-base=0x1f3e1000", BOARD_ARGS);
    g_autofree char *cap = g_strdup_printf("%s%s", BOARD_ARGS, four);
    Pic1 *p = start(three);
    g_auto(GStrv) args = NULL;

    quit(p);
    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    for (int i = 0; i < 2; i++) {
        g_autofree char *line = g_strdup_printf(
            "%s -M indigo -cpu R3000A -bios %s -display none -S -qmp stdio %s",
            qtest_qemu_binary(NULL), prom, i ? cap : clash);
        args = g_strsplit(line, " ", -1);
        assert_qtest_launch_rejected((const char *const *)args,
                                     "bad or overlapping window");
        g_strfreev(args);
        args = NULL;
    }
    unlink(prom);
    rmdir(dir);
}

/* Memory or a board that does not answer ends the transfer quietly. */
static void test_unanswered(void)
{
    Pic1 *p = start("");
    g_autofree char *log = NULL;

    qtest_irq_intercept_out(p->qts, "/machine/pic1");
    /* No memory behind the descriptor, or behind the data. */
    g_assert_cmphex(run(p, 0x30000000) & (SYSID_DONE | SYSID_ERR), ==,
                    SYSID_ERR);
    desc(p, CHAIN, 0x30000000, 8 | CTL_LAST, BOARD, 0, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    /* No board at the graphics address: the empty window raises nothing. */
    desc(p, CHAIN, HOST, 8 | CTL_LAST, 0x1f200000, 0, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    g_assert_false(qtest_get_irq(p->qts, OUT_BUS_ERROR));
    /* A board that refuses it. */
    qtest_writel(p->qts, BOARD_REGS + B_REFUSE, 1);
    desc(p, CHAIN, HOST, 8 | CTL_LAST, BOARD, 0, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_ERR);
    g_assert_cmpuint(board(p, B_COUNT), ==, 1);
    /* The next start begins clean. */
    qtest_writel(p->qts, BOARD_REGS + B_REFUSE, 0);
    g_assert_cmphex(run(p, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, SYSID_DONE);
    /* A reset clears the flags. */
    qtest_system_reset(p->qts);
    g_assert_cmphex(rd(p, SYSID) & (SYSID_DONE | SYSID_ERR), ==, 0);
    log = finish(p);
    g_assert_nonnull(strstr(log, "no memory answers at 0x30000000"));
    g_assert_nonnull(strstr(log, "no board took the transfer at 0x1f200000"));
}

/* Migrate a machine whose last chain was @ctl: sysid keeps its answer. */
static void migrate_flags(uint32_t ctl, uint32_t want)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-pic1-dma-mig-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    Pic1 *from = start("-S");
    Pic1 *to = start("-S -incoming defer");

    desc(from, CHAIN, HOST, ctl, BOARD, 0, 0);
    g_assert_cmphex(run(from, CHAIN) & (SYSID_DONE | SYSID_ERR), ==, want);
    qtest_qmp_assert_success(to->qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from->qts, uri);
    sgi_wait_migration(to->qts, "completed");
    g_assert_cmphex(rd(to, SYSID) & (SYSID_DONE | SYSID_ERR), ==, want);
    quit(to);
    quit(from);
    unlink(socket);
    rmdir(dir);
}

static void test_migration(void)
{
    migrate_flags(8 | CTL_LAST, SYSID_DONE);
    migrate_flags(CTL_LAST, SYSID_ERR);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-pic1-dma/chain-both-ways", test_chain_both_ways);
    qtest_add_func("/sgi-pic1-dma/strides", test_strides);
    qtest_add_func("/sgi-pic1-dma/whole-page", test_whole_page);
    qtest_add_func("/sgi-pic1-dma/unimplemented-is-refused",
                   test_unimplemented_is_refused);
    qtest_add_func("/sgi-pic1-dma/chain-bounds", test_chain_bounds);
    qtest_add_func("/sgi-pic1-dma/stride-below-zero", test_stride_below_zero);
    qtest_add_func("/sgi-pic1-dma/targets", test_targets);
    qtest_add_func("/sgi-pic1-dma/unanswered", test_unanswered);
    qtest_add_func("/sgi-pic1-dma/migration", test_migration);
    return g_test_run();
}
