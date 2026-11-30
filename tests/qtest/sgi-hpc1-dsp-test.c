/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo HPC1's DSP interface and memory, on a stand-in PROM. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-hpc1-regs.h"
#include "sgi-int2-regs.h"
#include "sgi-migrate.h"

#define HPC1        UINT64_C(0x1fb80000)
#define PROM_SIZE   524288
#define R3000_PROM_SIZE 262144
#define SRAM        (HPC1 + HPC1_DSP_SRAM_OFFSET)
#define SRAM_WORDS  HPC1_DSP_SRAM_COUNT
#define RESET_HELD  0x1
#define RUN_32K     0x8
#define STATUS_HS   0x2
/* INT2 local 1 status, a byte register. */
#define LOCAL1      (HPC1 + 0x1c0 + INT2_LOCAL1_STATUS_OFFSET)

static char *tmpdir;

static QTestState *start_on(const char *machine, size_t prom_size,
                            const char *extra)
{
    g_autofree uint8_t *image = g_malloc0(prom_size);
    g_autofree char *path = g_build_filename(tmpdir, "spin.bin", NULL);

    stl_be_p(image, 0x1000ffff);    /* b . */
    g_assert_true(g_file_set_contents(path, (char *)image, prom_size, NULL));
    return qtest_initf("-M %s -bios %s %s", machine, path, extra);
}

static QTestState *start(const char *extra)
{
    return start_on("indigo-r4000", PROM_SIZE, extra);
}

static QTestState *start_r3000(void)
{
    return start_on("indigo-r3000", R3000_PROM_SIZE, "");
}

static uint32_t rd(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, HPC1 + off);
}

static void wr(QTestState *qts, unsigned off, uint32_t value)
{
    qtest_writel(qts, HPC1 + off, value);
}

static uint32_t word(QTestState *qts, unsigned n)
{
    return qtest_readl(qts, SRAM + 4 * n);
}

static void set_word(QTestState *qts, unsigned n, uint32_t value)
{
    qtest_writel(qts, SRAM + 4 * n, value);
}

static unsigned count(const char *text, const char *needle)
{
    unsigned n = 0;

    for (const char *p = strstr(text, needle); p; p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

/* The loader's sequence: reset, a ring address in word 0, then run. */
static void irix_run(QTestState *qts)
{
    wr(qts, HPC1_DSP_MISC_OFFSET, 9);
    set_word(qts, 0, 0x1a2b3c);
    set_word(qts, 1, 0x1);
    wr(qts, HPC1_DSP_MISC_OFFSET, RUN_32K);
}

/* The PROM's sequence around the probe: load, clear the state, release. */
static void probe(QTestState *qts, uint32_t volume)
{
    wr(qts, HPC1_DSP_MISC_OFFSET, RESET_HELD);
    set_word(qts, 0, 0xffffffff);
    set_word(qts, 2, volume);
    wr(qts, HPC1_DSP_MISC_OFFSET, RUN_32K);
}

static void test_memory_words(void)
{
    QTestState *qts = start("");

    /* 24 bits are stored; the slot's top byte reads zero and drops writes. */
    set_word(qts, 5, 0xffffffff);
    g_assert_cmphex(word(qts, 5), ==, 0x00ffffff);
    set_word(qts, 5, 0x12345678);
    g_assert_cmphex(word(qts, 5), ==, 0x00345678);
    /* The first and last words, and a neighbour that must not change. */
    set_word(qts, 0, 0xa1a2a3);
    set_word(qts, SRAM_WORDS - 1, 0xb1b2b3);
    g_assert_cmphex(word(qts, 0), ==, 0xa1a2a3);
    g_assert_cmphex(word(qts, SRAM_WORDS - 1), ==, 0xb1b2b3);
    g_assert_cmphex(word(qts, 1), ==, 0);
    /* Byte and halfword lanes of the big-endian slot. */
    qtest_writeb(qts, SRAM + 4 * 7 + 3, 0x5a);
    qtest_writew(qts, SRAM + 4 * 7 + 0, 0xffff);
    g_assert_cmphex(word(qts, 7), ==, 0x00ff005a);
    qtest_writew(qts, SRAM + 4 * 7 + 2, 0x1234);
    g_assert_cmphex(qtest_readb(qts, SRAM + 4 * 7 + 0), ==, 0);
    g_assert_cmphex(qtest_readb(qts, SRAM + 4 * 7 + 1), ==, 0xff);
    g_assert_cmphex(qtest_readb(qts, SRAM + 4 * 7 + 2), ==, 0x12);
    g_assert_cmphex(qtest_readw(qts, SRAM + 4 * 7 + 2), ==, 0x1234);
    qtest_quit(qts);
}

static void test_every_word(void)
{
    QTestState *qts = start("");

    for (unsigned n = 0; n < SRAM_WORDS; n++) {
        set_word(qts, n, 0xa50000 | n);
    }
    for (unsigned n = 0; n < SRAM_WORDS; n++) {
        g_assert_cmphex(word(qts, n), ==, 0xa50000 | n);
    }
    qtest_quit(qts);
}

static void test_revision_probe(void)
{
    QTestState *qts = start("");

    /* Nothing answers before the DSP is released. */
    wr(qts, HPC1_DSP_MISC_OFFSET, RESET_HELD);
    set_word(qts, 0, 0xffffffff);
    g_assert_cmphex(word(qts, 1), ==, 0);
    /* A zero volume ends the program at once: state 2. */
    probe(qts, 0);
    g_assert_cmphex(word(qts, 0), ==, 2);
    g_assert_cmphex(word(qts, 1), ==, 10);
    g_assert_cmphex(word(qts, 1) & 0x80, ==, 0);
    /* The PROM's release raises no handshake word, status or interrupt. */
    g_assert_cmphex(rd(qts, HPC1_DSP_HAND_TX_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, 0);
    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    /* A volume leaves the state at 1: no tune plays. */
    probe(qts, 0x40);
    g_assert_cmphex(word(qts, 0), ==, 1);
    g_assert_cmphex(word(qts, 1), ==, 10);
    g_assert_cmphex(word(qts, 2), ==, 0x40);
    /* Storing run again while running is no release; neither is a reset. */
    set_word(qts, 0, 0x777);
    wr(qts, HPC1_DSP_MISC_OFFSET, RUN_32K);
    g_assert_cmphex(word(qts, 0), ==, 0x777);
    wr(qts, HPC1_DSP_MISC_OFFSET, 0x9);
    g_assert_cmphex(word(qts, 0), ==, 0x777);
    /* The diagnostic's run value, with the sign-extension bits, releases. */
    set_word(qts, 0, 0xffffffff);
    set_word(qts, 2, 0);
    wr(qts, HPC1_DSP_MISC_OFFSET, 0x48);
    g_assert_cmphex(word(qts, 0), ==, 2);
    qtest_quit(qts);
}

/* The R3000 board has no audio device; the HPC1's DSP memory answers alone. */
static void test_revision_probe_r3000(void)
{
    QTestState *qts = start_r3000();

    /* The PROM's start-up store, then its probe: volume zero, then a tune. */
    wr(qts, HPC1_DSP_MISC_OFFSET, 9);
    probe(qts, 0);
    g_assert_cmphex(word(qts, 0), ==, 2);
    g_assert_cmphex(word(qts, 1), ==, 10);
    probe(qts, 0x40);
    g_assert_cmphex(word(qts, 0), ==, 1);
    g_assert_cmphex(word(qts, 1), ==, 10);
    qtest_quit(qts);
}

/* The alive reply reaches INT2 local 1 bit 4 on the R3000 board as well. */
static void test_irix_alive_r3000(void)
{
    QTestState *qts = start_r3000();

    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    irix_run(qts);
    g_assert_cmphex(rd(qts, HPC1_DSP_HAND_TX_OFFSET), ==, 0xffff);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, STATUS_HS);
    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==,
                    INT2_LOCAL1_DSP);
    wr(qts, HPC1_DSP_INT_STATUS_OFFSET, 0xfffffffd);
    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    qtest_quit(qts);
}

static void test_irix_alive(void)
{
    QTestState *qts = start("");

    /* A release with a ring address in word 0 is IRIX's: an alive reply. */
    irix_run(qts);
    g_assert_cmphex(rd(qts, HPC1_DSP_HAND_TX_OFFSET), ==, 0xffff);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, STATUS_HS);
    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==,
                    INT2_LOCAL1_DSP);
    /* The PROM's answer is not given: the words stay as IRIX left them. */
    g_assert_cmphex(word(qts, 0), ==, 0x1a2b3c);
    g_assert_cmphex(word(qts, 1), ==, 1);
    /* Storing the others' bits set and bit 1 clear drops the line. */
    wr(qts, HPC1_DSP_INT_STATUS_OFFSET, 0xfffffffd);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, 0);
    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    /* The reply word stays readable, as the handler reads it after. */
    g_assert_cmphex(rd(qts, HPC1_DSP_HAND_TX_OFFSET), ==, 0xffff);
    /* A store that leaves bit 1 set keeps the line up. */
    irix_run(qts);
    wr(qts, HPC1_DSP_INT_STATUS_OFFSET, 0xfffffffb);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, STATUS_HS);
    wr(qts, HPC1_DSP_INT_STATUS_OFFSET, 0);
    g_assert_cmphex(qtest_readb(qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    /* Nothing else completes: a DMA start never sets end-of-DMA. */
    wr(qts, HPC1_DSP_DMA_CTRL_OFFSET, 1);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, 0);
    qtest_quit(qts);
}

static void test_registers(void)
{
    static const struct { unsigned off; uint32_t mask; } kept[] = {
        { HPC1_DSP_DMA_COUNT_OFFSET, 0xffffffff },
        { HPC1_DSP_GIO_LOW_OFFSET, 0xffff },
        { HPC1_DSP_GIO_HIGH_OFFSET, 0xffff },
        { HPC1_DSP_PBUS_ADDR_OFFSET, 0xffff },
        { HPC1_DSP_HAND_RX_OFFSET, 0xffff },
        { HPC1_DSP_INT_MASK_OFFSET, 0x7 },
        { HPC1_DSP_MISC_OFFSET, 0x7f },
        { HPC1_DSP_BURST_OFFSET, 0xffffffff },
    };
    QTestState *qts = start("");

    /* The loop clears the reset bit of +0x1b0: make it a PROM release. */
    set_word(qts, 0, 0xffffffff);
    for (size_t i = 0; i < ARRAY_SIZE(kept); i++) {
        g_assert_cmphex(rd(qts, kept[i].off), ==, 0);
        wr(qts, kept[i].off, 0xffffffff);
        g_assert_cmphex(rd(qts, kept[i].off), ==, kept[i].mask);
        wr(qts, kept[i].off, 0);
        g_assert_cmphex(rd(qts, kept[i].off), ==, 0);
    }
    /* A byte store changes its lane only. */
    wr(qts, HPC1_DSP_GIO_LOW_OFFSET, 0x1234);
    qtest_writeb(qts, HPC1 + HPC1_DSP_GIO_LOW_OFFSET + 3, 0xab);
    g_assert_cmphex(rd(qts, HPC1_DSP_GIO_LOW_OFFSET), ==, 0x12ab);
    /* The DMA control keeps direction and folding, never the go bit. */
    wr(qts, HPC1_DSP_DMA_CTRL_OFFSET, 0x7);
    g_assert_cmphex(rd(qts, HPC1_DSP_DMA_CTRL_OFFSET), ==, 0x6);
    /* Nothing but a release sets an interrupt or handshake word. */
    wr(qts, HPC1_DSP_INT_STATUS_OFFSET, 0xffffffff);
    g_assert_cmphex(rd(qts, HPC1_DSP_INT_STATUS_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, HPC1_DSP_HAND_TX_OFFSET), ==, 0);
    qtest_quit(qts);
}

static void test_refused(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "refused.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);
    g_autofree char *text = NULL;
    QTestState *qts = start(extra);

    /* A DMA start, a handshake write and the counter are logged once each. */
    for (int i = 0; i < 3; i++) {
        wr(qts, HPC1_DSP_DMA_CTRL_OFFSET, 1);
        wr(qts, HPC1_DSP_HAND_TX_OFFSET, 5);
        g_assert_cmphex(rd(qts, HPC1_DSP_COUNTER_OFFSET), ==, 0);
        g_assert_cmphex(rd(qts, HPC1_DSP_DMA_CTRL_OFFSET), ==, 0);
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_cmpuint(count(text, "write at 0x190: Unimplemented"), ==, 1);
    g_assert_cmpuint(count(text, "write at 0x198: ReadOnly"), ==, 1);
    g_assert_cmpuint(count(text, "read at 0x194: Unimplemented"), ==, 1);
    g_assert_cmpuint(count(text, "sgi-hpc1:"), ==, 3);
}

static void test_reset(void)
{
    QTestState *qts = start("");

    probe(qts, 0);
    wr(qts, HPC1_DSP_GIO_LOW_OFFSET, 0x55);
    qtest_system_reset(qts);
    g_assert_cmphex(word(qts, 0), ==, 0);
    g_assert_cmphex(word(qts, 1), ==, 0);
    g_assert_cmphex(rd(qts, HPC1_DSP_GIO_LOW_OFFSET), ==, 0);
    g_assert_cmphex(rd(qts, HPC1_DSP_MISC_OFFSET), ==, 0);
    qtest_quit(qts);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "dsp.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    probe(from, 0x40);
    irix_run(from);
    set_word(from, SRAM_WORDS - 1, 0xc0ffee);
    wr(from, HPC1_DSP_PBUS_ADDR_OFFSET, 0xc030);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    g_assert_cmphex(word(to, 0), ==, 0x1a2b3c);
    g_assert_cmphex(word(to, 2), ==, 0x40);
    g_assert_cmphex(rd(to, HPC1_DSP_INT_STATUS_OFFSET), ==, STATUS_HS);
    g_assert_cmphex(rd(to, HPC1_DSP_HAND_TX_OFFSET), ==, 0xffff);
    g_assert_cmphex(qtest_readb(to, LOCAL1) & INT2_LOCAL1_DSP, ==,
                    INT2_LOCAL1_DSP);
    g_assert_cmphex(word(to, SRAM_WORDS - 1), ==, 0xc0ffee);
    g_assert_cmphex(rd(to, HPC1_DSP_PBUS_ADDR_OFFSET), ==, 0xc030);
    g_assert_cmphex(rd(to, HPC1_DSP_MISC_OFFSET), ==, RUN_32K);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = { "spin.bin", "refused.log", "dsp.sock" };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-hpc1-dsp-XXXXXX", NULL);
    qtest_add_func("/sgi-hpc1-dsp/memory-words", test_memory_words);
    qtest_add_func("/sgi-hpc1-dsp/revision-probe", test_revision_probe);
    qtest_add_func("/sgi-hpc1-dsp/revision-probe-r3000",
                   test_revision_probe_r3000);
    qtest_add_func("/sgi-hpc1-dsp/every-word", test_every_word);
    qtest_add_func("/sgi-hpc1-dsp/irix-alive", test_irix_alive);
    qtest_add_func("/sgi-hpc1-dsp/irix-alive-r3000", test_irix_alive_r3000);
    qtest_add_func("/sgi-hpc1-dsp/registers", test_registers);
    qtest_add_func("/sgi-hpc1-dsp/refused", test_refused);
    qtest_add_func("/sgi-hpc1-dsp/reset", test_reset);
    qtest_add_func("/sgi-hpc1-dsp/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
