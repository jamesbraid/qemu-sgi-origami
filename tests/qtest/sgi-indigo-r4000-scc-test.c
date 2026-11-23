/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Z85C30 serial controllers on a stand-in PROM: serial lines,
 * the INT2 interrupt and the third controller's absence (chip: z85c30-test).
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-wait.h"

#define HPC1        UINT64_C(0x1fb80000)
#define INT2_STATUS (HPC1 + 0x1c3)
#define SERIAL_BIT  0x20
#define PROM_SIZE   524288
#define BLOCKS      2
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

/* -serial 1 is channel A of the console's chip, and nothing else. */
static void test_second_serial(void)
{
    g_autofree char *path = g_build_filename(tmpdir, "serial2.txt", NULL);
    g_autofree char *extra = g_strdup_printf("-S -serial file:%s", path);
    QTestState *qts;
    int sock;
    SgiWait w;
    g_autofree char *text = NULL;

    qts = start(extra, &sock);
    open_channel(qts, 0, CHANNEL_A);
    qtest_writeb(qts, data(0, CHANNEL_A), '!');
    open_channel(qts, 1, CHANNEL_A);
    qtest_writeb(qts, data(1, CHANNEL_A), 'W');
    sgi_wait_start(&w, "second serial line");
    while (!g_file_get_contents(path, &text, NULL, NULL) || !*text) {
        g_clear_pointer(&text, g_free);
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmpstr(text, ==, "W");
    close(sock);
    qtest_quit(qts);
}

/* The third controller is not fitted: its block answers as the HPC1 does. */
static void test_third_controller(void)
{
    QTestState *qts = start("-S", NULL);
    const uint64_t third = HPC1 + 0xd23;

    qtest_writeb(qts, third, 0x0c);
    qtest_writeb(qts, third, 0x5a);
    g_assert_cmphex(qtest_readb(qts, third), ==, 0);
    g_assert_cmphex(qtest_readb(qts, third + 4), ==, 0);
    qtest_quit(qts);
}

/*
 * Local loopback gives every channel a receive interrupt without a chardev.
 * The chips' lines are ORed into INT2 local 0 bit 5.
 */
static void loop_byte(QTestState *qts, int block, int channel)
{
    put(qts, block, channel, 1, 0x10);
    put(qts, block, channel, 9, 0x08);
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
    /* The line holds while either of two chips still asks. */
    loop_byte(qts, 0, 0);
    loop_byte(qts, 1, CHANNEL_A);
    qtest_readb(qts, data(0, 0));
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==,
                    SERIAL_BIT);
    qtest_readb(qts, data(1, CHANNEL_A));
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = { "spin.bin", "serial2.txt" };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-indigo-r4000-scc-XXXXXX", NULL);
    qtest_add_func("/sgi-indigo-r4000-scc/console-transmit", test_console_transmit);
    qtest_add_func("/sgi-indigo-r4000-scc/console-receive", test_console_receive);
    qtest_add_func("/sgi-indigo-r4000-scc/second-serial", test_second_serial);
    qtest_add_func("/sgi-indigo-r4000-scc/third-controller", test_third_controller);
    qtest_add_func("/sgi-indigo-r4000-scc/interrupt", test_interrupt);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
