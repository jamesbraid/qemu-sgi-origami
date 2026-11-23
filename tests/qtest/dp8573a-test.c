/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's DP8573A clock behind the HPC1, on a stand-in PROM. The virtual
 * clock moves only when a test steps it, so every time is exact.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-migrate.h"

#define RTC         UINT64_C(0x1fb80e00)
#define PROM_SIZE   524288
#define MS          INT64_C(1000000)
#define SEC         (1000 * MS)
#define DAY_NS      (86400 * SEC)

/* Chip register numbers, data sheet Table III. */
enum {
    STATUS = 0, MODE = 1, OUTMODE = 2, PFLAG = 3, INT0 = 3, TSC = 4, INT1 = 4,
    HUNDREDTHS = 5, SECONDS = 6, MINUTES = 7, HOURS = 8, DAY = 9, MONTH = 10,
    YEAR = 11, RAM12 = 12, DOW = 14, CMP_HOURS = 0x15, CMP_DAY = 0x16,
    SAVE = 0x19, RAM1E = 0x1e,
};
#define SELECT      0x40
#define RUN         0x08
#define STANDBY     0x10
#define HOUR12      0x04
#define SAVE_ON     0x80

/* 2026-11-23 12:34:56, a Monday, on the virtual clock. */
#define RTC_ARGS    "-rtc base=2026-11-23T12:34:56,clock=vm"

static char *tmpdir;

static char *write_prom(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(tmpdir, "spin.bin", NULL);

    stl_be_p(image, 0x1000ffff);                    /* b . */
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

static QTestState *start(const char *extra)
{
    g_autofree char *prom = write_prom();

    return qtest_initf("-M indigo-r4000 -bios %s " RTC_ARGS " %s", prom, extra);
}

/* Start with refused accesses logged; read the log after @qts quits. */
static QTestState *start_logged(const char *log)
{
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             log);

    return start(extra);
}

static char *finish_log(QTestState *qts, const char *log)
{
    char *text = NULL;

    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    return text;
}

static uint8_t rd(QTestState *qts, unsigned reg)
{
    return qtest_readb(qts, RTC + 4 * reg + 3);
}

static void wr(QTestState *qts, unsigned reg, uint8_t value)
{
    qtest_writeb(qts, RTC + 4 * reg + 3, value);
}

static void block(QTestState *qts, bool one)
{
    wr(qts, STATUS, one ? SELECT : 0);
}

static void expect_time(QTestState *qts, uint8_t h, uint8_t s, uint8_t m,
                        uint8_t hr, uint8_t d, uint8_t mo, uint8_t y,
                        uint8_t dow)
{
    g_assert_cmphex(rd(qts, YEAR), ==, y);
    g_assert_cmphex(rd(qts, MONTH), ==, mo);
    g_assert_cmphex(rd(qts, DAY), ==, d);
    g_assert_cmphex(rd(qts, HOURS), ==, hr);
    g_assert_cmphex(rd(qts, MINUTES), ==, m);
    g_assert_cmphex(rd(qts, SECONDS), ==, s);
    g_assert_cmphex(rd(qts, HUNDREDTHS), ==, h);
    g_assert_cmphex(rd(qts, DOW), ==, dow);
}

/* Stop, write the counters as IRIX does, and start with @mode. */
static void set_clock(QTestState *qts, uint8_t s, uint8_t m, uint8_t hr,
                      uint8_t d, uint8_t mo, uint8_t y, uint8_t dow,
                      uint8_t mode)
{
    block(qts, true);
    wr(qts, MODE, 0);
    wr(qts, HUNDREDTHS, 0);
    wr(qts, SECONDS, s);
    wr(qts, MINUTES, m);
    wr(qts, HOURS, hr);
    wr(qts, DAY, d);
    wr(qts, MONTH, mo);
    wr(qts, YEAR, y);
    wr(qts, DOW, dow);
    wr(qts, MODE, mode);
    block(qts, false);
}

/* Set the clock to xx:59.99 of the given date; the next 10 ms tick rolls it. */
static void tick_from_last_second(QTestState *qts, uint8_t s, uint8_t m,
                                  uint8_t hr, uint8_t d, uint8_t mo,
                                  uint8_t y, uint8_t dow, uint8_t mode)
{
    set_clock(qts, s, m, hr, d, mo, y, dow, mode);
    wr(qts, HUNDREDTHS, 0x99);
    qtest_clock_step(qts, 10 * MS);
}

static unsigned count(const char *text, const char *needle)
{
    unsigned n = 0;

    for (const char *p = strstr(text, needle); p; p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

static void test_lanes(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "lanes.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);

    /* The register is the low byte of its slot, whatever the access width. */
    qtest_writel(qts, RTC + 4 * RAM1E, 0xffffff5a);
    g_assert_cmphex(qtest_readl(qts, RTC + 4 * RAM1E), ==, 0x5a);
    g_assert_cmphex(qtest_readw(qts, RTC + 4 * RAM1E + 2), ==, 0x5a);
    g_assert_cmphex(rd(qts, RAM1E), ==, 0x5a);
    qtest_writew(qts, RTC + 4 * RAM1E + 2, 0xff3c);
    g_assert_cmphex(rd(qts, RAM1E), ==, 0x3c);
    /* The other bytes of a slot are no register; a repeated miss logs once. */
    for (int i = 0; i < 3; i++) {
        qtest_writeb(qts, RTC + 4 * RAM1E, 0x11);
        g_assert_cmphex(qtest_readb(qts, RTC + 4 * RAM1E + 1), ==, 0);
        g_assert_cmphex(qtest_readw(qts, RTC + 4 * RAM1E), ==, 0);
    }
    g_assert_cmphex(rd(qts, RAM1E), ==, 0x3c);
    /* Slots 15 to 18 hold no register. */
    qtest_writeb(qts, RTC + 4 * 15 + 3, 0xaa);
    g_assert_cmphex(rd(qts, 15), ==, 0);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "write of slot 30: an access that misses"),
                     ==, 1);
    g_assert_cmpuint(count(text, "read of slot 30: an access that misses"),
                     ==, 1);
    g_assert_cmpuint(count(text, "read of slot 15: a register the chip"),
                     ==, 1);
    g_assert_cmpuint(count(text, "write of slot 15: a register the chip"),
                     ==, 1);
}

/* The PROM's start-up RAM test: two compare bytes, saved and restored. */
static void test_prom_ram_test(void)
{
    QTestState *qts = start("");
    uint8_t saved_h = rd(qts, CMP_HOURS), saved_d = rd(qts, CMP_DAY);

    wr(qts, CMP_HOURS, 0xa5);
    wr(qts, CMP_DAY, 0x5a);
    qtest_clock_step(qts, 3 * SEC);
    g_assert_cmphex(rd(qts, CMP_HOURS), ==, 0xa5);
    g_assert_cmphex(rd(qts, CMP_DAY), ==, 0x5a);
    wr(qts, CMP_HOURS, saved_h);
    wr(qts, CMP_DAY, saved_d);
    g_assert_cmphex(rd(qts, CMP_HOURS), ==, saved_h);
    qtest_quit(qts);
}

static void test_blocks(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "blocks.log", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = start_logged(log);

    /* Block 0 holds the periodic flag and time save control at slots 3, 4. */
    block(qts, false);
    wr(qts, TSC, 0xff);
    g_assert_cmphex(rd(qts, TSC), ==, 0xbf);        /* bit 6 is absent */
    wr(qts, TSC, 0x25);
    /* Block 1 holds the mode registers; power-up left interrupt control 1. */
    block(qts, true);
    g_assert_cmphex(rd(qts, MODE), ==, 0x1a);
    g_assert_cmphex(rd(qts, OUTMODE), ==, 0);
    g_assert_cmphex(rd(qts, INT0), ==, 0);
    g_assert_cmphex(rd(qts, INT1), ==, 0x80);
    wr(qts, OUTMODE, 0xe1);
    wr(qts, INT0, 0x40);
    wr(qts, INT1, 0x55);
    g_assert_cmphex(rd(qts, OUTMODE), ==, 0xe1);
    g_assert_cmphex(rd(qts, INT0), ==, 0x40);
    g_assert_cmphex(rd(qts, INT1), ==, 0x55);
    /* The main status register answers in both, and bit 6 is the select. */
    g_assert_cmphex(rd(qts, STATUS), ==, SELECT);
    wr(qts, STATUS, 0xb0 | SELECT);
    g_assert_cmphex(rd(qts, STATUS), ==, 0xf0);
    block(qts, false);
    g_assert_cmphex(rd(qts, TSC), ==, 0x25);        /* block 0 kept its own */
    /* Registers 1 and 2 exist only in block 1. */
    wr(qts, MODE, 0xff);
    g_assert_cmphex(rd(qts, MODE), ==, 0);
    g_assert_cmphex(rd(qts, OUTMODE), ==, 0);
    block(qts, true);
    g_assert_cmphex(rd(qts, MODE), ==, 0x1a);
    /* Registers shared by both blocks hold one value. */
    wr(qts, RAM12, 0x77);
    block(qts, false);
    g_assert_cmphex(rd(qts, RAM12), ==, 0x77);
    text = finish_log(qts, log);
    g_assert_cmpuint(count(text, "read of slot 1: a register the chip"),
                     ==, 1);
    g_assert_cmpuint(count(text, "write of slot 1: a register the chip"),
                     ==, 1);
}

static void test_power_up_time(void)
{
    QTestState *qts = start("");

    /* Years since 1970 in BCD, and 2026 is two years past a leap year. */
    expect_time(qts, 0x00, 0x56, 0x34, 0x12, 0x23, 0x11, 0x56, 2);
    block(qts, true);
    g_assert_cmphex(rd(qts, MODE), ==, RUN | STANDBY | 2);
    block(qts, false);
    /* The oscillator did not fail. */
    g_assert_cmphex(rd(qts, PFLAG) & 0x40, ==, 0);
    qtest_quit(qts);
}

static void test_counting(void)
{
    QTestState *qts = start("");

    qtest_clock_step(qts, 10 * MS - 1);
    g_assert_cmphex(rd(qts, HUNDREDTHS), ==, 0x00);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(rd(qts, HUNDREDTHS), ==, 0x01);
    qtest_clock_step(qts, 89 * 10 * MS);
    expect_time(qts, 0x90, 0x56, 0x34, 0x12, 0x23, 0x11, 0x56, 2);
    qtest_clock_step(qts, 10 * 10 * MS);
    expect_time(qts, 0x00, 0x57, 0x34, 0x12, 0x23, 0x11, 0x56, 2);
    qtest_clock_step(qts, 3 * SEC);
    expect_time(qts, 0x00, 0x00, 0x35, 0x12, 0x23, 0x11, 0x56, 2);
    /* A long gap between accesses carries through every counter. */
    qtest_clock_step(qts, 3 * DAY_NS + 5 * SEC);
    expect_time(qts, 0x00, 0x05, 0x35, 0x12, 0x26, 0x11, 0x56, 5);
    qtest_quit(qts);
}

static void test_rollovers(void)
{
    QTestState *qts = start("");

    /* New year: day, month, year wrap; weekday 4 to 5, leap counter 2 to 3. */
    tick_from_last_second(qts, 0x59, 0x59, 0x23, 0x31, 0x12, 0x56, 4,
                          RUN | STANDBY | 2);
    expect_time(qts, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x57, 5);
    block(qts, true);
    g_assert_cmphex(rd(qts, MODE), ==, RUN | STANDBY | 3);
    block(qts, false);
    /* A leap year (counter 0) has a February 29; else 28 rolls to March. */
    tick_from_last_second(qts, 0x59, 0x59, 0x23, 0x28, 0x02, 0x58, 7,
                          RUN | STANDBY | 0);
    expect_time(qts, 0x00, 0x00, 0x00, 0x00, 0x29, 0x02, 0x58, 1);
    tick_from_last_second(qts, 0x59, 0x59, 0x23, 0x29, 0x02, 0x58, 1,
                          RUN | STANDBY | 0);
    expect_time(qts, 0x00, 0x00, 0x00, 0x00, 0x01, 0x03, 0x58, 2);
    tick_from_last_second(qts, 0x59, 0x59, 0x23, 0x28, 0x02, 0x57, 1,
                          RUN | STANDBY | 3);
    expect_time(qts, 0x00, 0x00, 0x00, 0x00, 0x01, 0x03, 0x57, 2);
    /* A 30-day month. */
    tick_from_last_second(qts, 0x59, 0x59, 0x23, 0x30, 0x04, 0x56, 3,
                          RUN | STANDBY | 2);
    expect_time(qts, 0x00, 0x00, 0x00, 0x00, 0x01, 0x05, 0x56, 4);
    /* The year counter is two digits and wraps from 99 to 00. */
    tick_from_last_second(qts, 0x59, 0x59, 0x23, 0x31, 0x12, 0x99, 1,
                          RUN | STANDBY | 1);
    expect_time(qts, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 2);
    qtest_quit(qts);
}

static void test_twelve_hour(void)
{
    QTestState *qts = start("");

    /* 11:59:59.99 AM to 12 PM, then 12:59 PM to 1 PM, 11:59 PM to 12 AM. */
    tick_from_last_second(qts, 0x59, 0x59, 0x11, 0x10, 0x03, 0x56, 3,
                          RUN | STANDBY | HOUR12 | 2);
    expect_time(qts, 0x00, 0x00, 0x00, 0x92, 0x10, 0x03, 0x56, 3);
    tick_from_last_second(qts, 0x59, 0x59, 0x92, 0x10, 0x03, 0x56, 3,
                          RUN | STANDBY | HOUR12 | 2);
    expect_time(qts, 0x00, 0x00, 0x00, 0x81, 0x10, 0x03, 0x56, 3);
    tick_from_last_second(qts, 0x59, 0x59, 0x91, 0x10, 0x03, 0x56, 3,
                          RUN | STANDBY | HOUR12 | 2);
    expect_time(qts, 0x00, 0x00, 0x00, 0x12, 0x11, 0x03, 0x56, 4);
    qtest_quit(qts);
}

static void test_start_stop(void)
{
    QTestState *qts = start("");

    /* With the start bit clear nothing counts and the counters take writes. */
    block(qts, true);
    wr(qts, MODE, STANDBY | 2);
    block(qts, false);
    qtest_clock_step(qts, 5 * SEC);
    expect_time(qts, 0x00, 0x56, 0x34, 0x12, 0x23, 0x11, 0x56, 2);
    wr(qts, SECONDS, 0x10);
    qtest_clock_step(qts, 5 * SEC);
    g_assert_cmphex(rd(qts, SECONDS), ==, 0x10);
    /* Starting it again, the first tick is a full 10 ms later. */
    block(qts, true);
    qtest_clock_step(qts, 7 * MS);
    wr(qts, MODE, RUN | STANDBY | 2);
    block(qts, false);
    qtest_clock_step(qts, 10 * MS - 1);
    g_assert_cmphex(rd(qts, HUNDREDTHS), ==, 0x00);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(rd(qts, HUNDREDTHS), ==, 0x01);
    qtest_quit(qts);
}

/* IRIX and the PROM read the clock by latching it into time save RAM. */
static void test_time_save(void)
{
    QTestState *qts = start("");

    for (int i = 0; i < 5; i++) {
        wr(qts, SAVE + i, 0);
    }
    qtest_clock_step(qts, 2 * SEC);
    wr(qts, TSC, SAVE_ON);
    wr(qts, TSC, 0);
    qtest_clock_step(qts, 30 * SEC);
    g_assert_cmphex(rd(qts, SAVE), ==, 0x58);
    g_assert_cmphex(rd(qts, SAVE + 1), ==, 0x34);
    g_assert_cmphex(rd(qts, SAVE + 2), ==, 0x12);
    g_assert_cmphex(rd(qts, SAVE + 3), ==, 0x23);
    g_assert_cmphex(rd(qts, SAVE + 4), ==, 0x11);
    g_assert_cmphex(rd(qts, SECONDS), ==, 0x28);
    /* Enabled, it follows the clock in the bits the counter uses. */
    wr(qts, SAVE, 0x80);
    wr(qts, TSC, SAVE_ON);
    g_assert_cmphex(rd(qts, SAVE), ==, 0x80 | 0x28);
    qtest_clock_step(qts, SEC);
    g_assert_cmphex(rd(qts, SAVE), ==, 0x80 | 0x29);
    qtest_quit(qts);
}

static void test_periodic(void)
{
    QTestState *qts = start("");

    /* The flags set with no interrupt enabled, and a read clears them. */
    qtest_clock_step(qts, 25 * MS);
    g_assert_cmphex(rd(qts, PFLAG), ==, 0x30);      /* 10 ms and 1 ms */
    g_assert_cmphex(rd(qts, PFLAG), ==, 0);
    g_assert_cmphex(rd(qts, STATUS) & 0x0d, ==, 0); /* none enabled: no flag */
    /* Crossing a 100 ms boundary, then the second and minute rollovers. */
    qtest_clock_step(qts, 75 * MS);
    g_assert_cmphex(rd(qts, PFLAG), ==, 0x38);
    qtest_clock_step(qts, SEC);
    g_assert_cmphex(rd(qts, PFLAG), ==, 0x3c);      /* seconds 56 -> 57 */
    qtest_clock_step(qts, 2 * SEC);
    g_assert_cmphex(rd(qts, PFLAG), ==, 0x3c);      /* to 59: no ten-seconds */
    qtest_clock_step(qts, SEC);
    /* 59 to 00 rolls seconds, ten-seconds and minutes. */
    g_assert_cmphex(rd(qts, PFLAG), ==, 0x3f);
    /* A write also clears them, per the data sheet. */
    qtest_clock_step(qts, 10 * MS);
    wr(qts, PFLAG, 0);
    g_assert_cmphex(rd(qts, PFLAG), ==, 0);
    /*
     * An enabled event sets main status and interrupt status; a one written to
     * bit 2 clears both.
     */
    block(qts, true);
    wr(qts, INT0, 0x04);                            /* seconds only */
    block(qts, false);
    qtest_clock_step(qts, 500 * MS);
    g_assert_cmphex(rd(qts, STATUS) & 0x0d, ==, 0);
    qtest_clock_step(qts, SEC);
    g_assert_cmphex(rd(qts, STATUS) & 0x0d, ==, 0x05);
    wr(qts, STATUS, 0x03);                          /* bits 0, 1: no write */
    g_assert_cmphex(rd(qts, STATUS) & 0x0d, ==, 0x05);
    wr(qts, STATUS, 0x08);                          /* bit 3 is clear */
    g_assert_cmphex(rd(qts, STATUS) & 0x0d, ==, 0x05);
    wr(qts, STATUS, 0x04);
    g_assert_cmphex(rd(qts, STATUS) & 0x0d, ==, 0);
    qtest_quit(qts);
}

static void test_flat_battery(void)
{
    QTestState *qts = start("-global dp8573a.battery-flat=on");

    /* The data sheet's power-up: oscillator failed, the clock stopped. */
    g_assert_cmphex(rd(qts, PFLAG) & 0x40, ==, 0x40);
    block(qts, true);
    g_assert_cmphex(rd(qts, MODE) & (RUN | STANDBY), ==, 0);
    block(qts, false);
    qtest_clock_step(qts, SEC);
    g_assert_cmphex(rd(qts, SECONDS), ==, 0);
    /* The PROM's read, which finds the clock stopped. */
    for (int i = 0; i < 5; i++) {
        wr(qts, SAVE + i, 0);
    }
    wr(qts, STATUS, 0);
    wr(qts, TSC, SAVE_ON);
    wr(qts, TSC, 0);
    wr(qts, STATUS, SELECT);
    g_assert_cmphex(rd(qts, MODE) & (RUN | STANDBY), ==, 0);
    /* Its write of the epoch, as the kernel and PROM do it. */
    wr(qts, STATUS, 0);
    wr(qts, TSC, 0);
    wr(qts, PFLAG, 0);
    wr(qts, STATUS, SELECT);
    wr(qts, INT1, 0x80);
    wr(qts, OUTMODE, 0);
    wr(qts, MODE, 0);
    wr(qts, HUNDREDTHS, 0);
    wr(qts, SECONDS, 0);
    wr(qts, MINUTES, 0);
    wr(qts, HOURS, 0);
    wr(qts, DAY, 1);
    wr(qts, MONTH, 1);
    wr(qts, YEAR, 0);
    wr(qts, MODE, RUN | STANDBY);
    wr(qts, STATUS, 0);
    /* Starting the clock cleared the oscillator failure. */
    g_assert_cmphex(rd(qts, PFLAG) & 0x40, ==, 0);
    wr(qts, STATUS, SELECT);
    g_assert_cmphex(rd(qts, MODE), ==, RUN | STANDBY);
    wr(qts, STATUS, 0);
    /* The motion test: the hundredths byte must change by itself. */
    uint8_t first = rd(qts, HUNDREDTHS);
    qtest_clock_step(qts, 10 * MS);
    g_assert_cmphex(rd(qts, HUNDREDTHS), !=, first);
    qtest_clock_step(qts, SEC);
    g_assert_cmphex(rd(qts, SECONDS), ==, 0x01);
    g_assert_cmphex(rd(qts, YEAR), ==, 0x00);
    qtest_quit(qts);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "rtc.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    qtest_clock_step(from, 30 * SEC);
    wr(from, RAM1E, 0x6c);
    block(from, true);
    wr(from, INT0, 0x24);
    block(from, false);
    wr(from, TSC, SAVE_ON);
    wr(from, TSC, 0);
    qtest_clock_step(from, 5 * SEC);

    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    /* The destination's clock restarts at zero; counting must not stall. */
    expect_time(to, 0x00, 0x31, 0x35, 0x12, 0x23, 0x11, 0x56, 2);
    qtest_clock_step(to, 2 * SEC);
    g_assert_cmphex(rd(to, SECONDS), ==, 0x33);
    g_assert_cmphex(rd(to, RAM1E), ==, 0x6c);
    g_assert_cmphex(rd(to, SAVE), ==, 0x26);        /* frozen at the latch */
    block(to, true);
    g_assert_cmphex(rd(to, INT0), ==, 0x24);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = {
        "spin.bin", "lanes.log", "blocks.log", "rtc.sock",
    };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("dp8573a-XXXXXX", NULL);
    qtest_add_func("/dp8573a/lanes", test_lanes);
    qtest_add_func("/dp8573a/prom-ram-test", test_prom_ram_test);
    qtest_add_func("/dp8573a/blocks", test_blocks);
    qtest_add_func("/dp8573a/power-up-time", test_power_up_time);
    qtest_add_func("/dp8573a/counting", test_counting);
    qtest_add_func("/dp8573a/rollovers", test_rollovers);
    qtest_add_func("/dp8573a/twelve-hour", test_twelve_hour);
    qtest_add_func("/dp8573a/start-stop", test_start_stop);
    qtest_add_func("/dp8573a/time-save", test_time_save);
    qtest_add_func("/dp8573a/periodic", test_periodic);
    qtest_add_func("/dp8573a/flat-battery", test_flat_battery);
    qtest_add_func("/dp8573a/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
