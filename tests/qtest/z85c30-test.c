/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Z85C30 serial controllers on a stand-in PROM. Block 1 channel B
 * is the console; block 0 is the first chip.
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
#define CHANNEL_B   0
#define CHANNEL_A   1

/* RR0 and RR1 bits. */
#define RR0_RX      0x01
#define RR0_TX_EMPTY 0x04
#define RR1_OVERRUN 0x20

static char *tmpdir;

/* Slots in order: B control, B data, A control, A data; byte lane 3. */
static uint64_t ctrl(int block, int channel)
{
    return HPC1 + 0xd00 + 0x10 * block + 3 + 8 * channel;
}

static uint64_t data(int block, int channel)
{
    return ctrl(block, channel) + 4;
}

static QTestState *start(const char *extra, int *sock)
{
    static const uint32_t spin[] = { 0x1000ffff, 0x00000000 };
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = g_build_filename(tmpdir, "spin.bin", NULL);
    g_autofree char *args = NULL;

    for (size_t i = 0; i < ARRAY_SIZE(spin); i++) {
        stl_be_p(image + 4 * i, spin[i]);
    }
    g_assert_true(g_file_set_contents(prom, (char *)image, PROM_SIZE, NULL));
    args = g_strdup_printf("-M indigo -bios %s %s", prom, extra);
    return sock ? qtest_init_with_serial(args, sock) : qtest_init(args);
}

/* Register n through the pointer: write the number, then the value. */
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

/* The PROM's bring-up: 8 bits each way, transmitter and receiver on. */
static void open_channel(QTestState *qts, int block, int channel)
{
    put(qts, block, channel, 4, 0x44);
    put(qts, block, channel, 3, 0xc1);
    put(qts, block, channel, 5, 0x68);
}

/* Local loopback: transmitted characters go to the receiver. */
static void open_loopback(QTestState *qts, int block, int channel)
{
    open_channel(qts, block, channel);
    put(qts, block, channel, 14, 0x10);
}

static bool serial_line(QTestState *qts)
{
    return qtest_readb(qts, INT2_STATUS) & SERIAL_BIT;
}

static void set_timeout(int sock, int ms)
{
    struct timeval t = { .tv_sec = ms / 1000, .tv_usec = ms % 1000 * 1000 };

    g_assert_cmpint(setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t)),
                    ==, 0);
}

static void test_pointer(void)
{
    QTestState *qts = start("-S", NULL);

    put(qts, 1, CHANNEL_B, 12, 0x0a);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 12), ==, 0x0a);
    /* The pointer cleared after the read, so this is RR0 again. */
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)), ==, RR0_TX_EMPTY);
    /* WR5 takes its value, then the next write is a pointer once more. */
    put(qts, 1, CHANNEL_B, 5, 0x68);
    qtest_writeb(qts, ctrl(1, CHANNEL_B), 13);
    qtest_writeb(qts, ctrl(1, CHANNEL_B), 0x77);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 13), ==, 0x77);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 12), ==, 0x0a);
    /* Four registers, two channels, two chips: no register is shared. */
    put(qts, 0, CHANNEL_A, 12, 0x33);
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 12), ==, 0);
    g_assert_cmphex(get(qts, 0, CHANNEL_B, 12), ==, 0);
    /* Only the byte lane at offset 3 of a slot is a register. */
    qtest_writeb(qts, ctrl(0, CHANNEL_A) - 3, 12);
    qtest_writeb(qts, ctrl(0, CHANNEL_A) - 3, 0x44);
    g_assert_cmphex(get(qts, 0, CHANNEL_A, 12), ==, 0x33);
    g_assert_cmphex(qtest_readb(qts, ctrl(0, CHANNEL_A) - 1), ==, 0);
    qtest_quit(qts);
}

/* Time constant 10 is 9600 baud on the 3.672 MHz generator, x16 clock. */
static void test_time_constant(void)
{
    QTestState *qts = start("-S", NULL);
    const int baud = 9600;
    const int tc = (3672000 + 16 * baud) / (32 * baud) - 2;

    g_assert_cmpint(tc, ==, 10);
    put(qts, 1, CHANNEL_B, 12, tc & 0xff);
    put(qts, 1, CHANNEL_B, 13, tc >> 8);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 12), ==, 10);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 13), ==, 0);
    qtest_quit(qts);
}

/* The PROM's early console: pointer 8, then the character, both to control. */
static void test_control_transmit(void)
{
    int sock;
    QTestState *qts = start("-S", &sock);
    uint8_t byte;

    set_timeout(sock, SGI_WAIT_S * 1000);
    put(qts, 1, CHANNEL_B, 5, 0x68);
    qtest_writeb(qts, ctrl(1, CHANNEL_B), 8);
    qtest_writeb(qts, ctrl(1, CHANNEL_B), 'Q');
    g_assert_cmpint(read(sock, &byte, 1), ==, 1);
    g_assert_cmphex(byte, ==, 'Q');
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_TX_EMPTY, ==,
                    RR0_TX_EMPTY);
    close(sock);
    qtest_quit(qts);
}

/* With the transmitter off the character waits in the buffer. */
static void test_transmit_held(void)
{
    int sock;
    QTestState *qts = start("-S", &sock);
    uint8_t byte;

    set_timeout(sock, 200);
    qtest_writeb(qts, data(1, CHANNEL_B), 'H');
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_TX_EMPTY, ==,
                    0);
    g_assert_cmpint(read(sock, &byte, 1), <, 0);
    set_timeout(sock, SGI_WAIT_S * 1000);
    put(qts, 1, CHANNEL_B, 5, 0x68);
    g_assert_cmpint(read(sock, &byte, 1), ==, 1);
    g_assert_cmphex(byte, ==, 'H');
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_TX_EMPTY, ==,
                    RR0_TX_EMPTY);
    close(sock);
    qtest_quit(qts);
}

static void test_extended_read(void)
{
    QTestState *qts = start("-S", NULL);

    /* Plain part: RR5 is an image of RR1 (all sent), not WR5. */
    put(qts, 0, CHANNEL_A, 5, 0x6a);
    g_assert_cmphex(get(qts, 0, CHANNEL_A, 5), ==, 0x01);
    /* The PROM: WR15 0x81, WR7' 0x40, then RR5 reads WR5 back. */
    put(qts, 0, CHANNEL_A, 15, 0x81);
    put(qts, 0, CHANNEL_A, 7, 0x40);
    g_assert_cmphex(get(qts, 0, CHANNEL_A, 5), ==, 0x6a);
    g_assert_cmphex(get(qts, 0, CHANNEL_A, 15), ==, 0x80);
    /* The lamp helper's read-modify-write leaves the transmitter on. */
    put(qts, 0, CHANNEL_A, 5, get(qts, 0, CHANNEL_A, 5) & ~0x02);
    g_assert_cmphex(get(qts, 0, CHANNEL_A, 5), ==, 0x68);
    /* IRIX's probe: WR15 1, WR7' 0x60, RR14 reads 0x60. */
    put(qts, 1, CHANNEL_B, 15, 0x01);
    put(qts, 1, CHANNEL_B, 7, 0x60);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 14), ==, 0x60);
    /* Without WR7' a write to register 7 is the sync character. */
    put(qts, 0, CHANNEL_B, 7, 0x60);
    g_assert_cmphex(get(qts, 0, CHANNEL_B, 14), ==, 0);
    qtest_quit(qts);
}

/* Three characters wait in the receiver; a fourth overruns it. */
static void test_fifo(void)
{
    QTestState *qts = start("-S", NULL);

    open_loopback(qts, 1, CHANNEL_B);
    for (int i = 1; i <= 3; i++) {
        qtest_writeb(qts, data(1, CHANNEL_B), i);
    }
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_RX, ==, RR0_RX);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 1) & RR1_OVERRUN, ==, 0);
    for (int i = 1; i <= 3; i++) {
        g_assert_cmphex(qtest_readb(qts, data(1, CHANNEL_B)), ==, i);
    }
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_RX, ==, 0);

    for (int i = 1; i <= 4; i++) {
        qtest_writeb(qts, data(1, CHANNEL_B), i);
    }
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 1) & RR1_OVERRUN, ==, RR1_OVERRUN);
    for (int i = 1; i <= 3; i++) {
        g_assert_cmphex(qtest_readb(qts, data(1, CHANNEL_B)), ==, i);
    }
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_RX, ==, 0);
    /* The overrun stays until the error reset command. */
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 1) & RR1_OVERRUN, ==, RR1_OVERRUN);
    qtest_writeb(qts, ctrl(1, CHANNEL_B), 0x30);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 1) & RR1_OVERRUN, ==, 0);
    qtest_quit(qts);
}

/* A burst from the host is held back, not dropped, while the FIFO is full. */
static void test_receive(void)
{
    int sock;
    QTestState *qts = start("-S", &sock);
    const char text[] = "abcde";
    SgiWait w;

    open_channel(qts, 1, CHANNEL_B);
    g_assert_cmpint(write(sock, text, 5), ==, 5);
    for (int i = 0; i < 5; i++) {
        sgi_wait_start(&w, "receive %d", i);
        while (!(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_RX)) {
            sgi_wait_pause(&w, 1000);
        }
        g_assert_cmphex(qtest_readb(qts, data(1, CHANNEL_B)), ==, text[i]);
    }
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 1) & RR1_OVERRUN, ==, 0);
    close(sock);
    qtest_quit(qts);
}

/* A receiver that is off takes nothing; the host's bytes wait outside. */
static void test_receive_off(void)
{
    int sock;
    QTestState *qts = start("-S", &sock);
    const uint8_t sent = 'z';
    SgiWait w;

    g_assert_cmpint(write(sock, &sent, 1), ==, 1);
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_RX, ==, 0);
    open_channel(qts, 1, CHANNEL_B);
    sgi_wait_start(&w, "held byte");
    while (!(qtest_readb(qts, ctrl(1, CHANNEL_B)) & RR0_RX)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(qtest_readb(qts, data(1, CHANNEL_B)), ==, sent);
    close(sock);
    qtest_quit(qts);
}

static void test_interrupt(void)
{
    QTestState *qts = start("-S", NULL);

    open_loopback(qts, 1, CHANNEL_B);
    put(qts, 1, CHANNEL_B, 1, 0x10);
    qtest_writeb(qts, data(1, CHANNEL_B), 'k');
    /* RR3 shows the pending receive but the master enable is clear. */
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 3), ==, 0x04);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 3), ==, 0);
    g_assert_false(serial_line(qts));
    put(qts, 1, CHANNEL_A, 9, 0x08);
    g_assert_true(serial_line(qts));
    put(qts, 1, CHANNEL_B, 9, 0x00);
    g_assert_false(serial_line(qts));
    put(qts, 1, CHANNEL_B, 9, 0x08);
    g_assert_true(serial_line(qts));
    g_assert_cmphex(qtest_readb(qts, data(1, CHANNEL_B)), ==, 'k');
    g_assert_false(serial_line(qts));

    /* Transmit: pending once the buffer empties, until the reset command. */
    put(qts, 1, CHANNEL_B, 1, 0x02);
    qtest_writeb(qts, data(1, CHANNEL_B), 'x');
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 3), ==, 0x02);
    g_assert_true(serial_line(qts));
    qtest_writeb(qts, ctrl(1, CHANNEL_B), 0x28);
    g_assert_false(serial_line(qts));

    /* Either chip raises the one INT2 line; A's RR3 bits are 3 to 5. */
    qtest_readb(qts, data(1, CHANNEL_B));
    open_loopback(qts, 0, CHANNEL_A);
    put(qts, 0, CHANNEL_A, 1, 0x10);
    put(qts, 0, CHANNEL_A, 9, 0x08);
    qtest_writeb(qts, data(0, CHANNEL_A), 'a');
    g_assert_true(serial_line(qts));
    g_assert_cmphex(get(qts, 0, CHANNEL_A, 3), ==, 0x20);
    qtest_quit(qts);
}

/* IRIX resets the chip and enables interrupts in one write, 0xc8. */
static void test_reset(void)
{
    QTestState *qts = start("-S", NULL);

    put(qts, 1, CHANNEL_B, 12, 5);
    put(qts, 1, CHANNEL_A, 12, 6);
    put(qts, 1, CHANNEL_B, 9, 0x40);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 12), ==, 0);
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 12), ==, 6);
    put(qts, 1, CHANNEL_B, 9, 0x80);
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 12), ==, 0);

    put(qts, 1, CHANNEL_B, 12, 5);
    put(qts, 1, CHANNEL_A, 12, 7);
    put(qts, 1, CHANNEL_B, 9, 0xc8);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 12), ==, 0);
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 12), ==, 0);
    open_loopback(qts, 1, CHANNEL_B);
    put(qts, 1, CHANNEL_B, 1, 0x10);
    qtest_writeb(qts, data(1, CHANNEL_B), 'r');
    g_assert_true(serial_line(qts));

    /* WR15 reads 0xf8 after any reset: RR15 has no bits 0 and 2. */
    g_assert_cmphex(get(qts, 1, CHANNEL_A, 15), ==, 0xf8);
    put(qts, 1, CHANNEL_B, 15, 0x00);
    put(qts, 1, CHANNEL_B, 9, 0x40);
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 15), ==, 0xf8);

    /* A machine reset clears registers, FIFO and line. */
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(get(qts, 1, CHANNEL_B, 12), ==, 0);
    g_assert_cmphex(qtest_readb(qts, ctrl(1, CHANNEL_B)), ==, RR0_TX_EMPTY);
    g_assert_false(serial_line(qts));
    qtest_quit(qts);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "z85c30.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("", NULL);
    QTestState *to = start("-incoming defer", NULL);

    open_loopback(from, 1, CHANNEL_B);
    put(from, 1, CHANNEL_B, 12, 0x5a);
    put(from, 1, CHANNEL_B, 1, 0x10);
    put(from, 1, CHANNEL_B, 9, 0x08);
    qtest_writeb(from, data(1, CHANNEL_B), 'k');
    qtest_writeb(from, data(1, CHANNEL_B), 'l');
    /* A pointer left pending crosses too. */
    qtest_writeb(from, ctrl(1, CHANNEL_B), 12);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    g_assert_cmphex(qtest_readb(to, ctrl(1, CHANNEL_B)), ==, 0x5a);
    g_assert_true(serial_line(to));
    g_assert_cmphex(qtest_readb(to, data(1, CHANNEL_B)), ==, 'k');
    g_assert_cmphex(qtest_readb(to, data(1, CHANNEL_B)), ==, 'l');
    g_assert_false(serial_line(to));
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = { "spin.bin", "z85c30.sock" };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("z85c30-XXXXXX", NULL);
    qtest_add_func("/z85c30/pointer", test_pointer);
    qtest_add_func("/z85c30/time-constant", test_time_constant);
    qtest_add_func("/z85c30/control-transmit", test_control_transmit);
    qtest_add_func("/z85c30/transmit-held", test_transmit_held);
    qtest_add_func("/z85c30/extended-read", test_extended_read);
    qtest_add_func("/z85c30/fifo", test_fifo);
    qtest_add_func("/z85c30/receive", test_receive);
    qtest_add_func("/z85c30/receive-off", test_receive_off);
    qtest_add_func("/z85c30/interrupt", test_interrupt);
    qtest_add_func("/z85c30/reset", test_reset);
    qtest_add_func("/z85c30/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
