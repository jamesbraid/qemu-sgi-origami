/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's three Z85C30 serial controllers on a stand-in PROM (the
 * stock one is not shipped): the console channel through the machine's
 * first serial line, the second port through its second, the register
 * offsets, the interrupt into INT2, a word access and migration.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "sgi-wait.h"

#define HPC1        UINT64_C(0x1fb80000)
#define INT2_STATUS (HPC1 + 0x1c3)
#define SERIAL_BIT  0x20
#define PROM_SIZE   524288
#define RAM_BASE    UINT64_C(0x08000000)
#define BLOCKS      3
#define CHANNEL_A   1

/* Registers of a block, one 32-bit slot each, byte lane +3. */
static uint64_t ctrl(int block, int channel)
{
    return HPC1 + 0xd00 + 0x10 * block + 3 + 8 * channel;
}

static uint64_t data(int block, int channel)
{
    return ctrl(block, channel) + 4;
}

static char *tmpdir;

static char *write_prom(const char *name, const uint32_t *code, size_t words)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(tmpdir, name, NULL);

    for (size_t i = 0; i < words; i++) {
        stl_be_p(image + 4 * i, code[i]);
    }
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

static QTestState *start(const char *extra, int *sock)
{
    static const uint32_t spin[] = { 0x1000ffff, 0x00000000 };
    g_autofree char *prom = write_prom("spin.bin", spin, ARRAY_SIZE(spin));
    g_autofree char *args = g_strdup_printf("-M indigo-r4000 -bios %s %s", prom,
                                            extra);

    return sock ? qtest_init_with_serial(args, sock) : qtest_init(args);
}

/* WR/RR access: the pointer write, then the register. */
static void put(QTestState *qts, int block, int channel, int reg, int value)
{
    qtest_writeb(qts, ctrl(block, channel), reg);
    qtest_writeb(qts, ctrl(block, channel), value);
}

static uint8_t get(QTestState *qts, int block, int channel, int reg)
{
    qtest_writeb(qts, ctrl(block, channel), reg);
    return qtest_readb(qts, ctrl(block, channel));
}

/* Asynchronous 8-bit transmit and receive enabled, as the PROM sets up. */
static void open_channel(QTestState *qts, int block, int channel)
{
    put(qts, block, channel, 3, 0xc1);
    put(qts, block, channel, 5, 0x68);
}

static void set_timeout(int sock, int ms)
{
    struct timeval t = { .tv_sec = ms / 1000, .tv_usec = ms % 1000 * 1000 };

    g_assert_cmpint(setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t)),
                    ==, 0);
}

/* The console is channel B of the second block. */
static void test_console_transmit(void)
{
    int sock;
    QTestState *qts = start("-S", &sock);
    uint8_t byte;

    set_timeout(sock, SGI_WAIT_S * 1000);
    /* Reset leaves the transmit buffer empty, which the PROM polls for. */
    g_assert_cmphex(qtest_readb(qts, ctrl(1, 0)) & 4, ==, 4);
    for (int block = 0; block < BLOCKS; block++) {
        for (int channel = 0; channel < 2; channel++) {
            if (block != 1 || channel != 0) {
                open_channel(qts, block, channel);
                qtest_writeb(qts, data(block, channel), '!');
            }
        }
    }
    open_channel(qts, 1, 0);
    qtest_writeb(qts, data(1, 0), 'Z');
    /* Only the console's byte reaches the line, and it comes first. */
    g_assert_cmpint(read(sock, &byte, 1), ==, 1);
    g_assert_cmphex(byte, ==, 'Z');
    set_timeout(sock, 200);
    g_assert_cmpint(read(sock, &byte, 1), <, 0);
    close(sock);
    qtest_quit(qts);
}

/* The second serial line is channel A of the console's block. */
static void test_second_port(void)
{
    g_autofree char *path = g_build_filename(tmpdir, "second.out", NULL);
    g_autofree char *extra = g_strdup_printf(
        "-S -chardev file,id=s1,path=%s -serial chardev:s1", path);
    g_autofree char *text = NULL;
    int sock;
    QTestState *qts = start(extra, &sock);

    for (int block = 0; block < BLOCKS; block++) {
        for (int channel = 0; channel < 2; channel++) {
            open_channel(qts, block, channel);
            qtest_writeb(qts, data(block, channel),
                         block == 1 && channel == CHANNEL_A ? 'Q' : '!');
        }
    }
    qtest_quit(qts);
    close(sock);
    /* The other five channels, console included, stay off this line. */
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "Q");
}

static void test_console_receive(void)
{
    int sock;
    QTestState *qts = start("-S", &sock);
    const uint8_t sent = 'x';
    SgiWait w;

    open_channel(qts, 1, 0);
    g_assert_cmphex(qtest_readb(qts, ctrl(1, 0)) & 1, ==, 0);
    g_assert_cmpint(write(sock, &sent, 1), ==, 1);
    sgi_wait_start(&w, "console receive");
    while (!(qtest_readb(qts, ctrl(1, 0)) & 1)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readb(qts, data(1, 0)), ==, sent);
    g_assert_cmphex(qtest_readb(qts, ctrl(1, 0)) & 1, ==, 0);
    close(sock);
    qtest_quit(qts);
}

/* Twelve control registers hold twelve different time constants. */
static void test_register_offsets(void)
{
    QTestState *qts = start("-S", NULL);

    for (int i = 0; i < BLOCKS * 2; i++) {
        put(qts, i / 2, i % 2, 12, 0x10 + i);
    }
    for (int i = 0; i < BLOCKS * 2; i++) {
        g_assert_cmphex(get(qts, i / 2, i % 2, 12), ==, 0x10 + i);
    }
    /* The byte lane is the slot's offset 3; the model ignores bits 1:0. */
    qtest_writeb(qts, ctrl(2, CHANNEL_A) - 3, 12);
    g_assert_cmphex(qtest_readb(qts, ctrl(2, CHANNEL_A)), ==, 0x15);
    qtest_quit(qts);
}

/*
 * Local loopback gives every channel a receive interrupt without a chardev.
 * The controllers' lines are ORed into INT2 local 0 bit 5. The model raises
 * it with WR9's master interrupt enable clear, as the page's approximation
 * says.
 */
static void loop_byte(QTestState *qts, int block, int channel)
{
    put(qts, block, channel, 1, 0x10);
    put(qts, block, channel, 14, 0x10);
    open_channel(qts, block, channel);
    qtest_writeb(qts, data(block, channel), 'k');
}

static void test_interrupt(void)
{
    QTestState *qts = start("-S", NULL);

    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    for (int i = 0; i < BLOCKS * 2; i++) {
        loop_byte(qts, i / 2, i % 2);
        g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==,
                        SERIAL_BIT);
        g_assert_cmphex(qtest_readb(qts, data(i / 2, i % 2)), ==, 'k');
        g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    }
    /* The line holds while either of two controllers still asks. */
    loop_byte(qts, 0, 0);
    loop_byte(qts, 2, CHANNEL_A);
    qtest_readb(qts, data(0, 0));
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==,
                    SERIAL_BIT);
    qtest_readb(qts, data(2, CHANNEL_A));
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    qtest_quit(qts);
}

/*
 * The processor's word read of a controller reaches it as four byte reads
 * (the page's approximation), so the pointer set for RR12 serves only the
 * first byte and the three after it read RR0.
 */
static void test_wide_access(void)
{
    const uint32_t code[] = {
        0x3c18bfa0,     /* lui   t8, 0xbfa0      the memory controller */
        0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
        0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
        0x3c08bfb8,     /* lui   t0, 0xbfb8      the first HPC1 */
        0x2409000c,     /* addiu t1, zero, 12    WR0: point to register 12 */
        0xa1090d13,     /* sb    t1, 0xd13(t0)   block 1 channel B control */
        0x240a005a,     /* addiu t2, zero, 0x5a */
        0xa10a0d13,     /* sb    t2, 0xd13(t0)   WR12 = 0x5a */
        0xa1090d13,     /* sb    t1, 0xd13(t0)   point to register 12 again */
        0x8d0b0d10,     /* lw    t3, 0xd10(t0)   one word read */
        0x3c0ca800,     /* lui   t4, 0xa800      kseg1 view of RAM_BASE */
        0xad8b0004,     /* sw    t3, 4(t4) */
        0x3c0d600d,     /* lui   t5, 0x600d */
        0x35adf00d,     /* ori   t5, t5, 0xf00d */
        0xad8d0000,     /* sw    t5, 0(t4)       done marker */
        0x1000ffff,     /* b     . */
        0x00000000,     /* nop */
    };
    g_autofree char *prom = write_prom("guest.bin", code, ARRAY_SIZE(code));
    QTestState *qts = qtest_initf("-M indigo-r4000 -bios %s -accel tcg", prom);
    SgiWait w;

    sgi_wait_start(&w, "guest marker");
    while (qtest_readl(qts, RAM_BASE) != 0x600df00d) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 4), ==, 0x5a040404);
    qtest_quit(qts);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "scc.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("", NULL);
    QTestState *to = start("-incoming defer", NULL);

    put(from, 2, CHANNEL_A, 12, 0x5a);
    loop_byte(from, 0, 0);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    g_assert_cmphex(get(to, 2, CHANNEL_A, 12), ==, 0x5a);
    /* The pending receive and the line it holds in INT2 came across. */
    g_assert_cmphex(qtest_readb(to, ctrl(0, 0)) & 1, ==, 1);
    g_assert_cmphex(qtest_readb(to, INT2_STATUS) & SERIAL_BIT, ==,
                    SERIAL_BIT);
    g_assert_cmphex(qtest_readb(to, data(0, 0)), ==, 'k');
    g_assert_cmphex(qtest_readb(to, INT2_STATUS) & SERIAL_BIT, ==, 0);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = { "spin.bin", "guest.bin", "scc.sock",
                                     "second.out" };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-indigo-r4000-scc-XXXXXX", NULL);
    qtest_add_func("/sgi-indigo-r4000-scc/console-transmit",
                   test_console_transmit);
    qtest_add_func("/sgi-indigo-r4000-scc/console-receive",
                   test_console_receive);
    qtest_add_func("/sgi-indigo-r4000-scc/second-port", test_second_port);
    qtest_add_func("/sgi-indigo-r4000-scc/register-offsets",
                   test_register_offsets);
    qtest_add_func("/sgi-indigo-r4000-scc/interrupt", test_interrupt);
    qtest_add_func("/sgi-indigo-r4000-scc/wide-access", test_wide_access);
    qtest_add_func("/sgi-indigo-r4000-scc/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
