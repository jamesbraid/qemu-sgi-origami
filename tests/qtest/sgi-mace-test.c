/* SPDX-License-Identifier: BSD-3-Clause */
/* Register tests for the standalone MACE 2.0 peripheral block. */

#include "qemu/osdep.h"
#include <sys/socket.h>
#include <sys/un.h>
#include "qemu/units.h"
#include "libqtest.h"
#include "memtx.h"
#include "hw/mips/sgi/mace-timer.h"
#include "sgi-migrate.h"
#include "sgi-wait.h"

#define MACE_BASE       0x1f000000ULL
#define MACE_RING_BASE  (MACE_BASE + 0x310000)
#define MACE_MISC       (MACE_BASE + 0x310008)
#define MACE_PCI_ERROR_ADDR (MACE_BASE + 0x080000)
#define MACE_PCI_ERROR_FLAGS (MACE_BASE + 0x080004)
#define MACE_PCI_CONTROL (MACE_BASE + 0x080008)
#define MACE_PCI_REVISION (MACE_BASE + 0x08000c)
#define MACE_PCI_CFGADDR (MACE_BASE + 0x080cf8)
#define MACE_PCI_CFGDATA (MACE_BASE + 0x080cfc)
#define MACE_PCI_IO_VIEW 0x18000000ULL
#define MACE_ISTAT      (MACE_BASE + 0x310010)
#define MACE_IMASK      (MACE_BASE + 0x310018)
#define MACE_UST        (MACE_BASE + 0x340000)
#define MACE_COMPARE0   (MACE_BASE + 0x340008)
#define MACE_COMPARE0_ALIAS (MACE_BASE + 0x350020)
#define MACE_TIMER0     (1ULL << 13)
#define MACE_RTC_INT    (1ULL << 8)
#define MACE_UART_A_INT (1ULL << 20)
#define MACE_UART_B_INT (1ULL << 26)
#define MACE_UART_A     (MACE_BASE + 0x390000)
#define MACE_UART_B     (MACE_BASE + 0x398000)
#define MACE_RTC        (MACE_BASE + 0x3a0000)

static QTestState *mace_start_extra(const char *extra)
{
    QTestState *s = qtest_initf("-M none -cpu R10000 "
                                "-device sgi-mace,id=mace %s", extra);

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
    return s;
}

static QTestState *mace_start(void)
{
    return mace_start_extra("");
}

static void test_compare_mask_and_ack(void)
{
    QTestState *s = mace_start();
    uint32_t now = qtest_readq(s, MACE_UST);

    qtest_writeq(s, MACE_IMASK, MACE_TIMER0);
    qtest_writeq(s, MACE_COMPARE0, (uint32_t)(now + 3));
    g_assert_false(qtest_get_irq(s, 5));

    qtest_clock_step(s, 2 * 960);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    qtest_clock_step(s, 960);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    g_assert_true(qtest_get_irq(s, 5));

    qtest_writeq(s, MACE_IMASK, 0);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    g_assert_false(qtest_get_irq(s, 5));
    qtest_writeq(s, MACE_IMASK, MACE_TIMER0);
    g_assert_true(qtest_get_irq(s, 5));

    qtest_writeq(s, MACE_COMPARE0_ALIAS, (uint32_t)(now + 100));
    g_assert_cmphex(qtest_readq(s, MACE_COMPARE0), ==, (uint32_t)(now + 100));
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    g_assert_false(qtest_get_irq(s, 5));
    qtest_clock_step(s, 10 * 960);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    qtest_quit(s);
}

static void test_late_compare_predicate(void)
{
    g_assert_false(sgi_mace_compare_reached(3, 2));
    g_assert_true(sgi_mace_compare_reached(3, 10));
    g_assert_false(sgi_mace_compare_reached(0x100000001ULL,
                                            0x100000000ULL));
    g_assert_true(sgi_mace_compare_reached(0x100000001ULL,
                                           0x100000005ULL));
    g_assert_false(sgi_mace_compare_reached(UINT64_MAX, UINT64_MAX));
    g_assert_cmpuint(sgi_mace_compare_due_tick(0xfffffffeULL, 1), ==,
                     0x100000001ULL);
    g_assert_cmpuint(sgi_mace_compare_due_tick(10, 100), ==, 100);
    g_assert_false(sgi_mace_compare_reached(
        sgi_mace_compare_due_tick(10, 100), 10));
    g_assert_cmpuint(sgi_mace_compare_due_tick(10, 10), ==, UINT64_MAX);
}

static void test_compare_overshoot(void)
{
    QTestState *s = mace_start();
    uint32_t now = qtest_readq(s, MACE_UST);

    qtest_writeq(s, MACE_IMASK, MACE_TIMER0);
    qtest_writeq(s, MACE_COMPARE0, (uint32_t)(now + 3));
    qtest_clock_step(s, 10 * 960);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    g_assert_true(qtest_get_irq(s, 5));
    qtest_quit(s);
}

static void test_compare_held_timer_service(void)
{
    QTestState *s = mace_start();
    uint32_t now = qtest_readq(s, MACE_UST);

    qtest_writeq(s, MACE_IMASK, MACE_TIMER0);
    qtest_clock_timers(s, false);
    qtest_writeq(s, MACE_COMPARE0, (uint32_t)(now + 3));
    qtest_clock_step(s, 10 * 960);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    g_assert_false(qtest_get_irq(s, 5));
    qtest_clock_timers(s, true);
    qtest_clock_step(s, 1);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_TIMER0);
    g_assert_true(qtest_get_irq(s, 5));
    qtest_quit(s);
}

static void test_external_reset_control(void)
{
    QTestState *s = mace_start();

    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE) & 1, ==, 1);
    qtest_writeq(s, MACE_RING_BASE, 0);
    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE) & 1, ==, 0);
    qtest_quit(s);
}

/* IRIX's driver reads bit 4 before it decodes keyboard replies. */
static void test_ring_base_id_bit(void)
{
    QTestState *s = mace_start();

    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE), ==, 0x11);
    qtest_writeq(s, MACE_RING_BASE, 0);
    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE), ==, 0x10);
    qtest_writeq(s, MACE_RING_BASE, 0x40007ffe);
    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE), ==, 0x40000010);
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE), ==, 0x11);
    qtest_quit(s);
}

static void test_rtc_direct_stride(void)
{
    QTestState *s = mace_start();

    qtest_writeb(s, MACE_RTC + 0x2000, 0x5a);
    qtest_writeb(s, MACE_RTC + 0x2107, 0x7c);
    g_assert_cmphex(qtest_readb(s, MACE_RTC + 0x2007), ==, 0x5a);
    g_assert_cmphex(qtest_readb(s, MACE_RTC + 0x2100), ==, 0x7c);
    qtest_quit(s);
}

static void test_uart_register_spacing(void)
{
    QTestState *s = mace_start();

    qtest_writeq(s, MACE_RING_BASE, 0);
    qtest_writeb(s, MACE_UART_A + 0x700, 0x5a);
    qtest_writeb(s, MACE_UART_B + 0x707, 0x7c);
    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x707), ==, 0x5a);
    g_assert_cmphex(qtest_readb(s, MACE_UART_B + 0x700), ==, 0x7c);
    qtest_quit(s);
}

static void test_uart_ti_differences(void)
{
    QTestState *s = mace_start();

    /* The model is QEMU's generic 16550A: reset gives MCR 0x08, scratch 0. */
    qtest_writeq(s, MACE_RING_BASE, 0);
    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x400), ==, 0x08);
    g_assert_cmphex(qtest_readb(s, MACE_UART_B + 0x400), ==, 0x08);
    qtest_writeb(s, MACE_UART_A + 0x700, 0x5a);
    qtest_writeb(s, MACE_UART_B + 0x700, 0x7c);
    qtest_writeq(s, MACE_RING_BASE, 1);
    qtest_writeq(s, MACE_RING_BASE, 0);
    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x700), ==, 0);
    g_assert_cmphex(qtest_readb(s, MACE_UART_B + 0x700), ==, 0);
    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x400), ==, 0x08);

    /* The interrupt output does not depend on MCR bit 3. */
    qtest_writeb(s, MACE_UART_A + 0x400, 0);
    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x400), ==, 0);
    qtest_writeq(s, MACE_IMASK, MACE_UART_A_INT);
    qtest_writeb(s, MACE_UART_A + 0x100, 0x02);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_true(qtest_get_irq(s, 4));
    qtest_quit(s);
}

static void test_uart_interrupt_routes(void)
{
    QTestState *s = mace_start();

    qtest_writeq(s, MACE_RING_BASE, 0);
    qtest_writeq(s, MACE_IMASK, MACE_UART_A_INT | MACE_UART_B_INT);
    qtest_writeb(s, MACE_UART_A + 0x100, 0x02);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_UART_B_INT);
    g_assert_true(qtest_get_irq(s, 4));

    qtest_writeb(s, MACE_UART_B + 0x100, 0x02);
    qtest_writeb(s, MACE_UART_A + 0x100, 0);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_UART_B_INT);
    g_assert_true(qtest_get_irq(s, 4));

    qtest_writeb(s, MACE_UART_B + 0x100, 0);
    g_assert_false(qtest_get_irq(s, 4));
    qtest_quit(s);
}

static void test_rtc_periodic_interrupt(void)
{
    QTestState *s = mace_start();

    qtest_writeq(s, MACE_IMASK, MACE_RTC_INT);
    qtest_writeb(s, MACE_RTC + 0x0a00, 0x26);
    qtest_writeb(s, MACE_RTC + 0x0b00, 0x46);
    qtest_clock_step(s, 1000000);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_RTC_INT);
    g_assert_true(qtest_get_irq(s, 5));

    /* The clock's flags survive a reset, so its line and status bit do. */
    qtest_system_reset(s);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_RTC_INT);
    g_assert_false(qtest_get_irq(s, 5));
    qtest_writeq(s, MACE_IMASK, MACE_RTC_INT);
    g_assert_true(qtest_get_irq(s, 5));

    g_assert_true(qtest_readb(s, MACE_RTC + 0x0c00) & 0x40);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_RTC_INT);
    g_assert_false(qtest_get_irq(s, 5));
    qtest_quit(s);
}

static void test_migrate_pending_compare(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("mace-migration-XXXXXX",
                                                &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = mace_start();
    to = mace_start_extra("-incoming defer");

    qtest_set_irq_in(from, "/machine/peripheral/mace",
                      "password-clear-input", 0, 1);
    qtest_writeq(from, MACE_RING_BASE, 0);
    qtest_writeb(from, MACE_RTC + 0x2000, 0x5a);
    qtest_writeb(from, MACE_UART_A + 0x700, 0x6b);
    qtest_writeq(from, MACE_IMASK, MACE_TIMER0 | MACE_UART_A_INT);
    qtest_writeb(from, MACE_UART_A + 0x100, 0x02);
    qtest_writeq(from, MACE_COMPARE0, 10);
    qtest_clock_step(from, 5 * 960);
    g_assert_false(qtest_readq(from, MACE_ISTAT) & MACE_TIMER0);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");

    g_assert_cmphex(qtest_readq(to, MACE_MISC), ==, 0x22);
    g_assert_cmphex(qtest_readq(to, MACE_RING_BASE), ==, 0x10);
    g_assert_cmphex(qtest_readb(to, MACE_RTC + 0x2007), ==, 0x5a);
    g_assert_cmphex(qtest_readb(to, MACE_UART_A + 0x707), ==, 0x6b);
    g_assert_cmphex(qtest_readq(to, MACE_UST), ==, 5);
    g_assert_true(qtest_readq(to, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_true(qtest_get_irq(to, 4));
    g_assert_false(qtest_get_irq(to, 5));
    qtest_clock_step(to, 5 * 960);
    g_assert_true(qtest_readq(to, MACE_ISTAT) & MACE_TIMER0);
    g_assert_true(qtest_get_irq(to, 5));

    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_rmdir(directory);
}

static void test_migrate_password_clear_input(void)
{
    for (unsigned initial = 0; initial < 2; initial++) {
        g_autofree char *directory = g_dir_make_tmp("mace-input-XXXXXX", NULL);
        g_autofree char *socket = g_build_filename(directory, "state.sock",
                                                   NULL);
        g_autofree char *uri = g_strdup_printf("unix:%s", socket);
        g_autofree char *source_options = g_strdup_printf(
            "-global sgi-mace.password-clear-input=%s", initial ? "on" : "off");
        g_autofree char *dest_options = g_strdup_printf(
            "%s -incoming defer", source_options);
        QTestState *from = mace_start_extra(source_options);
        QTestState *to = mace_start_extra(dest_options);
        unsigned level = !initial;

        qtest_set_irq_in(from, "/machine/peripheral/mace",
                          "password-clear-input", 0, level);
        /* Change flash, line drive and both LEDs from their reset values. */
        qtest_writeq(from, MACE_MISC, 0x15);
        g_assert_cmphex(qtest_readq(from, MACE_MISC), ==,
                         0x15 | (level << 1));
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        sgi_migrate_stopped(from, uri);
        sgi_wait_migration(to, "completed");
        g_assert_cmphex(qtest_readq(to, MACE_MISC), ==,
                         0x15 | (level << 1));
        qtest_system_reset(to);
        g_assert_cmphex(qtest_readq(to, MACE_MISC), ==,
                         0x20 | (level << 1));
        qtest_quit(to);
        qtest_quit(from);
        if (g_file_test(socket, G_FILE_TEST_EXISTS)) {
            g_assert_cmpint(g_unlink(socket), ==, 0);
        }
        g_assert_cmpint(g_rmdir(directory), ==, 0);
    }
}

static void test_reset_after_pending_sources(void)
{
    QTestState *s = mace_start();
    uint32_t now = qtest_readq(s, MACE_UST);

    qtest_writeq(s, MACE_RING_BASE, 0);
    qtest_writeq(s, MACE_IMASK, MACE_TIMER0 | MACE_UART_A_INT);
    qtest_writeb(s, MACE_UART_A + 0x100, 0x02);
    qtest_writeq(s, MACE_COMPARE0, (uint32_t)(now + 1));
    qtest_clock_step(s, 960);
    g_assert_true(qtest_get_irq(s, 4));
    g_assert_true(qtest_get_irq(s, 5));

    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE) & 1, ==, 1);
    g_assert_cmphex(qtest_readq(s, MACE_IMASK), ==, 0);
    /* The idle PS/2 transmitters keep their unmasked poll flags high. */
    g_assert_cmphex(qtest_readq(s, MACE_ISTAT), ==, 0x1400);
    g_assert_false(qtest_get_irq(s, 4));
    g_assert_false(qtest_get_irq(s, 5));
    qtest_quit(s);
}

static int mace_connect_socket(const char *path)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpuint(strlen(path), <, sizeof(addr.sun_path));
    g_strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof(addr)),
                    ==, 0);
    return fd;
}

static void test_uart_receive_backends(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("mace-uart-XXXXXX",
                                                &error);
    g_autofree char *path_a = NULL;
    g_autofree char *path_b = NULL;
    QTestState *s;
    int fd_a, fd_b;
    uint8_t byte_a = 'A', byte_b = 'B';
    uint8_t held_a = 'x', held_b = 'y';

    g_assert_no_error(error);
    path_a = g_build_filename(directory, "a.sock", NULL);
    path_b = g_build_filename(directory, "b.sock", NULL);
    s = qtest_initf("-M none -cpu R10000 "
        "-chardev socket,id=port-a,path=%s,server=on,wait=off "
        "-chardev socket,id=port-b,path=%s,server=on,wait=off "
        "-device sgi-mace,id=mace,chardev-a=port-a,chardev-b=port-b",
        path_a, path_b);
    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
    fd_a = mace_connect_socket(path_a);
    fd_b = mace_connect_socket(path_b);

    g_assert_cmphex(qtest_readq(s, MACE_RING_BASE) & 1, ==, 1);
    g_assert_cmpint(write(fd_a, &held_a, 1), ==, 1);
    g_assert_cmpint(write(fd_b, &held_b, 1), ==, 1);
    sgi_wait_socket_read(fd_a);
    sgi_wait_socket_read(fd_b);
    qtest_writeq(s, MACE_RING_BASE, 0);
    qtest_writeq(s, MACE_IMASK, MACE_UART_A_INT | MACE_UART_B_INT);
    qtest_writeb(s, MACE_UART_A + 0x100, 0x01);
    qtest_writeb(s, MACE_UART_B + 0x100, 0x01);
    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x500) & 1, ==, 0);
    g_assert_cmphex(qtest_readb(s, MACE_UART_B + 0x500) & 1, ==, 0);
    g_assert_cmphex(qtest_readq(s, MACE_ISTAT) &
                    (MACE_UART_A_INT | MACE_UART_B_INT), ==, 0);
    g_assert_false(qtest_get_irq(s, 4));

    g_assert_cmpint(write(fd_a, &byte_a, 1), ==, 1);
    g_assert_cmpint(write(fd_b, &byte_b, 1), ==, 1);
    sgi_wait_socket_read(fd_a);
    sgi_wait_socket_read(fd_b);

    g_assert_cmphex(qtest_readb(s, MACE_UART_A + 0x500) & 1, ==, 1);
    g_assert_cmphex(qtest_readb(s, MACE_UART_B + 0x500) & 1, ==, 1);
    g_assert_cmphex(qtest_readq(s, MACE_ISTAT) &
                    (MACE_UART_A_INT | MACE_UART_B_INT), ==,
                    MACE_UART_A_INT | MACE_UART_B_INT);
    g_assert_true(qtest_get_irq(s, 4));
    g_assert_cmphex(qtest_readb(s, MACE_UART_A), ==, byte_a);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_true(qtest_readq(s, MACE_ISTAT) & MACE_UART_B_INT);
    g_assert_true(qtest_get_irq(s, 4));
    g_assert_cmphex(qtest_readb(s, MACE_UART_B), ==, byte_b);
    g_assert_false(qtest_readq(s, MACE_ISTAT) & MACE_UART_B_INT);
    g_assert_false(qtest_get_irq(s, 4));

    close(fd_a);
    close(fd_b);
    qtest_quit(s);
    if (g_file_test(path_a, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(path_a), ==, 0);
    }
    if (g_file_test(path_b, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(path_b), ==, 0);
    }
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static QTestState *mace_start_uart_socket(const char *path,
                                          const char *extra)
{
    QTestState *s = qtest_initf("-M none -cpu R10000 "
        "-chardev socket,id=port-a,path=%s,server=on,wait=off "
        "-device sgi-mace,id=mace,chardev-a=port-a %s", path, extra);

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
    return s;
}

static void test_uart_receive_after_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("mace-uart-migrate-XXXXXX",
                                                &error);
    g_autofree char *source_path = NULL;
    g_autofree char *target_path = NULL;
    g_autofree char *migration_path = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;
    int source_fd, target_fd;
    uint8_t first = 'M', held = 'x', second = 'N';

    g_assert_no_error(error);
    source_path = g_build_filename(directory, "source.sock", NULL);
    target_path = g_build_filename(directory, "target.sock", NULL);
    migration_path = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", migration_path);
    from = mace_start_uart_socket(source_path, "");
    to = mace_start_uart_socket(target_path, "-incoming defer");
    source_fd = mace_connect_socket(source_path);
    target_fd = mace_connect_socket(target_path);

    qtest_writeq(from, MACE_RING_BASE, 0);
    qtest_writeq(from, MACE_IMASK, MACE_UART_A_INT);
    qtest_writeb(from, MACE_UART_A + 0x100, 0x01);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, MACE_RING_BASE) & 1, ==, 0);

    g_assert_cmpint(write(target_fd, &first, 1), ==, 1);
    sgi_wait_socket_read(target_fd);
    g_assert_cmphex(qtest_readb(to, MACE_UART_A + 0x500) & 1, ==, 1);
    g_assert_true(qtest_readq(to, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_true(qtest_get_irq(to, 4));
    g_assert_cmphex(qtest_readb(to, MACE_UART_A), ==, first);
    g_assert_false(qtest_get_irq(to, 4));

    qtest_writeq(to, MACE_RING_BASE, 1);
    g_assert_cmpint(write(target_fd, &held, 1), ==, 1);
    sgi_wait_socket_read(target_fd);
    qtest_writeq(to, MACE_RING_BASE, 0);
    qtest_writeb(to, MACE_UART_A + 0x100, 0x01);
    g_assert_cmphex(qtest_readb(to, MACE_UART_A + 0x500) & 1, ==, 0);
    g_assert_false(qtest_readq(to, MACE_ISTAT) & MACE_UART_A_INT);
    g_assert_false(qtest_get_irq(to, 4));

    g_assert_cmpint(write(target_fd, &second, 1), ==, 1);
    sgi_wait_socket_read(target_fd);
    g_assert_cmphex(qtest_readb(to, MACE_UART_A), ==, second);
    close(source_fd);
    close(target_fd);
    qtest_quit(to);
    qtest_quit(from);
    if (g_file_test(source_path, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(source_path), ==, 0);
    }
    if (g_file_test(target_path, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(target_path), ==, 0);
    }
    if (g_file_test(migration_path, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(migration_path), ==, 0);
    }
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static QTestState *mace_start_pci_card(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-device sgi-mace,id=mace "
        "-device lsi53c895a,bus=mace.0,addr=1");

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
    return s;
}

static void test_pci_host_reset(void)
{
    QTestState *s = mace_start();

    g_assert_cmphex(qtest_readl(s, MACE_PCI_REVISION), ==, 1);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0);
    g_assert_cmphex(qtest_readl(s, MACE_BASE + 0x080020), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(s, MACE_BASE + 0x080022), ==, 0xffff);
    g_assert_cmphex(qtest_readb(s, MACE_BASE + 0x080021), ==, 0xff);
    qtest_writeb(s, MACE_BASE + 0x080021, 0x12);
    g_assert_cmphex(qtest_readb(s, MACE_BASE + 0x080021), ==, 0xff);
    qtest_writel(s, MACE_PCI_CONTROL, 0xff000503);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0xff000503);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0);
    qtest_quit(s);
}

static void test_pci_config_lanes(void)
{
    QTestState *s = mace_start_pci_card();

    qtest_writel(s, MACE_PCI_CFGADDR, 1u << 11);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CFGDATA), ==, 0x00121000);
    g_assert_cmphex(qtest_readw(s, MACE_PCI_CFGDATA + 2), ==, 0x1000);
    g_assert_cmphex(qtest_readw(s, MACE_PCI_CFGDATA), ==, 0x0012);
    g_assert_cmphex(qtest_readb(s, MACE_PCI_CFGDATA + 2), ==, 0x10);
    g_assert_cmphex(qtest_readb(s, MACE_PCI_CFGDATA + 1), ==, 0x12);

    qtest_writel(s, MACE_PCI_CFGADDR, (1u << 11) | 0x0c);
    qtest_writeb(s, MACE_PCI_CFGDATA + 3, 0x20);
    g_assert_cmphex(qtest_readb(s, MACE_PCI_CFGDATA + 3), ==, 0x20);
    qtest_writel(s, MACE_PCI_CFGADDR, (1u << 11) | 0x04);
    qtest_writew(s, MACE_PCI_CFGDATA + 2, 0x0100);
    g_assert_cmphex(qtest_readw(s, MACE_PCI_CFGDATA + 2) & 0x0107, ==,
                    0x0100);
    qtest_quit(s);
}

static void test_pci_bar_decode_refused(void)
{
    QTestState *s = mace_start_pci_card();

    qtest_writel(s, MACE_PCI_CFGADDR, (1u << 11) | 0x04);
    g_assert_cmpuint(memtx_writew(s, MACE_PCI_CFGDATA + 2, 0x0003), ==,
                     MEMTX_ERROR);
    g_assert_cmphex(qtest_readw(s, MACE_PCI_CFGDATA + 2) & 3, ==, 0);
    g_assert_cmpuint(memtx_writeb(s, MACE_PCI_CFGDATA + 3, 0x04), ==,
                     MEMTX_ERROR);
    g_assert_cmphex(qtest_readw(s, MACE_PCI_CFGDATA + 2) & 7, ==, 0);

    qtest_writel(s, MACE_PCI_CFGADDR, (1u << 11) | 0x10);
    g_assert_cmpuint(memtx_writel(s, MACE_PCI_CFGDATA, 0x80000000), ==,
                     MEMTX_ERROR);
    qtest_quit(s);
}

static void test_pci_bridge_rom_refused(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-device sgi-mace,id=mace "
        "-device pci-bridge,bus=mace.0,addr=3,chassis_nr=1");

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    qtest_writel(s, MACE_PCI_CFGADDR, (3u << 11) | 0x38);
    g_assert_cmpuint(memtx_writel(s, MACE_PCI_CFGDATA, 0x80000000), ==,
                     MEMTX_ERROR);
    qtest_quit(s);
}

static void test_pci_unused_aic_regions(void)
{
    QTestState *s = qtest_init(MEMTX_TEST_DEVICE "-M none -cpu R10000 "
        "-device sgi-mace,id=mace -device aic7880,bus=mace.0,addr=1");
    static const uint32_t unused[] = { 0x18, 0x1c, 0x20, 0x24, 0x30 };

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    for (unsigned i = 0; i < ARRAY_SIZE(unused); i++) {
        qtest_writel(s, MACE_PCI_CFGADDR, (1u << 11) | unused[i]);
        g_assert_cmpuint(memtx_writel(s, MACE_PCI_CFGDATA, 0xffffffff), ==,
                         MEMTX_OK);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_CFGDATA), ==, 0);
        g_assert_cmpuint(memtx_writel(s, MACE_PCI_CFGDATA, 0x12345678), ==,
                         MEMTX_OK);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_CFGDATA), ==, 0);
    }
    qtest_quit(s);
}

/* Bits 1 and 2 are fixed status: set at reset, unchanged by any write. */
static void test_pci_error_flags_reset(void)
{
    QTestState *s = mace_start();

    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x6);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x6);
    /* Writing one sets only the interrupt test flag, bit 25. */
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0xffffffff);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x02000006);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x6);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0x02000000);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x6);
    qtest_quit(s);
}

static void test_pci_absent_device(void)
{
    QTestState *s = mace_start();
    uint32_t flags;

    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(s, MACE_PCI_CFGDATA);
    flags = qtest_readl(s, MACE_PCI_ERROR_FLAGS);
    g_assert_cmphex(flags & ((1u << 31) | (1u << 20) | (1u << 19)), ==,
                    (1u << 31) | (1u << 20) | (1u << 19));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    flags = qtest_readl(s, MACE_PCI_ERROR_FLAGS);
    /* The config-space bit is not clearable by a zero write. */
    g_assert_cmphex(flags & ((1u << 31) | (1u << 20) | (1u << 19)), ==,
                    1u << 20);
    qtest_quit(s);
}

static void test_pci_illegal_size(void)
{
    QTestState *s = mace_start_extra(MEMTX_TEST_DEVICE);

    g_assert_cmpuint(memtx_writew(s, MACE_PCI_CONTROL, 0), ==, MEMTX_ERROR);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 27));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_false(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 27));
    g_assert_cmpuint(memtx_load(s, MACE_PCI_CONTROL, &(uint64_t){0}, 8), ==,
                     MEMTX_ERROR);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 27));
    qtest_quit(s);
}

static void test_pci_control_bits(void)
{
    QTestState *s = mace_start_extra(MEMTX_TEST_DEVICE);

    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0);
    g_assert_false(qtest_get_irq(s, 7));
    g_assert_cmpuint(memtx_writel(s, MACE_PCI_CONTROL, 0xff000500), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0xff000500);
    g_assert_false(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 31));
    g_assert_false(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_CONTROL, 0);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0);
    g_assert_cmpuint(memtx_writel(s, MACE_PCI_CONTROL, 1u << 9), ==,
                     MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0);
    g_assert_cmpuint(memtx_writel(s, MACE_PCI_CONTROL, 0x8000), ==,
                     MEMTX_OK);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0x8000);
    g_assert_false(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_CONTROL, 1);
    qtest_set_irq_in(s, "/machine/peripheral/mace", "pci", 0, 1);
    g_assert_true(qtest_get_irq(s, 8));
    qtest_writel(s, MACE_PCI_CONTROL, 0x8001);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0x8001);
    g_assert_true(qtest_get_irq(s, 8));
    g_assert_cmpuint(memtx_writel(s, MACE_PCI_CONTROL, 0x9001), ==,
                     MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0x8001);
    g_assert_true(qtest_get_irq(s, 8));
    qtest_writel(s, MACE_PCI_CONTROL, 1);
    g_assert_true(qtest_get_irq(s, 8));
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0);
    qtest_quit(s);
}

static void test_pci_flush(void)
{
    QTestState *s = mace_start_pci_card();
    static const uint32_t payloads[] = { 0, 1, 0x89abcdef, UINT32_MAX };
    uint32_t flags, error_address, control = 0x80008001;

    qtest_writel(s, MACE_PCI_CONTROL, control);
    qtest_set_irq_in(s, "/machine/peripheral/mace", "pci", 0, 1);
    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(s, MACE_PCI_CFGDATA);
    flags = qtest_readl(s, MACE_PCI_ERROR_FLAGS);
    error_address = qtest_readl(s, MACE_PCI_ERROR_ADDR);
    qtest_writel(s, MACE_PCI_CFGADDR, 1u << 11);
    for (unsigned i = 0; i < ARRAY_SIZE(payloads); i++) {
        g_assert_cmpint(memtx_writel(s, MACE_PCI_REVISION, payloads[i]),
                        ==, MEMTX_OK);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_REVISION), ==, 1);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, control);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_CFGDATA), ==, 0x00121000);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, flags);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, error_address);
        g_assert_true(qtest_get_irq(s, 7));
        g_assert_true(qtest_get_irq(s, 8));
    }
    g_assert_cmpint(memtx_writeb(s, MACE_PCI_REVISION, 0xa5), ==, MEMTX_ERROR);
    g_assert_cmpint(memtx_writew(s, MACE_PCI_REVISION, 0xa5c3),
                    ==, MEMTX_ERROR);
    g_assert_cmpint(memtx_writeq(s, MACE_PCI_REVISION, UINT64_MAX),
                    ==, MEMTX_ERROR);
    g_assert_cmpint(memtx_writel(s, MACE_PCI_REVISION + 1, 0xa5c319e7),
                    ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_REVISION), ==, 1);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, control);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==,
                    flags | (1u << 27));
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, error_address);
    g_assert_true(qtest_get_irq(s, 7));
    g_assert_true(qtest_get_irq(s, 8));
    qtest_quit(s);
}

static void test_pci_control_master_abort(void)
{
    QTestState *s = mace_start();

    qtest_writel(s, MACE_PCI_CONTROL, 0xff000500);
    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(s, MACE_PCI_CFGDATA);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS) &
                    ((1u << 31) | (1u << 19)), ==,
                    (1u << 31) | (1u << 19));
    g_assert_true(qtest_get_irq(s, 7));

    qtest_writel(s, MACE_PCI_CONTROL, 0x7f000500);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0x7f000500);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 31));
    g_assert_false(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_false(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 31));
    qtest_quit(s);
}

static void test_pci_interrupt_inputs(void)
{
    QTestState *s = mace_start();
    const char *path = "/machine/peripheral/mace";

    qtest_set_irq_in(s, path, "pci", 0, 1);
    g_assert_false(qtest_get_irq(s, 8));
    qtest_writel(s, MACE_PCI_CONTROL, 1);
    g_assert_true(qtest_get_irq(s, 8));
    g_assert_false(qtest_get_irq(s, 9));
    qtest_set_irq_in(s, path, "pci", 1, 1);
    g_assert_false(qtest_get_irq(s, 9));
    qtest_writel(s, MACE_PCI_CONTROL, 3);
    g_assert_true(qtest_get_irq(s, 9));
    qtest_writel(s, MACE_PCI_CONTROL, 2);
    g_assert_false(qtest_get_irq(s, 8));
    g_assert_true(qtest_get_irq(s, 9));
    qtest_set_irq_in(s, path, "pci", 1, 0);
    g_assert_false(qtest_get_irq(s, 9));
    qtest_quit(s);
}

static void test_pci_expansion_interrupt_pins(void)
{
    for (unsigned pin = 1; pin <= 4; pin++) {
        QTestState *s = qtest_initf(
            "-M none -cpu R10000 "
            "-device sgi-mace,id=mace "
            "-device sgi-bridge-dma-test,id=card,bus=mace.0,addr=3,"
            "interrupt-pin=%u", pin);

        qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
        qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
        qtest_writel(s, MACE_PCI_CONTROL, 0xff);
        qtest_set_irq_in(s, "card", "test-irq", 0, 1);
        for (unsigned input = 0; input < 8; input++) {
            g_assert_cmpint(qtest_get_irq(s, 8 + input), ==,
                            input == (pin == 1 ? 2 : pin + 3));
        }
        qtest_set_irq_in(s, "card", "test-irq", 0, 0);
        qtest_quit(s);
    }
}

static uint32_t pio_card_get(QTestState *s, const char *property)
{
    g_autoptr(QDict) reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':'/machine/peripheral/card',"
        "'property':%s}}", property);

    g_assert_nonnull(qdict_get(reply, "return"));
    return qdict_get_int(reply, "return");
}

/* The test card's I/O BAR sits at PCI port 0x1000; it holds a0 a1 ... a7. */
static QTestState *mace_start_pio_io(const char *mace_options)
{
    QTestState *s = qtest_initf(MEMTX_TEST_DEVICE
        "-M none -cpu R10000 -accel qtest -S -nodefaults "
        "-device sgi-mace,id=mace,pio-byte-test=on%s "
        "-device sgi-mace-pio-test,id=card,bus=mace.0,addr=3",
        mace_options);

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 0, MACE_BASE);
    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 3, MACE_PCI_IO_VIEW);
    qtest_writel(s, MACE_PCI_CFGADDR, 3u << 11 | 0x14);
    g_assert_cmpint(memtx_writel(s, MACE_PCI_CFGDATA, 0x1000), ==, MEMTX_OK);
    qtest_writel(s, MACE_PCI_CFGADDR, 3u << 11 | 0x04);
    g_assert_cmpint(memtx_writel(s, MACE_PCI_CFGDATA, 1), ==, MEMTX_OK);
    return s;
}

static void test_pci_io_lanes(void)
{
    QTestState *s = mace_start_pio_io("");
    const uint64_t io = MACE_PCI_IO_VIEW + 0x1000;

    /* A byte at CPU address a reaches port a ^ 3, a halfword port a ^ 2. */
    for (unsigned lane = 0; lane < 4; lane++) {
        g_assert_cmphex(qtest_readb(s, io + lane), ==, 0xa0 + (lane ^ 3));
        g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==,
                         lane ^ 3);
        g_assert_cmpuint(pio_card_get(s, "test-pio-last-size"), ==, 1);
    }
    g_assert_cmphex(qtest_readw(s, io), ==, 0xa3a2);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 2);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-size"), ==, 2);
    g_assert_cmphex(qtest_readw(s, io + 2), ==, 0xa1a0);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 0);
    g_assert_cmphex(qtest_readl(s, io), ==, 0xa3a2a1a0);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-size"), ==, 4);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0xa7a6a5a4);

    qtest_writel(s, io + 4, 0x01020304);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 4);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0x01020304);
    qtest_writew(s, io + 4, 0x0506);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 6);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0x05060304);
    qtest_writeb(s, io + 4, 0x07);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 7);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0x07060304);
    qtest_quit(s);
}

/* A little-endian CPU gets straight lanes; qtest reads big-endian. */
static void test_pci_io_lanes_little_endian(void)
{
    QTestState *s = mace_start_pio_io(",cpu-big-endian=off");
    const uint64_t io = MACE_PCI_IO_VIEW + 0x1000;

    for (unsigned lane = 0; lane < 4; lane++) {
        g_assert_cmphex(qtest_readb(s, io + lane), ==, 0xa0 + lane);
        g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, lane);
        g_assert_cmpuint(pio_card_get(s, "test-pio-last-size"), ==, 1);
    }
    g_assert_cmphex(qtest_readw(s, io), ==, 0xa0a1);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 0);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-size"), ==, 2);
    g_assert_cmphex(qtest_readw(s, io + 2), ==, 0xa2a3);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 2);
    g_assert_cmphex(qtest_readl(s, io), ==, 0xa0a1a2a3);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-size"), ==, 4);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0xa4a5a6a7);

    qtest_writel(s, io + 4, 0x01020304);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 4);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0x01020304);
    qtest_writew(s, io + 4, 0x0506);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 4);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0x05060304);
    qtest_writeb(s, io + 4, 0x07);
    g_assert_cmpuint(pio_card_get(s, "test-pio-last-offset"), ==, 4);
    g_assert_cmphex(qtest_readl(s, io + 4), ==, 0x07060304);

    /* The port a byte reaches is the address, so the abort records it. */
    g_assert_cmphex(qtest_readb(s, MACE_PCI_IO_VIEW + 0x3000), ==, 0xff);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x3000);
    qtest_quit(s);
}

static void test_pci_io_unclaimed(void)
{
    QTestState *s = mace_start_pio_io("");
    const uint64_t view = MACE_PCI_IO_VIEW;
    uint64_t value;
    uint8_t byte;

    /* A port no BAR claims reads all ones and sets the master abort flag. */
    g_assert_cmphex(qtest_readl(s, view + 0x3000), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS) &
                    ((1u << 31) | (1u << 20) | (1u << 19)), ==,
                    (1u << 31) | (1u << 19));
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x3000);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_cmphex(qtest_readb(s, view + 0x3000), ==, 0xff);
    g_assert_cmphex(qtest_readw(s, view + 0x3000), ==, 0xffff);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x3003);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    qtest_writel(s, view + 0x3004, 0x12345678);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 31));
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x3004);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);

    /* The BAR answers only while the command register enables I/O. */
    g_assert_cmphex(qtest_readb(s, view + 0x1003), ==, 0xa0);
    qtest_writel(s, MACE_PCI_CFGADDR, 3u << 11 | 0x04);
    g_assert_cmpint(memtx_writel(s, MACE_PCI_CFGDATA, 0), ==, MEMTX_OK);
    g_assert_cmphex(qtest_readb(s, view + 0x1003), ==, 0xff);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 31));

    /* Past the 32 MiB window nothing answers; 8-byte accesses are refused. */
    g_assert_cmpint(memtx_readb(s, view + 32 * MiB, &byte), !=, MEMTX_OK);
    g_assert_cmpint(memtx_load(s, view + 0x1000, &value, 8), !=, MEMTX_OK);
    qtest_quit(s);
}

static void test_pci_state_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory = g_dir_make_tmp("mace-pci-migrate-XXXXXX",
                                                &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    const char *path = "/machine/peripheral/mace";
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = mace_start();
    to = mace_start_extra("-incoming defer");
    qtest_writel(from, MACE_PCI_CONTROL, 0xff008501);
    qtest_set_irq_in(from, path, "pci", 0, 1);
    qtest_writel(from, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(from, MACE_PCI_CFGDATA);
    g_assert_true(qtest_get_irq(from, 7));
    g_assert_true(qtest_get_irq(from, 8));

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readl(to, MACE_PCI_CONTROL), ==, 0xff008501);
    g_assert_cmphex(qtest_readl(to, MACE_PCI_ERROR_ADDR), ==, 5u << 11);
    g_assert_true(qtest_readl(to, MACE_PCI_ERROR_FLAGS) & (1u << 31));
    g_assert_true(qtest_get_irq(to, 7));
    g_assert_true(qtest_get_irq(to, 8));
    qtest_writel(to, MACE_PCI_ERROR_FLAGS, 0);
    qtest_set_irq_in(to, path, "pci", 0, 0);
    g_assert_false(qtest_get_irq(to, 7));
    g_assert_false(qtest_get_irq(to, 8));

    qtest_quit(to);
    qtest_quit(from);
    if (g_file_test(socket, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(g_unlink(socket), ==, 0);
    }
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

#define ISA_RING_BASE   (MACE_BASE + 0x310000)
#define ISA_MISC        (MACE_BASE + 0x310008)
#define ISA_ISTAT       (MACE_BASE + 0x310010)
#define ISA_DP_RAM      (MACE_BASE + 0x312000)
#define PAR_CONTEXT_A   (MACE_BASE + 0x314000)
#define PAR_CONTEXT_B   (MACE_BASE + 0x314008)
#define PAR_CONTROL     (MACE_BASE + 0x314010)
#define PAR_DIAG        (MACE_BASE + 0x314018)
#define PAR_REG(n)      (MACE_BASE + 0x380000 + (n) * 0x100)
#define PAR_DATA        PAR_REG(0)
#define PAR_DSR         PAR_REG(1)
#define PAR_DCR         PAR_REG(2)
#define PAR_EPP_DATA    PAR_REG(4)
#define PAR_FIFO        PAR_REG(0x80)
#define PAR_CNFGB       PAR_REG(0x81)
#define PAR_ECR         PAR_REG(0x82)
#define PAR_STATUS_BITS (0xfULL << 16)
/* The CPU's uncached window, for reads made the way a debugger makes them. */
#define KSEG1           0xffffffffa0000000ULL
#define PAR_LAST        (1ULL << 63)
#define RAM_FULL        0x40000000ULL

/* Migrate @from into @to, which waits with -incoming defer, and run it. */
static void migrate_machine(QTestState *from, QTestState *to)
{
    g_autofree char *directory = g_dir_make_tmp("mace-o2-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(directory, "s", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    unlink(socket);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

/* The o2 machine with its parallel port on a socket or on nothing. */
static QTestState *mace_start_parallel_full(int *fd, bool small,
                                            const char *extra)
{
    struct timeval limit = { .tv_sec = 30 };
    int pair[2], size = 1;
    QTestState *s;

    if (!fd) {
        s = qtest_initf("-m 64M -M o2,register-test-profile=on -nic none %s",
                        extra);
    } else {
        g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), ==, 0);
        /* QEMU must not hold our end, or closing it would go unseen. */
        g_assert_cmpint(fcntl(pair[0], F_SETFD, FD_CLOEXEC), ==, 0);
        if (small) {
            g_assert_cmpint(setsockopt(pair[1], SOL_SOCKET, SO_SNDBUF, &size,
                                       sizeof(size)), ==, 0);
        }
        s = qtest_initf("-m 64M -M o2,register-test-profile=on -nic none "
                        "-chardev socket,id=pp,fd=%d -parallel chardev:pp %s",
                        pair[1], extra);
        close(pair[1]);
        *fd = pair[0];
        /* A byte that never arrives fails the test instead of hanging it. */
        g_assert_cmpint(setsockopt(*fd, SOL_SOCKET, SO_RCVTIMEO, &limit,
                                   sizeof(limit)), ==, 0);
    }
    return s;
}

static QTestState *mace_start_parallel(int *fd)
{
    QTestState *s = mace_start_parallel_full(fd, false, "");

    qtest_writeq(s, ISA_RING_BASE, 0);
    return s;
}

static void expect_bytes(int fd, const char *want)
{
    char got[32] = {};
    size_t len = strlen(want), n = 0;

    while (n < len) {
        ssize_t r = read(fd, got + n, len - n);

        g_assert_cmpint(r, >, 0);
        n += r;
    }
    g_assert_cmpstr(got, ==, want);
}

static void test_parallel_strobe(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0xd8);
    g_assert_cmphex(qtest_readb(s, PAR_DCR), ==, 0xc0);
    qtest_writeb(s, PAR_DATA, 'A');
    qtest_writeb(s, PAR_DCR, 0x04);
    qtest_writeb(s, PAR_DCR, 0x05);
    qtest_writeb(s, PAR_DCR, 0x04);
    expect_bytes(fd, "A");
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);
    qtest_writeb(s, PAR_DATA, 'B');
    qtest_writeb(s, PAR_DCR, 0x15);
    expect_bytes(fd, "B");
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 1 << 16);
    qtest_writeq(s, ISA_ISTAT, 0);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);

    /* The external reset holds the Super I/O, and clears its registers. */
    qtest_writeq(s, ISA_RING_BASE, 1);
    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0);
    qtest_writeq(s, ISA_RING_BASE, 0);
    g_assert_cmphex(qtest_readb(s, PAR_DCR), ==, 0xc0);
    close(fd);
    qtest_quit(s);
}

/* Longer than the port takes over any transfer here. */
static void parallel_pass_time(QTestState *s)
{
    qtest_clock_step(s, 10 * 1000 * 1000);
}

/* Read output the port only sends as virtual time passes. */
static void parallel_drain(QTestState *s, int fd, void *got, size_t len)
{
    size_t n = 0;

    for (unsigned i = 0; n < len; i++) {
        ssize_t r = recv(fd, (char *)got + n, len - n, MSG_DONTWAIT);

        g_assert_cmpuint(i, <, 100000);
        if (r > 0) {
            n += r;
            continue;
        }
        parallel_pass_time(s);
        g_usleep(100);
    }
}

static void audio_codec_write(QTestState *s, unsigned reg, uint16_t value)
{
    qtest_writeq(s, MACE_BASE + 0x300008, reg << 17 | value);
    qtest_clock_step(s, 80000);
}

/* A debugger read of an audio register does not run the codec. */
static void test_audio_timestamp_debug_read(void)
{
    QTestState *s = mace_start_parallel_full(NULL, false, "");
    uint64_t pair = MACE_BASE + 0x340028;
    uint64_t before, seen;
    g_autofree char *reply = NULL, *control = NULL;
    const char *value;

    qtest_clock_step(s, 100);
    qtest_writeq(s, MACE_BASE + 0x300000, 0);
    qtest_clock_step(s, 400000);
    audio_codec_write(s, 28, 0x4400);
    qtest_clock_step(s, 474000000);
    audio_codec_write(s, 26, 0x555);
    audio_codec_write(s, 27, 0x303);
    qtest_writeq(s, MACE_BASE + 0x300040, 0);   /* output 1 out of reset */
    qtest_clock_step(s, 1000000);
    before = qtest_readq(s, pair);
    g_assert_cmpuint(before >> 32, >, 0);
    /* Short of the idle tick, so only an access catches the codec up. */
    qtest_clock_step(s, 10000000);
    control = qtest_hmp(s, "xp /1gx 0x%" PRIx64,
                        (uint64_t)(MACE_BASE + 0x300000));
    g_assert_nonnull(strstr(control, ": 0x"));
    reply = qtest_hmp(s, "xp /1gx 0x%" PRIx64, pair);
    value = strstr(reply, ": 0x");
    g_assert_nonnull(value);
    seen = g_ascii_strtoull(value + 2, NULL, 16);
    g_assert_cmphex(seen, ==, before);
    g_assert_cmpuint(qtest_readq(s, pair) >> 32, >, before >> 32);
    qtest_quit(s);
}

/* A debugger's reads leave the done bits unseen and the FIFO as it was. */
static void test_parallel_debug_read(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);
    g_autofree char *status = NULL;
    g_autofree char *fifo = NULL;
    g_autofree char *physical = NULL;

    qtest_memwrite(s, RAM_FULL + 0x1000, "hello", 5);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 4ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    expect_bytes(fd, "hello");
    status = qtest_hmp(s, "x /1gx 0x%" PRIx64, (uint64_t)(KSEG1 + ISA_ISTAT));
    g_assert_nonnull(strstr(status, ": 0x"));
    /* Unmasking the other context drops a bit a driver's read returned. */
    qtest_writeq(s, MACE_IMASK, 1 << 18);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1 << 17), ==, 1 << 17);

    qtest_writeb(s, PAR_ECR, 0xd4);
    qtest_writeb(s, PAR_FIFO, 'Z');
    fifo = qtest_hmp(s, "x /1bx 0x%" PRIx64, (uint64_t)(KSEG1 + PAR_FIFO));
    g_assert_nonnull(strstr(fifo, ": 0x00"));
    physical = qtest_hmp(s, "xp /1bx 0x%" PRIx64, (uint64_t)PAR_FIFO);
    g_assert_nonnull(strstr(physical, ": 0x00"));
    g_assert_cmphex(qtest_readb(s, PAR_FIFO), ==, 'Z');
    close(fd);
    qtest_quit(s);
}

/* A byte written over a full output is lost, and says so. */
static void test_parallel_overrun(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-par-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", log);
    g_autofree char *text = NULL;
    int fd;
    QTestState *s = mace_start_parallel_full(&fd, true, extra);

    qtest_writeq(s, ISA_RING_BASE, 0);
    qtest_writeb(s, PAR_ECR, 0x54);
    /* Nothing reads the socket, so it fills and then the output does. */
    for (unsigned i = 0; !(qtest_readb(s, PAR_ECR) & 0x02); i++) {
        g_assert_cmpuint(i, <, 100000);
        qtest_writeb(s, PAR_FIFO, 'x');
    }
    qtest_writeb(s, PAR_FIFO, 'Q');
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "output full, 0x51 dropped"));
    close(fd);
    qtest_quit(s);
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_parallel_dma_output(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    qtest_memwrite(s, RAM_FULL + 0x1000, "hello", 5);
    qtest_memwrite(s, RAM_FULL + 0x2000, "world", 5);
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x4);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A, PAR_LAST | 0xfffULL << 32 | 0xfedcba98);
    g_assert_cmphex(qtest_readq(s, PAR_CONTEXT_A), ==,
                    PAR_LAST | 0xfffULL << 32 | 0xfedcba98);
    qtest_writeq(s, PAR_CONTEXT_A, 4ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTEXT_B,
                 PAR_LAST | 4ULL << 32 | (RAM_FULL + 0x2000));
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x18);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    expect_bytes(fd, "helloworld");
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0x7 << 16);
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x2);
    g_assert_cmphex(qtest_readb(s, PAR_ECR) & 0x04, ==, 0x04);
    /* Clearing bit 16 with nothing armed also drops the done bits just read. */
    qtest_writeq(s, ISA_ISTAT, 0);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);
    qtest_writeq(s, PAR_CONTROL, 0x4);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);

    /* An address that reaches nothing sets the DMA error bit. */
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeq(s, PAR_CONTEXT_A, PAR_LAST | 4ULL << 32 | 0x10000000);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1ULL << 19), ==, 1 << 19);
    close(fd);
    qtest_quit(s);
}

/* IRIX gives a buffer below 256 MiB by its processor address. */
static void test_parallel_dma_low_memory(void)
{
    int fd;
    char got[6] = {};
    QTestState *s = mace_start_parallel_full(&fd, false,
        "-M bank-profile=8x128m-synthetic,crime-profile=legacy-software -m 1G");

    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(s, 0x14000208 + 8 * bank, 0x100 | (bank << 2));
    }
    qtest_writeq(s, ISA_RING_BASE, 0);
    qtest_memwrite(s, RAM_FULL + 0x1000, "hello", 5);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A, PAR_LAST | 4ULL << 32 | 0x1000);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0x3 << 16);
    expect_bytes(fd, "hello");

    /* Input reaches the same memory. */
    qtest_writeq(s, PAR_CONTROL, 0x4);
    qtest_writeb(s, PAR_DCR, 0x24);
    qtest_writeq(s, PAR_CONTROL, 0x1);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A, PAR_LAST | 4ULL << 32 | 0x3000);
    qtest_writeq(s, PAR_CONTROL, 0x3);
    qtest_writeb(s, PAR_ECR, 0x68);
    g_assert_cmpint(write(fd, "world", 5), ==, 5);
    for (unsigned i = 0; i < 5000; i++) {
        if (qtest_readq(s, ISA_ISTAT) & (1 << 17)) {
            break;
        }
        qtest_clock_step(s, 1000 * 1000);
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (0xe << 16), ==, 0x2 << 16);
    qtest_memread(s, RAM_FULL + 0x3000, got, 5);
    g_assert_cmpstr(got, ==, "world");
    close(fd);
    qtest_quit(s);
}

/* CRIME names the parallel port for a context in unmatched RAM. */
static void test_parallel_dma_unmatched(void)
{
    int fd;
    QTestState *s = mace_start_parallel_full(&fd, false,
        "-M bank-profile=8x128m-synthetic -m 1G");

    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(s, 0x14000208 + 8 * bank, 0x100);
    }
    qtest_writeq(s, ISA_RING_BASE, 0);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 4ULL << 32 | (RAM_FULL + 0x08001000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1ULL << 19), ==, 1 << 19);
    g_assert_cmphex(qtest_readq(s, 0x14000250), ==, 0x02000096);
    g_assert_cmphex(qtest_readq(s, 0x14000258) & ~0x7ULL, ==, 0x08001000);
    g_assert_true(qtest_readq(s, 0x14000010) & (1ULL << 21));

    /* Input writes memory: the same port reports a write. */
    qtest_writeq(s, PAR_CONTROL, 0x4);
    qtest_writeq(s, 0x14000250, 0);
    qtest_writeb(s, PAR_DCR, 0x24);
    qtest_writeq(s, PAR_CONTROL, 0x1);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 3ULL << 32 | (RAM_FULL + 0x08002000));
    qtest_writeq(s, PAR_CONTROL, 0x3);
    qtest_writeb(s, PAR_ECR, 0x68);
    g_assert_cmpint(write(fd, "abcd", 4), ==, 4);
    for (unsigned i = 0; i < 5000; i++) {
        if (qtest_readq(s, 0x14000250)) {
            break;
        }
        qtest_clock_step(s, 1000 * 1000);
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readq(s, 0x14000250), ==, 0x04000096);
    g_assert_cmphex(qtest_readq(s, 0x14000258) & ~0x7ULL, ==, 0x08002000);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1ULL << 19), ==, 1 << 19);
    close(fd);
    qtest_quit(s);
}

static void test_parallel_dma_input(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);
    char got[25] = {};

    qtest_writeb(s, PAR_DCR, 0x24);
    qtest_writeq(s, PAR_CONTROL, 0x1);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 23ULL << 32 | (RAM_FULL + 0x3000));
    qtest_writeq(s, PAR_CONTROL, 0x3);
    qtest_writeb(s, PAR_ECR, 0x68);
    /* More than the FIFO holds, so the chardev has to be taken in turns. */
    g_assert_cmpint(write(fd, "abcdefghijklmnopqrstuvwx", 24), ==, 24);
    for (unsigned i = 0; i < 5000; i++) {
        if (qtest_readq(s, ISA_ISTAT) & (1 << 17)) {
            break;
        }
        qtest_clock_step(s, 1000 * 1000);
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0x3 << 16);
    qtest_memread(s, RAM_FULL + 0x3000, got, 24);
    g_assert_cmpstr(got, ==, "abcdefghijklmnopqrstuvwx");

    /* A context rewritten part way starts again from its first byte. */
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 23ULL << 32 | (RAM_FULL + 0x4000));
    qtest_writeb(s, PAR_ECR, 0x68);
    g_assert_cmpint(write(fd, "0123456789", 10), ==, 10);
    for (unsigned i = 0; i < 5000; i++) {
        if ((qtest_readq(s, PAR_DIAG) & 0x3ffc) == 14 << 2) {
            break;
        }
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readq(s, PAR_DIAG) & 0x3ffc, ==, 14 << 2);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 3ULL << 32 | (RAM_FULL + 0x4000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    parallel_pass_time(s);
    expect_bytes(fd, "0123");
    close(fd);
    qtest_quit(s);
}

#define DMA_BYTES 8192

/* Start two 4 KiB output contexts of a known pattern. */
static void start_long_output(QTestState *s, uint8_t *data)
{
    for (unsigned i = 0; i < DMA_BYTES; i++) {
        data[i] = i * 7 + i / 256;
    }
    qtest_memwrite(s, RAM_FULL + 0x1000, data, DMA_BYTES);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A, 4095ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTEXT_B,
                 PAR_LAST | 4095ULL << 32 | (RAM_FULL + 0x2000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
}

static void read_bytes(int fd, uint8_t *got, size_t len)
{
    for (size_t n = 0; n < len;) {
        ssize_t r = read(fd, got + n, len - n);

        g_assert_cmpint(r, >, 0);
        n += r;
    }
}

static void wait_dma_done(QTestState *s)
{
    for (unsigned i = 0; i < 5000; i++) {
        if ((qtest_readq(s, ISA_ISTAT) & (3 << 17)) == 3 << 17) {
            return;
        }
        parallel_pass_time(s);
        g_usleep(1000);
    }
    g_assert_not_reached();
}

static uint64_t parallel_status(QTestState *s)
{
    return qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS;
}

/* The part's shortest cycles per byte: compatibility FIFO and ECP forward. */
#define PAR_FIFO_BYTE_NS 1550
#define PAR_ECP_BYTE_NS  765
#define PAR_PACE_BYTES   64

/* IRIX's order: arm A, unmask it, arm B, unmask both. */
static void parallel_arm_pair(QTestState *s, uint8_t ecr)
{
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, ecr);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeq(s, PAR_CONTEXT_A,
                 (PAR_PACE_BYTES - 1ULL) << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, MACE_IMASK, 1 << 17);
    qtest_writeq(s, PAR_CONTEXT_B, PAR_LAST |
                 (PAR_PACE_BYTES - 1ULL) << 32 | (RAM_FULL + 0x2000));
    qtest_writeq(s, MACE_IMASK, 3 << 17);
}

/* Each context takes the port's time, one after the other. */
static void test_parallel_pace(void)
{
    static const struct {
        uint8_t ecr;
        unsigned ns;
    } mode[] = { { 0x48, PAR_FIFO_BYTE_NS }, { 0x68, PAR_ECP_BYTE_NS } };

    for (unsigned i = 0; i < ARRAY_SIZE(mode); i++) {
        int64_t context_ns = PAR_PACE_BYTES * mode[i].ns;
        char got[PAR_PACE_BYTES];
        int fd;
        QTestState *s = mace_start_parallel(&fd);

        parallel_arm_pair(s, mode[i].ecr);
        g_assert_cmphex(parallel_status(s), ==, 0);
        qtest_clock_step(s, context_ns - 1);
        g_assert_cmphex(parallel_status(s), ==, 0);
        g_assert_cmpint(recv(fd, got, 1, MSG_DONTWAIT), ==, -1);
        qtest_clock_step(s, 1);
        g_assert_cmphex(parallel_status(s), ==, 1 << 17);
        read_bytes(fd, (uint8_t *)got, sizeof(got));
        qtest_clock_step(s, context_ns - 1);
        g_assert_cmphex(parallel_status(s), ==, 1 << 17);
        qtest_clock_step(s, 1);
        g_assert_cmphex(parallel_status(s), ==, 7 << 16);
        read_bytes(fd, (uint8_t *)got, sizeof(got));
        close(fd);
        qtest_quit(s);
    }
}

/* A context disabled part way takes its whole time again. */
static void test_parallel_pace_restart(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);
    int64_t context_ns = PAR_PACE_BYTES * PAR_ECP_BYTE_NS;

    parallel_arm_pair(s, 0x68);
    qtest_clock_step(s, context_ns / 2);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_clock_step(s, context_ns);
    g_assert_cmphex(parallel_status(s), ==, 0);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_clock_step(s, context_ns - 1);
    g_assert_cmphex(parallel_status(s), ==, 0);
    qtest_clock_step(s, 1);
    g_assert_cmphex(parallel_status(s), ==, 1 << 17);
    close(fd);
    qtest_quit(s);
}

/* The destination finishes a context when the source would have. */
static void test_parallel_pace_migration(void)
{
    int from_fd, to_fd;
    QTestState *from = mace_start_parallel(&from_fd);
    QTestState *to = mace_start_parallel_full(&to_fd, false,
                                              "-incoming defer");
    int64_t context_ns = PAR_PACE_BYTES * PAR_ECP_BYTE_NS;

    parallel_arm_pair(from, 0x68);
    qtest_clock_step(from, context_ns / 2);
    /* The qtest clock does not travel with the machine. */
    qtest_clock_step(to, context_ns / 2);
    migrate_machine(from, to);
    qtest_clock_step(to, context_ns / 2 - 1);
    g_assert_cmphex(parallel_status(to), ==, 0);
    qtest_clock_step(to, 1);
    g_assert_cmphex(parallel_status(to), ==, 1 << 17);
    close(from_fd);
    close(to_fd);
    qtest_quit(to);
    qtest_quit(from);
}

/* A backend nobody reads holds the transfer, not the emulator. */
static void test_parallel_backpressure(void)
{
    int fd;
    QTestState *s = mace_start_parallel_full(&fd, true, "");
    g_autofree uint8_t *data = g_malloc(DMA_BYTES);
    g_autofree uint8_t *got = g_malloc(DMA_BYTES);

    qtest_writeq(s, ISA_RING_BASE, 0);
    start_long_output(s, data);
    /* Far past the port's own time, the backend still holds it back. */
    qtest_clock_step(s, 1000 * 1000 * 1000);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (3 << 17), !=, 3 << 17);
    g_assert_cmphex(qtest_readq(s, PAR_DIAG) & 2, ==, 2);
    parallel_drain(s, fd, got, DMA_BYTES);
    wait_dma_done(s);
    g_assert_cmpmem(got, DMA_BYTES, data, DMA_BYTES);
    close(fd);
    qtest_quit(s);
}

/* Run context A, which leaves B to run next, without reading the status. */
static void parallel_complete_a(QTestState *s, uint64_t flags)
{
    qtest_memwrite(s, RAM_FULL + 0x1000, "hello", 5);
    qtest_memwrite(s, RAM_FULL + 0x2000, "world", 5);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x68);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeq(s, PAR_CONTEXT_A, flags | 4ULL << 32 | (RAM_FULL + 0x1000));
    parallel_pass_time(s);
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x2);
}

static void parallel_load_b(QTestState *s, uint64_t flags)
{
    qtest_writeq(s, PAR_CONTEXT_B, flags | 4ULL << 32 | (RAM_FULL + 0x2000));
    parallel_pass_time(s);
}

/* A completion no status read has returned is never dropped. */
static void test_parallel_done_unread(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    parallel_complete_a(s, 0);
    parallel_load_b(s, PAR_LAST);
    qtest_writeq(s, MACE_IMASK, 1 << 18);
    qtest_writeq(s, ISA_ISTAT, 0);
    g_assert_cmphex(parallel_status(s), ==, 3 << 17);
    close(fd);
    qtest_quit(s);
}

/*
 * A handled bit goes when IRIX unmasks only the other context, before a
 * refill: left in a saved status, it would free the new buffer unsent.
 */
static void test_parallel_done_handled(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    qtest_writeq(s, MACE_IMASK, 3 << 17);
    parallel_complete_a(s, 0);
    g_assert_cmphex(parallel_status(s), ==, 1 << 17);
    qtest_writeq(s, ISA_ISTAT, 0);
    qtest_writeq(s, MACE_IMASK, 0);
    g_assert_cmphex(parallel_status(s), ==, 1 << 17);
    qtest_writeq(s, MACE_IMASK, 1 << 18);
    g_assert_cmphex(parallel_status(s), ==, 0);
    parallel_load_b(s, 0);
    g_assert_cmphex(parallel_status(s), ==, 1 << 18);
    close(fd);
    qtest_quit(s);
}

/*
 * An interrupt before IRIX's thread copies the status must show it again;
 * one after the thread has cleared bit 16 must show nothing.
 */
static void test_parallel_done_job_end(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    qtest_writeq(s, MACE_IMASK, 7 << 16);
    parallel_complete_a(s, 0);
    parallel_load_b(s, PAR_LAST);
    g_assert_cmphex(parallel_status(s), ==, 7 << 16);
    qtest_writeq(s, MACE_IMASK, 0);
    g_assert_cmphex(parallel_status(s), ==, 7 << 16);
    qtest_writeq(s, ISA_ISTAT, 0);
    g_assert_cmphex(parallel_status(s), ==, 0);
    close(fd);
    qtest_quit(s);
}

/* The first job's late clear of bit 16 leaves an armed second job alone. */
static void test_parallel_done_next_job(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    parallel_complete_a(s, PAR_LAST);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_load_b(s, 0);
    g_assert_cmphex(parallel_status(s), ==, 7 << 16);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeq(s, PAR_CONTEXT_A, 4ULL << 32 | (RAM_FULL + 0x1000));
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x10);
    qtest_writeq(s, ISA_ISTAT, 0);
    g_assert_cmphex(parallel_status(s), ==, 1 << 18);
    close(fd);
    qtest_quit(s);
}

static void test_parallel_done_reset(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    parallel_complete_a(s, 0);
    parallel_load_b(s, 0);
    g_assert_cmphex(parallel_status(s), ==, 3 << 17);
    qtest_writeq(s, PAR_CONTROL, 0x4);
    g_assert_cmphex(parallel_status(s), ==, 0);
    close(fd);
    qtest_quit(s);
}

static void test_parallel_done_migration(void)
{
    int from_fd, to_fd;
    QTestState *from = mace_start_parallel(&from_fd);
    QTestState *to = mace_start_parallel_full(&to_fd, false,
                                              "-incoming defer");

    parallel_complete_a(from, 0);
    g_assert_cmphex(parallel_status(from), ==, 1 << 17);
    migrate_machine(from, to);
    qtest_writeq(to, MACE_IMASK, 1 << 18);
    g_assert_cmphex(parallel_status(to), ==, 0);
    close(from_fd);
    close(to_fd);
    qtest_quit(to);
    qtest_quit(from);
}

/* After an odd number of contexts IRIX fills B first, and expects it first. */
static void test_parallel_context_order(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    parallel_complete_a(s, 0);
    expect_bytes(fd, "hello");
    qtest_writeq(s, PAR_CONTROL, 0);
    parallel_load_b(s, 0);
    qtest_writeq(s, PAR_CONTEXT_A, 4ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    parallel_pass_time(s);
    expect_bytes(fd, "worldhello");
    close(fd);
    qtest_quit(s);
}

/* Programmed output fills the FIFO, which then reads full. */
static void test_parallel_fifo_backpressure(void)
{
    int fd;
    QTestState *s = mace_start_parallel_full(&fd, true, "");
    g_autofree uint8_t *got = NULL;
    unsigned n;

    qtest_writeq(s, ISA_RING_BASE, 0);
    qtest_writeb(s, PAR_ECR, 0x54);
    for (n = 0; n < 100000 && !(qtest_readb(s, PAR_ECR) & 2); n++) {
        qtest_writeb(s, PAR_FIFO, n);
    }
    g_assert_cmphex(qtest_readb(s, PAR_ECR) & 3, ==, 2);
    got = g_malloc(n);
    read_bytes(fd, got, n);
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(got[i], ==, (uint8_t)i);
    }
    close(fd);
    qtest_quit(s);
}

/* Once the other end has gone, the port has no printer attached. */
static void test_parallel_disconnect(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);
    unsigned i;

    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0xd8);
    close(fd);
    for (i = 0; i < 5000 && qtest_readb(s, PAR_DSR) != 0x78; i++) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0x78);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 4ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x12);
    qtest_quit(s);
}

static void test_parallel_system_reset(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    qtest_writeb(s, PAR_DCR, 0x24);
    qtest_writeb(s, PAR_ECR, 0xc0);
    qtest_writeb(s, PAR_FIFO, 1);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeq(s, PAR_CONTEXT_A, PAR_LAST | 4ULL << 32 | RAM_FULL);
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x4);
    g_assert_cmphex(qtest_readq(s, PAR_CONTEXT_A), ==, 0);
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0);
    qtest_writeq(s, ISA_RING_BASE, 0);
    g_assert_cmphex(qtest_readb(s, PAR_DCR), ==, 0xc0);
    g_assert_cmphex(qtest_readb(s, PAR_ECR), ==, 0x01);
    close(fd);
    qtest_quit(s);
}

static void test_parallel_migration(void)
{
    int from_fd, to_fd;
    QTestState *from = mace_start_parallel(&from_fd);
    QTestState *to = mace_start_parallel_full(&to_fd, false,
                                              "-incoming defer");

    qtest_writeb(from, PAR_DCR, 0x0c);
    qtest_writeb(from, PAR_ECR, 0xc0);
    qtest_writeb(from, PAR_FIFO, 0x5a);
    qtest_writeq(from, PAR_CONTROL, 0);
    qtest_writeq(from, PAR_CONTEXT_B, PAR_LAST | 9ULL << 32 | RAM_FULL);
    migrate_machine(from, to);
    g_assert_cmphex(qtest_readq(to, PAR_CONTEXT_B), ==,
                    PAR_LAST | 9ULL << 32 | RAM_FULL);
    g_assert_cmphex(qtest_readq(to, PAR_CONTROL), ==, 0x8);
    g_assert_cmphex(qtest_readb(to, PAR_DCR), ==, 0x0c);
    g_assert_cmphex(qtest_readb(to, PAR_FIFO), ==, 0x5a);
    close(from_fd);
    close(to_fd);
    qtest_quit(to);
    qtest_quit(from);
}

/* A held transfer resumes on the destination with no register access. */
static void test_parallel_migration_in_flight(void)
{
    int from_fd, to_fd;
    QTestState *from = mace_start_parallel_full(&from_fd, true, "");
    QTestState *to = mace_start_parallel_full(&to_fd, false,
                                              "-incoming defer");
    g_autofree uint8_t *data = g_malloc(DMA_BYTES);
    g_autofree uint8_t *got = g_malloc(DMA_BYTES);
    size_t sent = 0;
    ssize_t r;

    qtest_writeq(from, ISA_RING_BASE, 0);
    start_long_output(from, data);
    parallel_pass_time(from);
    migrate_machine(from, to);
    while ((r = recv(from_fd, got + sent, DMA_BYTES - sent,
                     MSG_DONTWAIT)) > 0) {
        sent += r;
    }
    g_assert_cmpuint(sent, <, DMA_BYTES);
    parallel_drain(to, to_fd, got + sent, DMA_BYTES - sent);
    g_assert_cmpmem(got, DMA_BYTES, data, DMA_BYTES);
    wait_dma_done(to);
    close(from_fd);
    close(to_fd);
    qtest_quit(to);
    qtest_quit(from);
}

static void run_state(QTestState *s, const char *command)
{
    qtest_qmp_assert_success(s, "{'execute':%s}", command);
}

/* Input waits for a stopped machine, which may already have saved its RAM. */
static void test_parallel_stopped(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);
    char got[9] = {};

    qtest_writeb(s, PAR_DCR, 0x24);
    qtest_writeq(s, PAR_CONTROL, 0x1);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 7ULL << 32 | (RAM_FULL + 0x3000));
    qtest_writeq(s, PAR_CONTROL, 0x3);
    qtest_writeb(s, PAR_ECR, 0x68);
    run_state(s, "stop");
    g_assert_cmpint(write(fd, "abcdefgh", 8), ==, 8);
    g_usleep(200 * 1000);
    qtest_memread(s, RAM_FULL + 0x3000, got, 8);
    g_assert_cmpstr(got, ==, "");
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1 << 17), ==, 0);
    run_state(s, "cont");
    for (unsigned i = 0; i < 5000; i++) {
        if (qtest_readq(s, ISA_ISTAT) & (1 << 17)) {
            break;
        }
        qtest_clock_step(s, 1000 * 1000);
        g_usleep(1000);
    }
    qtest_memread(s, RAM_FULL + 0x3000, got, 8);
    g_assert_cmpstr(got, ==, "abcdefgh");
    close(fd);
    qtest_quit(s);
}

static void start_hello(QTestState *s)
{
    qtest_memwrite(s, RAM_FULL + 0x1000, "hello", 5);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 4ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
}

static void wait_status(QTestState *s, uint8_t status)
{
    for (unsigned i = 0; i < 5000 && qtest_readb(s, PAR_DSR) != status; i++) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, status);
}

/* A transfer waiting for a printer starts when one connects, each time. */
static void test_parallel_reconnect(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-par-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "s", NULL);
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    QTestState *s = qtest_initf(
        "-m 64M -M o2,register-test-profile=on -nic none "
        "-chardev socket,id=pp,path=%s,server=on,wait=off "
        "-parallel chardev:pp", path);

    g_strlcpy(address.sun_path, path, sizeof(address.sun_path));
    qtest_writeq(s, ISA_RING_BASE, 0);
    for (unsigned round = 0; round < 2; round++) {
        char got[5];
        int fd;

        wait_status(s, 0x78);
        start_hello(s);
        g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1 << 17), ==, 0);
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        g_assert_cmpint(fd, >=, 0);
        g_assert_cmpint(connect(fd, (struct sockaddr *)&address,
                                sizeof(address)), ==, 0);
        parallel_drain(s, fd, got, sizeof(got));
        g_assert_cmpmem(got, sizeof(got), "hello", 5);
        close(fd);
    }
    qtest_quit(s);
    unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A held transfer carries on into a backend swapped in under it. */
static void test_parallel_swap(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-par-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out", NULL);
    g_autofree uint8_t *data = g_malloc(DMA_BYTES);
    g_autofree uint8_t *got = g_malloc(DMA_BYTES);
    g_autofree char *rest = NULL;
    int fd;
    QTestState *s = mace_start_parallel_full(&fd, true, "");
    size_t sent = 0;
    gsize length;
    ssize_t r;

    qtest_writeq(s, ISA_RING_BASE, 0);
    start_long_output(s, data);
    parallel_pass_time(s);
    qtest_qmp_assert_success(s,
        "{'execute':'chardev-change','arguments':{'id':'pp','backend':"
        "{'type':'file','data':{'out':%s}}}}", path);
    wait_dma_done(s);
    while ((r = recv(fd, got + sent, DMA_BYTES - sent, MSG_DONTWAIT)) > 0) {
        sent += r;
    }
    qtest_quit(s);
    g_assert_true(g_file_get_contents(path, &rest, &length, NULL));
    g_assert_cmpuint(sent, <, DMA_BYTES);
    g_assert_cmpuint(sent + length, ==, DMA_BYTES);
    g_assert_cmpmem(got, sent, data, sent);
    g_assert_cmpmem(rest, length, data + sent, length);
    close(fd);
    unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* The order the specification's example uses: A, a zeroed B, then enable. */
static void test_parallel_unused_context(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    qtest_memwrite(s, RAM_FULL + 0x1000, "hello", 5);
    qtest_writeq(s, PAR_CONTROL, 0x4);
    qtest_writeq(s, PAR_CONTROL, 0);
    qtest_writeb(s, PAR_ECR, 0x74);
    qtest_writeq(s, PAR_CONTEXT_A,
                 PAR_LAST | 4ULL << 32 | (RAM_FULL + 0x1000));
    qtest_writeq(s, PAR_CONTEXT_B, 0);
    qtest_writeq(s, PAR_CONTROL, 0x2);
    qtest_writeb(s, PAR_ECR, 0x68);
    parallel_pass_time(s);
    expect_bytes(fd, "hello");
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & PAR_STATUS_BITS, ==, 0x3 << 16);
    g_assert_cmphex(qtest_readq(s, PAR_CONTROL), ==, 0x2);
    /* B is next, but only A is written for the second transfer. */
    start_hello(s);
    parallel_pass_time(s);
    expect_bytes(fd, "hello");
    g_assert_cmphex(qtest_readq(s, ISA_ISTAT) & (1 << 19), ==, 0);
    close(fd);
    qtest_quit(s);
}

/* IRIX's handler writes the status back, ones in bits 17 and 18 included. */
static void test_parallel_status_write(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-par-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "log", NULL);
    g_autofree char *args = g_strdup_printf("-d unimp -D %s", path);
    g_autofree char *quiet = NULL;
    g_autofree char *loud = NULL;
    QTestState *s = mace_start_parallel_full(NULL, false, args);

    qtest_writeq(s, ISA_ISTAT, 3 << 17);
    g_assert_true(g_file_get_contents(path, &quiet, NULL, NULL));
    g_assert_null(strstr(quiet, "peripheral status write"));
    qtest_writeq(s, ISA_ISTAT, 1 << 19);
    g_assert_true(g_file_get_contents(path, &loud, NULL, NULL));
    g_assert_nonnull(strstr(loud, "peripheral status write"));
    qtest_quit(s);
    unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A stream that is refused leaves no count to run past the buffers. */
/* Load a parallel port with @value at @field of its saved state. */
static void parallel_bad_stream(size_t field, uint8_t value)
{
    static const char name[] = "\x11sgi-mace/parallel";
    g_autofree char *dir = g_dir_make_tmp("mace-par-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *stream = NULL;
    int from_fd, to_fd;
    QTestState *from = mace_start_parallel(&from_fd);
    QTestState *to = mace_start_parallel_full(&to_fd, false,
                                              "-incoming defer");
    size_t len, at;
    char *found, byte;

    sgi_migrate_stopped(from, uri);
    g_assert_true(g_file_get_contents(path, &stream, &len, NULL));
    found = memmem(stream, len, name, sizeof(name) - 1);
    g_assert_nonnull(found);
    /* The fields follow the version. */
    at = found - stream + sizeof(name) - 1 + 4 + field;
    g_assert_cmpint(stream[at], ==, 0);
    stream[at] = value;
    g_assert_true(g_file_set_contents(path, stream, len, NULL));

    qtest_qmp_assert_success(to, "{'execute':'migrate-incoming','arguments':"
                             "{'uri':%s,'exit-on-error':false}}", uri);
    for (unsigned i = 0;; i++) {
        QDict *reply = qtest_qmp_assert_success_ref(to,
            "{'execute':'query-migrate'}");
        bool failed = !g_strcmp0(qdict_get_try_str(reply, "status"),
                                 "failed");

        qobject_unref(reply);
        if (failed) {
            break;
        }
        g_assert_cmpuint(i, <, 5000);
        g_usleep(1000);
    }
    qtest_readb(to, PAR_DSR);
    g_assert_cmpint(recv(to_fd, &byte, 1, MSG_DONTWAIT), ==, -1);
    close(from_fd);
    close(to_fd);
    qtest_quit(to);
    qtest_quit(from);
    unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_parallel_bad_stream(void)
{
    /* out_num: five registers, FIFO, head, num, the output buffer. */
    parallel_bad_stream(5 + 16 + 2 + 16, 200);
    /* valid: out_num, ack_due, two contexts, dma_control. */
    parallel_bad_stream(5 + 16 + 2 + 16 + 1 + 1 + 16 + 1, 4);
}

static void test_parallel_modes(void)
{
    int fd;
    QTestState *s = mace_start_parallel(&fd);

    qtest_writeb(s, PAR_ECR, 0x80);
    qtest_writeb(s, PAR_EPP_DATA, 'E');
    expect_bytes(fd, "E");
    g_assert_cmphex(qtest_readb(s, PAR_DSR) & 1, ==, 0);
    close(fd);
    qtest_quit(s);

    s = mace_start_parallel(NULL);
    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0x78);
    qtest_writeb(s, PAR_ECR, 0x80);
    qtest_writeb(s, PAR_EPP_DATA, 'E');
    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0x79);
    qtest_writeb(s, PAR_DSR, 1);
    g_assert_cmphex(qtest_readb(s, PAR_DSR), ==, 0x78);

    qtest_writeb(s, PAR_ECR, 0xe0);
    g_assert_cmphex(qtest_readb(s, PAR_FIFO), ==, 0x1f);
    g_assert_cmphex(qtest_readb(s, PAR_CNFGB), ==, 0x0b);
    qtest_writeb(s, PAR_ECR, 0xc0);
    g_assert_cmphex(qtest_readb(s, PAR_ECR) & 3, ==, 1);
    for (unsigned i = 0; i < 16; i++) {
        qtest_writeb(s, PAR_FIFO, 0x20 + i);
    }
    g_assert_cmphex(qtest_readb(s, PAR_ECR) & 3, ==, 2);
    for (unsigned i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readb(s, PAR_FIFO), ==, 0x20 + i);
    }
    qtest_quit(s);
}

static void test_dp_ram_state(void)
{
    const char *args = "-m 64M -M o2,register-test-profile=on -nic none";
    QTestState *from = qtest_init(args);
    QTestState *to = qtest_initf("%s -incoming defer", args);
    const uint64_t last = ISA_DP_RAM + 1023 * 8;

    qtest_writeq(from, ISA_MISC, 0x64);
    qtest_writeq(from, last, 0xfedcba9876543210ULL);
    migrate_machine(from, to);
    g_assert_cmphex(qtest_readq(to, last), ==, 0xfedcba9876543210ULL);
    qtest_writeq(to, ISA_DP_RAM, 5);
    g_assert_cmphex(qtest_readq(to, ISA_DP_RAM), ==, 5);
    qtest_system_reset(to);
    g_assert_cmphex(qtest_readq(to, last), ==, 0);
    g_assert_cmphex(qtest_readq(to, ISA_MISC) & 0xc0, ==, 0);
    qtest_quit(to);
    qtest_quit(from);
}

static void test_dp_ram(void)
{
    QTestState *s =
        qtest_init("-m 64M -M o2,register-test-profile=on -nic none");
    const uint64_t last = ISA_DP_RAM + 1023 * 8;

    qtest_writeq(s, ISA_DP_RAM, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(s, ISA_DP_RAM), ==, 0);
    qtest_writeq(s, ISA_MISC, 0xe4);
    g_assert_cmphex(qtest_readq(s, ISA_MISC) & 0xf0, ==, 0xe0);
    qtest_writeq(s, ISA_DP_RAM, 0x0123456789abcdefULL);
    qtest_writeq(s, last, 0xfedcba9876543210ULL);
    qtest_writeq(s, ISA_MISC, 0x24);
    qtest_writeq(s, ISA_DP_RAM, 0);
    g_assert_cmphex(qtest_readq(s, ISA_DP_RAM), ==, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(s, last), ==, 0xfedcba9876543210ULL);
    qtest_quit(s);
}

static void test_pci_full_io_window(void)
{
    QTestState *s =
        qtest_init("-m 64M -M o2,register-test-profile=on -nic none");
    const uint64_t window = 0x100000000ULL;

    g_assert_cmphex(qtest_readl(s, window + 0x2000004), ==, 0xffffffff);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 31));
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x2000004);
    qtest_quit(s);
}

static void test_pci_empty_slot(void)
{
    QTestState *s = mace_start();
    const uint32_t abort = 1u << 31, test_flag = 1u << 25;
    uint32_t flags;

    qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
    /* The kernel's two control words, with and without prefetch. */
    qtest_writel(s, MACE_PCI_CONTROL, 0xfe0085ff);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0xfe0085ff);
    qtest_writel(s, MACE_PCI_CONTROL, 0xfe008dff);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CONTROL), ==, 0xfe008dff);
    g_assert_false(qtest_get_irq(s, 7));
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x6);

    qtest_writel(s, MACE_PCI_ERROR_FLAGS, test_flag);
    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_CFGDATA), ==, 0xffffffff);
    flags = qtest_readl(s, MACE_PCI_ERROR_FLAGS);
    g_assert_true(flags & abort);
    g_assert_true(qtest_get_irq(s, 7));
    /* The PROM clears bit 31 alone, and the other flags stay. */
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, flags & ~abort);
    flags = qtest_readl(s, MACE_PCI_ERROR_FLAGS);
    g_assert_cmphex(flags & (abort | test_flag), ==, test_flag);
    g_assert_true(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_false(qtest_get_irq(s, 7));
    qtest_quit(s);
}

static void test_pci_illegal_interrupt(void)
{
    QTestState *s = mace_start_extra(MEMTX_TEST_DEVICE);

    qtest_writel(s, MACE_PCI_CONTROL, 1u << 27);
    g_assert_cmpuint(memtx_writew(s, MACE_PCI_CONTROL, 0), ==, MEMTX_ERROR);
    g_assert_true(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_false(qtest_get_irq(s, 7));
    g_assert_cmpuint(memtx_load(s, MACE_PCI_CONTROL, &(uint64_t){0}, 8), ==,
                     MEMTX_ERROR);
    g_assert_true(qtest_get_irq(s, 7));
    qtest_quit(s);
}

/* Bit 20 describes the latest captured error, not an older one. */
static void test_pci_error_space(void)
{
    QTestState *s = qtest_init("-m 64M -M o2,register-test-profile=on "
                               "-nic none");

    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(s, MACE_PCI_CFGDATA);
    g_assert_true(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 20));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    qtest_readl(s, MACE_PCI_IO_VIEW + 0x3000);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS) &
                    ((1u << 31) | (1u << 20)), ==, 1u << 31);
    /* The I/O address is still held, so bit 20 must not describe it. */
    qtest_readl(s, MACE_PCI_CFGDATA);
    g_assert_false(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & (1u << 20));
    qtest_quit(s);
}

/* Software writes the read-only error address; that is not a gap to log. */
static void test_pci_error_address_write(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-pci-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "log", NULL);
    g_autofree char *log = NULL;
    QTestState *s = qtest_initf("-m 64M -M o2,register-test-profile=on "
                                "-nic none -d unimp -D %s", path);
    uint32_t held;

    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(s, MACE_PCI_CFGDATA);
    held = qtest_readl(s, MACE_PCI_ERROR_ADDR);
    qtest_writel(s, MACE_PCI_ERROR_ADDR, 0);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, held);
    g_assert_true(g_file_get_contents(path, &log, NULL, NULL));
    g_assert_null(strstr(log, "unlisted PCI host"));
    qtest_quit(s);
    unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* An illegal size captures no address, so it leaves the space bits. */
static void test_pci_error_illegal_size_space(void)
{
    QTestState *s = mace_start_extra(MEMTX_TEST_DEVICE);

    qtest_writel(s, MACE_PCI_CFGADDR, 5u << 11);
    qtest_readl(s, MACE_PCI_CFGDATA);
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_cmpuint(memtx_writew(s, MACE_PCI_CONTROL, 0), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS) &
                    ((1u << 27) | (1u << 20)), ==, (1u << 27) | (1u << 20));
    qtest_quit(s);
}

static void test_pci_error_interrupts(void)
{
    QTestState *s = mace_start();

    qtest_irq_intercept_out_named(s, "/machine/peripheral/mace", "crime");
    qtest_writel(s, MACE_PCI_CONTROL, 1u << 25);
    g_assert_false(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 1u << 25);
    g_assert_true(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_false(qtest_get_irq(s, 7));
    /* Each enable gates its own flag. */
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 1u << 25);
    qtest_writel(s, MACE_PCI_CONTROL, 1u << 31);
    g_assert_false(qtest_get_irq(s, 7));
    qtest_quit(s);
}

/* ide writes the ring base as two words, the high one first. */
static void test_ring_base_words(void)
{
    QTestState *s = qtest_init("-m 64M -M o2,register-test-profile=on "
                               "-nic none");

    qtest_writel(s, ISA_RING_BASE, 0);
    qtest_writel(s, ISA_RING_BASE + 4, 0x40008000);
    g_assert_cmphex(qtest_readq(s, ISA_RING_BASE) & 0xffff8001, ==,
                    0x40008000);
    qtest_writel(s, ISA_RING_BASE, 1);
    g_assert_cmphex(qtest_readq(s, ISA_RING_BASE) & 1, ==, 0);
    qtest_writel(s, ISA_RING_BASE + 4, 1);
    g_assert_cmphex(qtest_readq(s, ISA_RING_BASE) & 1, ==, 1);
    qtest_writel(s, ISA_RING_BASE + 4, 0x40008000);
    for (unsigned half = 0; half < 2; half++) {
        g_assert_cmphex(qtest_readl(s, ISA_RING_BASE + 4 * half), ==,
                        (uint32_t)(qtest_readq(s, ISA_RING_BASE) >>
                                   (half ? 0 : 32)));
    }
    qtest_quit(s);
}

/* A memory cycle no BAR claims faults the CPU and is also flagged. */
static void test_pci_unclaimed_memory(void)
{
    QTestState *s = mace_start_extra(MEMTX_TEST_DEVICE);
    const uint64_t view = 0x1a000000;
    const uint32_t bits = 1u << 31 | 1u << 21 | 1u << 20 | 1u << 19;
    uint64_t value;

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 1, view);
    qtest_writel(s, MACE_PCI_CONTROL, 1u << 31);
    g_assert_cmpuint(memtx_load(s, view + 0x1000, &value, 4), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS) & bits, ==,
                    1u << 31 | 1u << 21 | 1u << 19);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x80001000);
    g_assert_true(qtest_get_irq(s, 7));
    qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
    g_assert_false(qtest_get_irq(s, 7));
    g_assert_cmpuint(memtx_writel(s, view + 0x2000, 1), ==, MEMTX_ERROR);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0x80002000);
    /* The address is the PCI one, after the byte lanes swap. */
    for (unsigned size = 1; size <= 2; size++) {
        qtest_writel(s, MACE_PCI_ERROR_FLAGS, 0);
        g_assert_cmpuint(memtx_load(s, view + 0x3000, &value, size), ==,
                         MEMTX_ERROR);
        g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==,
                        0x80003000 + 4 - size);
    }
    qtest_quit(s);
}

/* A loaded periodic interrupt ticks when the saved one would have. */
static void test_rtc_periodic_migration(void)
{
    /* Rate 6 is 32 cycles of 32768 Hz. */
    const int64_t period = 32 * 1000000000LL / 32768;
    QTestState *from = mace_start();
    QTestState *to = mace_start_extra("-incoming defer");

    qtest_writeb(from, MACE_RTC + 0x0a00, 0x26);
    qtest_clock_set(from, period * 5 / 2);
    qtest_clock_set(to, period * 5 / 2);
    migrate_machine(from, to);
    qtest_readb(to, MACE_RTC + 0x0c00);
    qtest_clock_set(to, 3 * period - 1);
    g_assert_cmphex(qtest_readb(to, MACE_RTC + 0x0c00) & 0x40, ==, 0);
    qtest_clock_set(to, 3 * period);
    g_assert_cmphex(qtest_readb(to, MACE_RTC + 0x0c00) & 0x40, ==, 0x40);
    qtest_quit(to);
    qtest_quit(from);
}

/* What a debugger reads and nothing claims is not a bus error. */
static void test_pci_debug_abort(void)
{
    QTestState *s = mace_start_extra(MEMTX_TEST_DEVICE);
    const uint64_t memory = 0x1a000000, io = 0x18000000;
    const uint64_t probes[] = {
        memory + 0x1000, io + 0x1000, MACE_PCI_CFGDATA,
        MACE_PCI_ERROR_FLAGS + 1,
    };

    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 1, memory);
    qtest_sysbus_mmio_map(s, "/machine/peripheral/mace", 3, io);
    qtest_writel(s, MACE_PCI_CONTROL, 1u << 31);
    qtest_writel(s, MACE_PCI_CFGADDR, 7u << 11);
    for (unsigned i = 0; i < G_N_ELEMENTS(probes); i++) {
        g_autofree char *seen = qtest_hmp(s, "x /1bx 0x%" PRIx64,
                                          (uint64_t)(KSEG1 + probes[i]));

        g_assert_nonnull(seen);
    }
    /* The two read-only bits a reset leaves set, and nothing else. */
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_FLAGS), ==, 0x6);
    g_assert_cmphex(qtest_readl(s, MACE_PCI_ERROR_ADDR), ==, 0);
    g_assert_false(qtest_get_irq(s, 7));
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi/mace/compare-mask-ack", test_compare_mask_and_ack);
    qtest_add_func("/sgi/mace/compare-late-callback",
                   test_late_compare_predicate);
    qtest_add_func("/sgi/mace/compare-overshoot", test_compare_overshoot);
    qtest_add_func("/sgi/mace/compare-held-timer-service",
                   test_compare_held_timer_service);
    qtest_add_func("/sgi/mace/external-reset", test_external_reset_control);
    qtest_add_func("/sgi/mace/ring-base-id-bit",
                   test_ring_base_id_bit);
    qtest_add_func("/sgi/mace/rtc-direct-stride", test_rtc_direct_stride);
    qtest_add_func("/sgi/mace/uart-register-spacing",
                   test_uart_register_spacing);
    qtest_add_func("/sgi/mace/uart-ti-differences",
                   test_uart_ti_differences);
    qtest_add_func("/sgi/mace/uart-interrupt-routes",
                   test_uart_interrupt_routes);
    qtest_add_func("/sgi/mace/rtc-periodic-interrupt",
                   test_rtc_periodic_interrupt);
    qtest_add_func("/sgi/mace/migrate-pending-compare",
                   test_migrate_pending_compare);
    qtest_add_func("/sgi/mace/migrate-password-clear-input",
                   test_migrate_password_clear_input);
    qtest_add_func("/sgi/mace/reset-after-pending-sources",
                   test_reset_after_pending_sources);
    qtest_add_func("/sgi/mace/uart-receive-backends",
                   test_uart_receive_backends);
    qtest_add_func("/sgi/mace/uart-receive-after-migration",
                   test_uart_receive_after_migration);
    qtest_add_func("/sgi/mace/pci-host-reset", test_pci_host_reset);
    qtest_add_func("/sgi/mace/pci-config-lanes", test_pci_config_lanes);
    qtest_add_func("/sgi/mace/pci-bar-decode-refused",
                   test_pci_bar_decode_refused);
    qtest_add_func("/sgi/mace/pci-bridge-rom-refused",
                   test_pci_bridge_rom_refused);
    qtest_add_func("/sgi/mace/pci-unused-aic-regions",
                   test_pci_unused_aic_regions);
    qtest_add_func("/sgi/mace/pci-error-flags-reset",
                   test_pci_error_flags_reset);
    qtest_add_func("/sgi/mace/pci-absent-device", test_pci_absent_device);
    qtest_add_func("/sgi/mace/pci-illegal-size", test_pci_illegal_size);
    qtest_add_func("/sgi/mace/pci-control-bits", test_pci_control_bits);
    qtest_add_func("/sgi/mace/pci-flush", test_pci_flush);
    qtest_add_func("/sgi/mace/pci-control-master-abort",
                   test_pci_control_master_abort);
    qtest_add_func("/sgi/mace/pci-interrupt-inputs",
                   test_pci_interrupt_inputs);
    qtest_add_func("/sgi/mace/pci-expansion-interrupt-pins",
                   test_pci_expansion_interrupt_pins);
    qtest_add_func("/sgi/mace/pci-io-lanes", test_pci_io_lanes);
    qtest_add_func("/sgi/mace/pci-io-lanes-little-endian",
                   test_pci_io_lanes_little_endian);
    qtest_add_func("/sgi/mace/pci-io-unclaimed", test_pci_io_unclaimed);
    qtest_add_func("/sgi/mace/pci-empty-slot", test_pci_empty_slot);
    qtest_add_func("/sgi/mace/pci-illegal-interrupt",
                   test_pci_illegal_interrupt);
    qtest_add_func("/sgi/mace/pci-error-space", test_pci_error_space);
    qtest_add_func("/sgi/mace/pci-error-address-write",
                   test_pci_error_address_write);
    qtest_add_func("/sgi/mace/pci-error-illegal-size-space",
                   test_pci_error_illegal_size_space);
    qtest_add_func("/sgi/mace/pci-error-interrupts",
                   test_pci_error_interrupts);
    qtest_add_func("/sgi/mace/pci-full-io-window", test_pci_full_io_window);
    qtest_add_func("/sgi/mace/dp-ram", test_dp_ram);
    qtest_add_func("/sgi/mace/dp-ram-state", test_dp_ram_state);
    qtest_add_func("/sgi/mace/parallel-strobe", test_parallel_strobe);
    qtest_add_func("/sgi/mace/parallel-dma-output", test_parallel_dma_output);
    qtest_add_func("/sgi/mace/parallel-dma-low-memory",
                   test_parallel_dma_low_memory);
    qtest_add_func("/sgi/mace/parallel-dma-input", test_parallel_dma_input);
    qtest_add_func("/sgi/mace/parallel-pace", test_parallel_pace);
    qtest_add_func("/sgi/mace/parallel-pace-restart",
                   test_parallel_pace_restart);
    qtest_add_func("/sgi/mace/parallel-pace-migration",
                   test_parallel_pace_migration);
    qtest_add_func("/sgi/mace/parallel-dma-unmatched",
                   test_parallel_dma_unmatched);
    qtest_add_func("/sgi/mace/parallel-modes", test_parallel_modes);
    qtest_add_func("/sgi/mace/parallel-backpressure",
                   test_parallel_backpressure);
    qtest_add_func("/sgi/mace/parallel-done-unread",
                   test_parallel_done_unread);
    qtest_add_func("/sgi/mace/parallel-done-handled",
                   test_parallel_done_handled);
    qtest_add_func("/sgi/mace/parallel-done-job-end",
                   test_parallel_done_job_end);
    qtest_add_func("/sgi/mace/parallel-done-next-job",
                   test_parallel_done_next_job);
    qtest_add_func("/sgi/mace/parallel-done-reset",
                   test_parallel_done_reset);
    qtest_add_func("/sgi/mace/parallel-done-migration",
                   test_parallel_done_migration);
    qtest_add_func("/sgi/mace/parallel-context-order",
                   test_parallel_context_order);
    qtest_add_func("/sgi/mace/parallel-fifo-backpressure",
                   test_parallel_fifo_backpressure);
    qtest_add_func("/sgi/mace/parallel-disconnect", test_parallel_disconnect);
    qtest_add_func("/sgi/mace/parallel-system-reset",
                   test_parallel_system_reset);
    qtest_add_func("/sgi/mace/parallel-migration", test_parallel_migration);
    qtest_add_func("/sgi/mace/parallel-migration-in-flight",
                   test_parallel_migration_in_flight);
    qtest_add_func("/sgi/mace/parallel-stopped",
                   test_parallel_stopped);
    qtest_add_func("/sgi/mace/parallel-reconnect",
                   test_parallel_reconnect);
    qtest_add_func("/sgi/mace/parallel-swap",
                   test_parallel_swap);
    qtest_add_func("/sgi/mace/parallel-unused-context",
                   test_parallel_unused_context);
    qtest_add_func("/sgi/mace/parallel-debug-read", test_parallel_debug_read);
    qtest_add_func("/sgi/mace/audio-timestamp-debug-read",
                   test_audio_timestamp_debug_read);
    qtest_add_func("/sgi/mace/parallel-overrun", test_parallel_overrun);
    qtest_add_func("/sgi/mace/parallel-bad-stream", test_parallel_bad_stream);
    qtest_add_func("/sgi/mace/parallel-status-write",
                   test_parallel_status_write);
    qtest_add_func("/sgi/mace/ring-base-words",
                   test_ring_base_words);
    qtest_add_func("/sgi/mace/pci-unclaimed-memory",
                   test_pci_unclaimed_memory);
    qtest_add_func("/sgi/mace/rtc-periodic-migration",
                   test_rtc_periodic_migration);
    qtest_add_func("/sgi/mace/pci-debug-abort", test_pci_debug_abort);
    qtest_add_func("/sgi/mace/pci-state-migration",
                   test_pci_state_migration);
    return g_test_run();
}
