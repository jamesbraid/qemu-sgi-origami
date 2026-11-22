/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SHub 2 identity rows, on the x-shub2-test fixture machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define LOCAL 0x200000000ULL
#define GLOBAL 0x300000000ULL       /* NASID 0 */
#define CHIP_WORD 0x0ULL
#define SLICE_PRESENT 0x20020010ULL
#define ADDRESS_MODE_WORD 0x20110000ULL
#define PROCESSOR_TYPE_WORD 0x20110010ULL
#define NODE_WORD 0x10060f00ULL
#define CHIP_WORD_VALUE 0x254000ULL /* part 0x254 in bits 27:12 */
#define NODE_WORD_WRITABLE ((0x3fffffULL << 32) | (1ULL << 55))
#define NASID(n) ((uint64_t)(n) << 32)
#define GLOBAL_OF(nasid, shift) (GLOBAL | (uint64_t)(nasid) << (shift))

/* MemTxResult values, as the fixture's probe reports them. */
#define TX_OK 0
#define TX_ERROR 1
#define TX_DECODE_ERROR 2

static const uint64_t rows[] = {
    CHIP_WORD, SLICE_PRESENT, ADDRESS_MODE_WORD, PROCESSOR_TYPE_WORD, NODE_WORD,
};

static char *tmp_dir;
static char *unimp_log;
static unsigned unimp_serial;

static QTestState *start_smp(const char *args, unsigned cpus)
{
    g_free(unimp_log);
    unimp_log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, unimp_serial++);
    return qtest_initf("-machine x-shub2-test%s%s -smp %u -d unimp -D %s",
                       args[0] ? "," : "", args, cpus, unimp_log);
}

static QTestState *start(const char *args)
{
    return start_smp(args, 1);
}

/* Occurrences of @needle in the -d unimp log so far. */
static unsigned log_count(const char *needle)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(unimp_log, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, needle)); p++) {
            n++;
        }
    }
    return n;
}

/* The MemTxResult of an access, which a qtest read or write hides. */
static unsigned probe(QTestState *qts, bool write, uint64_t addr,
                      unsigned size, uint64_t value)
{
    g_autofree char *spec = g_strdup_printf("%c,0x%" PRIx64 ",%u,0x%" PRIx64,
                                            write ? 'w' : 'r', addr, size,
                                            value);
    QDict *reply;
    unsigned result;

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine', 'property': 'probe', 'value': %s}}", spec);
    reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                      "{'path': '/machine', 'property': 'probe-result'}}");
    result = qdict_get_int(reply, "return");
    qobject_unref(reply);
    return result;
}

/* A value the node word would take, so a read-only row's refusal is its own. */
static void assert_write_refused(QTestState *qts, uint64_t addr)
{
    g_assert_cmpuint(probe(qts, true, addr, 8, NASID(2)), ==, TX_ERROR);
}

static uint32_t fixture_count(QTestState *qts, const char *name)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine', 'property': %s}}", name);
    uint32_t value = qdict_get_int(reply, "return");

    qobject_unref(reply);
    return value;
}

/* The word reads address-mode, whatever the machine was given. */
static void test_address_mode(void)
{
    static const unsigned modes[] = { 0, 3, 4 };

    for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
        g_autofree char *args = g_strdup_printf("address-mode=%u", modes[i]);
        QTestState *qts = start(args);

        g_assert_cmphex(qtest_readq(qts, LOCAL + ADDRESS_MODE_WORD), ==,
                        modes[i]);
        g_assert_cmpuint(probe(qts, false, LOCAL + ADDRESS_MODE_WORD, 8, 0), ==,
                         TX_OK);
        assert_write_refused(qts, LOCAL + ADDRESS_MODE_WORD);
        g_assert_cmphex(qtest_readq(qts, LOCAL + ADDRESS_MODE_WORD), ==,
                        modes[i]);
        qtest_quit(qts);
    }
}

static void test_chip_word(void)
{
    QTestState *qts = start("");
    uint64_t word = qtest_readq(qts, LOCAL + CHIP_WORD);

    g_assert_cmphex(word, ==, CHIP_WORD_VALUE);
    g_assert_cmphex((word >> 12) & 0xffff, ==, 0x254);
    g_assert_cmphex((word >> 28) & 0xf, ==, 0);
    assert_write_refused(qts, LOCAL + CHIP_WORD);
    g_assert_cmphex(qtest_readq(qts, LOCAL + CHIP_WORD), ==, CHIP_WORD_VALUE);
    qtest_quit(qts);
}

/* A refused read returns 0 too, so the read must be accepted. */
static void test_processor_type(void)
{
    QTestState *qts = start("");

    g_assert_cmpuint(probe(qts, false, LOCAL + PROCESSOR_TYPE_WORD, 8, 0), ==,
                     TX_OK);
    g_assert_cmphex(qtest_readq(qts, LOCAL + PROCESSOR_TYPE_WORD), ==, 0);
    assert_write_refused(qts, LOCAL + PROCESSOR_TYPE_WORD);
    g_assert_cmpuint(log_count("unsupported"), ==, 1);
    qtest_quit(qts);
}

static void check_window_follows_nasid(unsigned mode)
{
    g_autofree char *args = g_strdup_printf("address-mode=%u", mode);
    unsigned shift = 40 - mode;
    QTestState *qts = start(args);
    uint32_t base = fixture_count(qts, "nasid-notified");
    uint64_t moved = GLOBAL_OF(2, shift);

    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 0);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    qtest_writeq(qts, LOCAL + NODE_WORD, NASID(2));
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, NASID(2));
    g_assert_cmphex(qtest_readq(qts, moved + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    g_assert_cmphex(qtest_readq(qts, moved + NODE_WORD), ==, NASID(2));
    /* The old address no longer reaches the device, so nothing is logged. */
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==, 0);
    g_assert_cmpuint(probe(qts, false, GLOBAL + CHIP_WORD, 8, 0), ==,
                     TX_DECODE_ERROR);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, base + 1);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 2);
    /* A write through the moved window reaches the same word. */
    qtest_writeq(qts, moved + NODE_WORD, NASID(5));
    g_assert_cmphex(qtest_readq(qts, GLOBAL_OF(5, shift) + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    g_assert_cmphex(qtest_readq(qts, moved + CHIP_WORD), ==, 0);
    qtest_quit(qts);
}

/* The window sits at 0x3_0000_0000 | NASID << (40 - address-mode). */
static void test_nasid_moves_the_global_window(void)
{
    check_window_follows_nasid(0);
    check_window_follows_nasid(2);
}

/* Bits 55 and 53:32 take a write; a write that changes any other bit fails. */
static void test_node_word_writable_bits(void)
{
    static const unsigned refused[] = { 0, 11, 28, 31, 54, 56, 58, 63 };
    QTestState *qts = start("");
    uint32_t notified = fixture_count(qts, "nasid-notified");
    unsigned lines = 0;

    /* Sharing fields and the range check leave the NASID, and the window. */
    qtest_writeq(qts, LOCAL + NODE_WORD, 1ULL << 46);
    qtest_writeq(qts, LOCAL + NODE_WORD, (1ULL << 46) | (1ULL << 55));
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==,
                    (1ULL << 46) | (1ULL << 55));
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    qtest_writeq(qts, LOCAL + NODE_WORD, (1ULL << 48) | (1ULL << 53));
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==,
                    (1ULL << 48) | (1ULL << 53));
    qtest_writeq(qts, LOCAL + NODE_WORD, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, notified + 4);
    g_assert_cmpuint(log_count("unsupported"), ==, 0);

    for (unsigned i = 0; i < ARRAY_SIZE(refused); i++) {
        g_assert_cmpuint(probe(qts, true, LOCAL + NODE_WORD, 8,
                               1ULL << refused[i]), ==, TX_ERROR);
        /* A NASID in the same write is not applied either. */
        g_assert_cmpuint(probe(qts, true, LOCAL + NODE_WORD, 8,
                               NASID(2) | (1ULL << refused[i])), ==, TX_ERROR);
        g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 0);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                        CHIP_WORD_VALUE);
        lines += 2;
        g_assert_cmpuint(log_count("unsupported write at 0x10060f00"), ==,
                         lines);
    }
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, notified + 4);

    /* Every writable bit at once. */
    qtest_writeq(qts, LOCAL + NODE_WORD, NODE_WORD_WRITABLE);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==,
                    NODE_WORD_WRITABLE);
    qtest_quit(qts);
}

static void test_node_word_width_and_reset(void)
{
    QTestState *qts = start("");

    qtest_writeq(qts, LOCAL + NODE_WORD, NASID(2));
    g_assert_cmpuint(probe(qts, true, LOCAL + NODE_WORD, 4, NASID(2) >> 32), ==,
                     TX_ERROR);
    g_assert_cmpuint(probe(qts, false, LOCAL + NODE_WORD, 4, 0), ==, TX_ERROR);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, NASID(2));
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NODE_WORD), ==, 0);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + CHIP_WORD), ==,
                    CHIP_WORD_VALUE);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_OF(2, 40) + CHIP_WORD), ==, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 0);
    qtest_quit(qts);
}

static void check_slice_presence(const char *args, unsigned cpus,
                                 uint64_t expected)
{
    QTestState *qts = start_smp(args, cpus);

    g_assert_cmpuint(probe(qts, false, LOCAL + SLICE_PRESENT, 8, 0), ==,
                     TX_OK);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SLICE_PRESENT), ==, expected);
    assert_write_refused(qts, LOCAL + SLICE_PRESENT);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SLICE_PRESENT), ==, expected);
    qtest_quit(qts);
}

static void test_slice_presence(void)
{
    check_slice_presence("slice-cpus=0-", 1, 1);
    check_slice_presence("slice-cpus=-0", 1, 2);
    check_slice_presence("slice-cpus=01", 2, 3);
    check_slice_presence("slice-cpus=--", 1, 0);
    /* Processors that are not linked are not present. */
    check_slice_presence("", 2, 0);
}

/* No row is a decode error and a bad width a bus error; each logs once. */
static void test_refusals(void)
{
    static const uint64_t unlisted[] = {
        0x8, CHIP_WORD + 0x10, SLICE_PRESENT + 8, ADDRESS_MODE_WORD + 8,
        PROCESSOR_TYPE_WORD + 8, NODE_WORD + 8, 0xffffff00,
    };
    QTestState *qts = start("");
    unsigned lines = 0;

    for (unsigned i = 0; i < ARRAY_SIZE(unlisted); i++) {
        g_assert_cmpuint(probe(qts, false, LOCAL + unlisted[i], 8, 0), ==,
                         TX_DECODE_ERROR);
        g_assert_cmpuint(probe(qts, true, GLOBAL + unlisted[i], 8, 1), ==,
                         TX_DECODE_ERROR);
        lines += 2;
        g_assert_cmpuint(log_count("register not modelled"), ==, lines);
    }
    g_assert_cmpuint(log_count("sgi-shub2: unsupported read at 0x8 size 8 "
                               "value 0x0: register not modelled"), ==, 1);
    g_assert_cmpuint(log_count("sgi-shub2: unsupported write at 0x8 size 8 "
                               "value 0x1: register not modelled"), ==, 1);
    lines = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
        for (unsigned size = 1; size < 8; size *= 2) {
            g_assert_cmpuint(probe(qts, false, LOCAL + rows[i], size, 0), ==,
                             TX_ERROR);
            g_assert_cmpuint(probe(qts, true, GLOBAL + rows[i], size, 0), ==,
                             TX_ERROR);
            lines += 2;
            g_assert_cmpuint(log_count("register is 64 bits wide"), ==, lines);
        }
    }
    g_assert_cmpuint(log_count("size 4 value 0x0: register is 64 bits wide"),
                     ==, 10);
    qtest_quit(qts);
}

/* Both windows answer every row at the same offset. */
static void test_rows_in_both_windows(void)
{
    QTestState *qts = start_smp("address-mode=3,slice-cpus=01", 2);
    const uint64_t expected[] = { CHIP_WORD_VALUE, 3, 3, 0, 0 };

    for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
        g_assert_cmpuint(probe(qts, false, GLOBAL + rows[i], 8, 0), ==, TX_OK);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + rows[i]), ==, expected[i]);
        g_assert_cmphex(qtest_readq(qts, LOCAL + rows[i]), ==, expected[i]);
    }
    assert_write_refused(qts, GLOBAL + ADDRESS_MODE_WORD);
    g_assert_cmpuint(probe(qts, true, GLOBAL + NODE_WORD, 8, 1ULL << 54), ==,
                     TX_ERROR);
    qtest_quit(qts);
}

/*
 * A machine the device refuses to realize exits with its message. One that
 * starts never exits, so a missing refusal is killed and fails the check.
 */
static void check_start_fails(const char *args, const char *message)
{
    g_autofree char *machine = g_strdup_printf("x-shub2-test,%s", args);
    const char *argv[] = {
        qtest_qemu_binary(NULL), "-M", machine, "-display", "none", "-S",
        "-accel", "qtest", "-qtest", "null",
        "-run-with", "exit-with-parent=on", NULL
    };
    g_autofree char *error_output = NULL;
    GPid pid;
    int err_fd, status = 0;
    bool exited = false;
    GIOChannel *err;

    g_assert_true(g_spawn_async_with_pipes(NULL, (char **)argv, NULL,
                                           G_SPAWN_DO_NOT_REAP_CHILD, NULL,
                                           NULL, &pid, NULL, NULL, &err_fd,
                                           NULL));
    for (unsigned i = 0; i < 200 && !exited; i++) {
        exited = waitpid(pid, &status, WNOHANG) == pid;
        if (!exited) {
            g_usleep(100000);
        }
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    err = g_io_channel_unix_new(err_fd);
    g_io_channel_set_close_on_unref(err, true);
    g_io_channel_read_to_end(err, &error_output, NULL, NULL);
    g_io_channel_unref(err);
    g_assert_true(exited);
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output, message));
    g_spawn_close_pid(pid);
}

static void test_realize_refusals(void)
{
    check_start_fails("address-mode=5", "address-mode 5 is above 4");
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-shub2-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-shub2/address-mode", test_address_mode);
    qtest_add_func("/sgi-shub2/chip-word", test_chip_word);
    qtest_add_func("/sgi-shub2/processor-type", test_processor_type);
    qtest_add_func("/sgi-shub2/node-word/moves-the-global-window",
                   test_nasid_moves_the_global_window);
    qtest_add_func("/sgi-shub2/node-word/writable-bits",
                   test_node_word_writable_bits);
    qtest_add_func("/sgi-shub2/node-word/width-and-reset",
                   test_node_word_width_and_reset);
    qtest_add_func("/sgi-shub2/slice-presence", test_slice_presence);
    qtest_add_func("/sgi-shub2/refusals", test_refusals);
    qtest_add_func("/sgi-shub2/rows-in-both-windows",
                   test_rows_in_both_windows);
    qtest_add_func("/sgi-shub2/realize-refusals", test_realize_refusals);
    ret = g_test_run();
    for (unsigned i = 0; i < unimp_serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
