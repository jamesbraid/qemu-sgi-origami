/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA command stream on the engine's worker thread (kona.rst, "Credits
 * and flow control" and "Reset"): stores queue and return at once, answers
 * reach guest memory when the worker has run the stores before them, the
 * level reads zero once the worker has the command (a smoke test: each read
 * here is a socket round trip, so it shows no bound), a reset and a migration
 * keep what the stores wrote, the worker's DMA reads and writes guest RAM and
 * logs a target that is not RAM, and its flash writes reach the drive. A qtest
 * round trip is slower than the worker, so none of these holds stores in
 * flight: the engine's cargo drain test does. The other KONA qtests run on
 * the worker too and fence before they read.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"

#define KONA_BASE   (SPACE_IO + UINT64_C(11) * 0x1000000)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_CREDIT          KONA_REG(0x800208)
#define REG_PORT_ADDR       KONA_REG(0x8003e8)
#define REG_PORT_DATA       KONA_REG(0x8003f0)
#define REG_COMMAND         KONA_REG(0xc10000)
#define INTERNAL_FLASH      0x800000

#define CMD_EEPROM          0x1ec
#define OP_WRITE            1
#define OP_REPLY_BUFFER     3
#define TYPE_IMAGE          0

#define RETURN_PAGE         UINT64_C(0x320000)
#define OTHER_PAGE          UINT64_C(0x330000)

/* The PROM gives up on a command after this many reads of the credit level. */
#define PROM_READS          5000

#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAPRAM          KONA_REG(0x100000)
#define REG_MAILBOX         KONA_REG(0x800240)
#define INT_CAUSE_MAILBOX   0x10
#define DMA_POOL            0x1ed
#define LIST_CALL_POOL      0x16e
#define POOL_BASE           UINT64_C(0x40000)
#define FLASH_SIZE          0x80000
#define NOT_RAM_PAGE        0x10008000      /* host page 0x8000000: no RAM */

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4,fabric-hub-widget=9"

static void words_out(QTestState *s, const uint32_t *words, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        qtest_writel(s, REG_COMMAND, words[i]);
    }
}

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    qtest_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

static uint32_t port_peek(QTestState *s, uint32_t addr)
{
    qtest_writel(s, REG_PORT_ADDR, addr);
    return qtest_readl(s, REG_PORT_DATA);
}

/* The reply buffer, then a one-word image write: the stores the worker runs. */
static void flash_write_word(QTestState *s, uint64_t page, uint32_t offset,
                             uint32_t word)
{
    words_out(s, (uint32_t[]){ CMD_EEPROM, OP_REPLY_BUFFER,
                               0x10000000 | (uint32_t)(page >> 12),
                               (uint32_t)(page & 0xfff), 0x4000 }, 5);
    words_out(s, (uint32_t[]){ CMD_EEPROM, OP_WRITE, TYPE_IMAGE, offset, 1,
                               word }, 6);
}

/* A guest polls the reply's word 0, which the worker sets last. */
static void wait_for_reply(QTestState *s, uint64_t page)
{
    int64_t deadline = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;

    while (guest_word(s, page) != 1) {
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        g_usleep(100);
    }
}

/* Stores return before they run; the answer arrives when the stream has. */
static void test_the_answer_arrives_once_the_stream_has_run(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);
    static const uint32_t word = 0x7e57ab1e;
    QDict *rsp;

    /* The Hub's window reaches RAM directly, so the pipe keeps its worker. */
    rsp = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': {'path': "
                    "'/machine/module0/kona0', "
                    "'property': 'x-engine-inline'}}");
    g_assert_false(qdict_get_bool(rsp, "return"));
    qobject_unref(rsp);
    flash_write_word(s, RETURN_PAGE, 0x40, word);
    wait_for_reply(s, RETURN_PAGE);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 1);
    g_assert_cmphex(port_peek(s, INTERNAL_FLASH + 0x40), ==, word);
    qtest_quit(s);
}

/*
 * The IO6 PROM waits for the credit level to read zero before each textport
 * command, for up to PROM_READS reads. Each read here is a socket round trip
 * of tens of microseconds, so this only shows the level falls: the engine's
 * cargo test polls at a guest's pace.
 */
static void test_the_credit_level_falls_to_zero_inside_the_proms_bound(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    for (unsigned c = 0; c < 100; c++) {
        /* A filled rectangle: sync, command 5, then its four words. */
        words_out(s, (uint32_t[]){ 1, 5, c & 7, c, 3, 30 + (c & 63) }, 6);
        for (unsigned reads = 0;; reads++) {
            g_assert_cmpuint(reads, <, PROM_READS);
            if (!qtest_readl(s, REG_CREDIT)) {
                break;
            }
        }
    }
    qtest_quit(s);
}

/* A reset keeps what the stores wrote to the flash. */
static void test_a_reset_runs_the_stores_in_flight_first(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);
    static const uint32_t word = 0x5eed1e55;

    flash_write_word(s, RETURN_PAGE, 0x100, word);
    qtest_system_reset(s);
    g_assert_cmphex(port_peek(s, INTERNAL_FLASH + 0x100), ==, word);
    qtest_quit(s);
}

/* A migration carries it too, and the destination goes on from there. */
static void test_a_migration_runs_the_stores_in_flight_first(void)
{
    static const uint32_t word = 0x0ddba115;
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-worker-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);
    from = qtest_init(MACHINE_ARGS);
    dest_args = g_strdup_printf(MACHINE_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    flash_write_word(from, RETURN_PAGE, 0x80, word);
    sgi_migrate_stopped(from, uri);

    g_assert_cmphex(port_peek(to, INTERNAL_FLASH + 0x80), ==, word);
    wait_for_reply(to, RETURN_PAGE);
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/*
 * A display list the pipe reads from guest memory: the pool page is mapped,
 * registered and called, and the list's sync probe is answered on the mailbox.
 * The worker's DMA read goes through the RAM-only callback and the fabric.
 */
static void test_the_worker_reads_a_display_list_from_guest_memory(void)
{
    static const uint32_t list[] = { 1, 9, 0 };
    QTestState *s = qtest_init(MACHINE_ARGS);

    for (unsigned i = 0; i < ARRAY_SIZE(list); i++) {
        uint8_t bytes[4];

        stl_be_p(bytes, list[i]);
        qtest_memwrite(s, POOL_BASE + 4 * i, bytes, sizeof(bytes));
    }
    qtest_writel(s, REG_MAPRAM + 4 * (POOL_BASE >> 14),
                 0x20000000 | (uint32_t)(POOL_BASE >> 12));
    words_out(s, (uint32_t[]){ DMA_POOL, (uint32_t)(POOL_BASE >> 12),
                               0x9000 | (uint32_t)(POOL_BASE & 0xfff),
                               0x4000 }, 4);
    words_out(s, (uint32_t[]){ LIST_CALL_POOL, 0, ARRAY_SIZE(list) }, 3);
    kona_fence(s);
    g_assert_cmphex(qtest_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==,
                    INT_CAUSE_MAILBOX);
    g_assert_cmphex(qtest_readl(s, REG_MAILBOX), ==, 0x1234abcd);
    qtest_quit(s);
}

/* A reply page that is not RAM is a failed DMA, and it is logged. */
static void test_a_dma_target_that_is_not_ram_fails(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *log = NULL;
    g_autofree char *text = NULL;
    g_autofree char *args = NULL;
    GError *err = NULL;
    QTestState *s;

    dir = g_dir_make_tmp("sn0-kona-worker-dma-XXXXXX", &err);
    g_assert_no_error(err);
    log = g_build_filename(dir, "qemu.log", NULL);
    args = g_strdup_printf("-d guest_errors -D %s " MACHINE_ARGS, log);
    s = qtest_init(args);
    words_out(s, (uint32_t[]){ 0x1f2, NOT_RAM_PAGE, 0, 0x4000 }, 4);
    words_out(s, (uint32_t[]){ 0x1e9, 0 }, 2);
    kona_fence(s);
    qtest_quit(s);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "reached no RAM"));
    unlink(log);
    g_rmdir(dir);
}

/* A flash write the worker runs is on the drive after the next pump. */
static void test_a_flash_write_reaches_the_drive(void)
{
    static const uint32_t word = 0x7e57ab1e;
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree char *args = NULL;
    g_autofree uint8_t *image = g_malloc0(FLASH_SIZE);
    g_autofree char *after = NULL;
    GError *err = NULL;
    QTestState *s;
    gsize len;

    dir = g_dir_make_tmp("sn0-kona-worker-flash-XXXXXX", &err);
    g_assert_no_error(err);
    path = g_build_filename(dir, "flash.raw", NULL);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
    args = g_strdup_printf("-drive if=none,id=kflash,file=%s,format=raw "
                           "-global sgi-kona.drive=kflash " MACHINE_ARGS,
                           path);
    s = qtest_init(args);
    flash_write_word(s, RETURN_PAGE, 0x40, word);
    kona_fence(s);
    qtest_quit(s);
    g_assert_true(g_file_get_contents(path, &after, &len, NULL));
    g_assert_cmpuint(len, ==, FLASH_SIZE);
    g_assert_cmphex(ldl_be_p(after + 0x40), ==, word);
    unlink(path);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sn0/origin2000/kona-worker/answer-after-the-stream",
                   test_the_answer_arrives_once_the_stream_has_run);
    qtest_add_func("sn0/origin2000/kona-worker/credit-level-reads-zero",
                   test_the_credit_level_falls_to_zero_inside_the_proms_bound);
    qtest_add_func("sn0/origin2000/kona-worker/display-list-dma-read",
                   test_the_worker_reads_a_display_list_from_guest_memory);
    qtest_add_func("sn0/origin2000/kona-worker/dma-target-not-ram",
                   test_a_dma_target_that_is_not_ram_fails);
    qtest_add_func("sn0/origin2000/kona-worker/flash-write-reaches-drive",
                   test_a_flash_write_reaches_the_drive);
    qtest_add_func("sn0/origin2000/kona-worker/reset-drains",
                   test_a_reset_runs_the_stores_in_flight_first);
    qtest_add_func("sn0/origin2000/kona-worker/migration-drains",
                   test_a_migration_runs_the_stores_in_flight_first);
    return g_test_run();
}
