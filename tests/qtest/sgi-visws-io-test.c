/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Visual Workstation's video in and out, analog
 * video jack and IEEE 1394 blocks, on both products.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-migrate.h"

#define VIDEO(n) (0xf8000000ULL + (n) * 0x1000000ULL)
#define PAIR(n) (0xff001340ULL + (n) * 8)
#define UST_LOW 0xff001200ULL
#define MS 1000000LL
#define JACK 0xff005000ULL
#define J_CMD (JACK + 0x10)
#define J_DATA (JACK + 0x18)
#define DECODER 0x48
#define ENCODER 0x88
#define EXPANDER 0x40
#define LINK 0xfe000000ULL
#define L_PHY (LINK + 0x18)
#define PHY_RD_REQ (1u << 15)
#define PHY_WR_REQ (1u << 14)
#define PHY_RD_DONE (1u << 31)

static QTestState *start(const void *machine)
{
    return qtest_initf("-machine %s -nic none", (const char *)machine);
}

static void video_registers(const void *machine)
{
    QTestState *qts = start(machine);

    for (unsigned n = 0; n < 4; n++) {
        /* The driver's load-time values, next descriptor and offsets. */
        qtest_writel(qts, VIDEO(n) + 0x40, 0xb408a);
        qtest_writel(qts, VIDEO(n) + 0x18, 0x1000 | 6 | n);
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x40), ==, 0xb408a);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x18), ==, 0x1006 | n);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n)), ==, 0);
    }
    /* The global sync word is in the first window; the driver stores it. */
    qtest_writel(qts, VIDEO(0) + 0x88, 0xe79);
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x88), ==, 0xe79);
    /* A stopped channel sets no status bit, and a write to it is dropped. */
    qtest_writel(qts, VIDEO(2) + 0x08, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, VIDEO(2) + 0x08), ==, 0);
    /* Past register 0x11 nothing is decoded. */
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x90), ==, 0xffffffff);
    qtest_quit(qts);
}

static void video_byte_lanes(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(1) + 0x20, 0x11223344);
    qtest_writeb(qts, VIDEO(1) + 0x21, 0xaa);
    g_assert_cmphex(qtest_readl(qts, VIDEO(1) + 0x20), ==, 0x1122aa44);
    g_assert_cmphex(qtest_readw(qts, VIDEO(1) + 0x22), ==, 0x1122);
    qtest_quit(qts);
}

static void video_pairs(const void *machine)
{
    QTestState *qts = start(machine);
    uint32_t t0, t1;

    for (unsigned n = 0; n < 4; n++) {
        qtest_writel(qts, PAIR(n), 0x100 + n);
        qtest_writel(qts, PAIR(n) + 4, 0x200 + n);
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readl(qts, PAIR(n)), ==, 0x100 + n);
        g_assert_cmphex(qtest_readl(qts, PAIR(n) + 4), ==, 0x200 + n);
    }
    /* The pairs sit in the audio page: its system counter still runs. */
    t0 = qtest_readl(qts, UST_LOW);
    qtest_clock_step(qts, 5 * MS);
    t1 = qtest_readl(qts, UST_LOW);
    g_assert_cmpuint(t1 - t0, >=, 5000);
    qtest_quit(qts);
}

#define FIELD_NS 16683333LL
#define PAL_FIELD_NS 20000000LL
#define ST_FIELD 2u

/* A started channel raises its Cobalt entry each field until status is read. */
static void video_fields(const void *machine)
{
    QTestState *qts = start(machine);
    uint32_t stamp;

    qtest_irq_intercept_in(qts, "/machine/cobalt");
    for (unsigned n = 0; n < 4; n++) {
        qtest_writel(qts, VIDEO(n) + 0x00, n < 2 ? 3 : 0x1003);
    }
    qtest_clock_step(qts, FIELD_NS - 1000);
    for (unsigned n = 0; n < 4; n++) {
        g_assert_false(qtest_get_irq(qts, 16 + n));
    }
    qtest_clock_step(qts, 2000);
    for (unsigned n = 0; n < 4; n++) {
        g_assert_true(qtest_get_irq(qts, 16 + n));
        /* The pairs run inputs first. */
        g_assert_cmpuint(qtest_readl(qts, PAIR((n + 2) % 4) + 4), ==, 2);
        stamp = qtest_readl(qts, PAIR((n + 2) % 4));
        g_assert_cmpuint(stamp, >=, FIELD_NS / 1000 - 1);
        g_assert_cmpuint(stamp, <=, FIELD_NS / 1000 + 2);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x08) & ST_FIELD, ==,
                        ST_FIELD);
        g_assert_false(qtest_get_irq(qts, 16 + n));
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x08), ==, 0);
    }
    /* Stop: no more fields and the line stays low. */
    qtest_writel(qts, VIDEO(2), 0);
    qtest_clock_step(qts, 3 * FIELD_NS);
    g_assert_false(qtest_get_irq(qts, 18));
    g_assert_cmphex(qtest_readl(qts, VIDEO(2) + 0x08), ==, 0);
    g_assert_true(qtest_get_irq(qts, 16));
    qtest_quit(qts);
}

/* Registers 8 to 11 of output n as the driver writes them for 525 or 625. */
static void out_timing(QTestState *qts, unsigned n, bool pal)
{
    qtest_writel(qts, VIDEO(n) + 0x40, pal ? 0xb4090 : 0xb408a);
    qtest_writel(qts, VIDEO(n) + 0x48, pal ? 0xb4090 : 0xb408a);
    qtest_writel(qts, VIDEO(n) + 0x50, pal ? 0x248016 : 0x23f806);
    qtest_writel(qts, VIDEO(n) + 0x58, pal ? 0x248017 : 0x33f407);
}

/* The field interval follows the timing the channel's output holds. */
static void video_field_period(const void *machine)
{
    QTestState *qts = start(machine);
    uint32_t stamp;

    qtest_irq_intercept_in(qts, "/machine/cobalt");
    out_timing(qts, 0, true);
    out_timing(qts, 1, false);
    for (unsigned n = 0; n < 3; n++) {
        qtest_writel(qts, VIDEO(n) + 0x00, n < 2 ? 3 : 0x1003);
    }
    /* The 625 line output and the input that follows it are still waiting. */
    qtest_clock_step(qts, FIELD_NS + 1000);
    g_assert_true(qtest_get_irq(qts, 17));
    g_assert_false(qtest_get_irq(qts, 16));
    g_assert_false(qtest_get_irq(qts, 18));
    qtest_clock_step(qts, PAL_FIELD_NS - FIELD_NS);
    g_assert_true(qtest_get_irq(qts, 16));
    g_assert_true(qtest_get_irq(qts, 18));
    stamp = qtest_readl(qts, PAIR(2));
    g_assert_cmpuint(stamp, >=, PAL_FIELD_NS / 1000 - 1);
    g_assert_cmpuint(stamp, <=, PAL_FIELD_NS / 1000 + 2);
    /*
     * The second status read clears the in-service latch, so the next field
     * (20 ms on) raises the interrupt again.
     */
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x08) & ST_FIELD, ==, ST_FIELD);
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x08), ==, 0);
    qtest_clock_step(qts, PAL_FIELD_NS - 1000 - 1000);
    g_assert_false(qtest_get_irq(qts, 16));
    qtest_clock_step(qts, 3000);
    g_assert_true(qtest_get_irq(qts, 16));
    qtest_quit(qts);
}

/* The pointer the driver writes names the field, and the engine takes it. */
static void video_field_parity(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(3) + 0x00, 0x1003);
    qtest_writel(qts, VIDEO(3) + 0x18, 0x2000 | 4 | 2 | 1);
    qtest_clock_step(qts, FIELD_NS + 1000);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x18) & 4, ==, 0);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x08), ==,
                    ST_FIELD | 1u << 17);
    /* With none pending the parity alternates. */
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x08), ==, ST_FIELD);
    qtest_quit(qts);
}

static void video_in_service_latch(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_irq_intercept_in(qts, "/machine/cobalt");
    qtest_writel(qts, VIDEO(3), 0x1003);
    qtest_clock_step(qts, FIELD_NS + 1000);
    g_assert_true(qtest_get_irq(qts, 19));
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 8), ==, ST_FIELD);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_false(qtest_get_irq(qts, 19));
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 8), !=, 0);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 8), ==, 0);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_true(qtest_get_irq(qts, 19));
    qtest_quit(qts);
}

/* A monitor read of status shows it and leaves the line and the bits alone. */
static void video_debug_read(const void *machine)
{
    QTestState *qts = start(machine);
    g_autofree char *out = NULL;

    qtest_irq_intercept_in(qts, "/machine/cobalt");
    qtest_writel(qts, VIDEO(3), 0x1003);
    qtest_clock_step(qts, FIELD_NS + 1000);
    out = qtest_hmp(qts, "x/1wx 0xfb000008");
    g_assert_nonnull(strstr(out, "00000002"));
    g_assert_true(qtest_get_irq(qts, 19));
    qtest_clock_step(qts, FIELD_NS);
    g_assert_true(qtest_get_irq(qts, 19));
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 8), ==, ST_FIELD | 1u << 17);
    qtest_quit(qts);
}

static void video_migrate(const void *machine)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("visws-video-XXXXXX", &error);
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    uri = g_strdup_printf("unix:%s/migration.sock", dir);
    from = qtest_initf("-machine %s -nic none", (const char *)machine);
    to = qtest_initf("-machine %s -nic none -incoming defer",
                     (const char *)machine);
    qtest_irq_intercept_in(from, "/machine/cobalt");
    qtest_irq_intercept_in(to, "/machine/cobalt");
    qtest_writel(from, VIDEO(3), 0x1003);
    qtest_clock_step(from, FIELD_NS + 1000);
    g_assert_true(qtest_get_irq(from, 19));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_true(qtest_get_irq(to, 19));
    qtest_clock_step(to, FIELD_NS);
    g_assert_true(qtest_get_irq(to, 19));
    g_assert_cmphex(qtest_readl(to, VIDEO(3) + 8), ==, ST_FIELD | 1u << 17);
    g_assert_cmpuint(qtest_readl(to, PAIR(1) + 4), ==, 5);
    g_assert_false(qtest_get_irq(to, 19));
    qtest_writel(to, VIDEO(3), 0);
    qtest_clock_step(to, 3 * FIELD_NS);
    g_assert_false(qtest_get_irq(to, 19));
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

static void video_reset(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(3) + 0x18, 0x1234);
    qtest_writel(qts, PAIR(3), 0x55);
    qtest_irq_intercept_in(qts, "/machine/cobalt");
    qtest_writel(qts, VIDEO(0), 3);
    qtest_clock_step(qts, 2 * FIELD_NS);
    g_assert_true(qtest_get_irq(qts, 16));
    qtest_system_reset(qts);
    g_assert_false(qtest_get_irq(qts, 16));
    qtest_clock_step(qts, 2 * FIELD_NS);
    g_assert_false(qtest_get_irq(qts, 16));
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x18), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PAIR(3)), ==, 0);
    qtest_quit(qts);
}

/* Pixel tests: a table naming one page each for the output and the input. */
#define TABLE_OUT 0x1000000ULL
#define TABLE_IN 0x1000100ULL
#define BUF_OUT 0x1010000ULL
#define BUF_IN 0x1020000ULL

static void map_page(QTestState *qts, uint64_t table, uint64_t buf)
{
    uint32_t pfn = buf >> 12;

    qtest_memwrite(qts, table, &pfn, 4);
}

/* One 4-byte pixel in format 7, at column 7 and line 5, 8 pixels of it. */
static void out_setup(QTestState *qts, unsigned n)
{
    qtest_writel(qts, VIDEO(n) + 0x30, 1 << 12 | 8 * 4);
    qtest_writel(qts, VIDEO(n) + 0x60, 5 << 10 | 7 | 8 << 20);
    qtest_writel(qts, VIDEO(n) + 0x70, 7);
    qtest_writel(qts, VIDEO(n) + 0x18, (TABLE_OUT >> 4) | 6);
    qtest_writel(qts, VIDEO(n), 3);
}

/* The driver's input set-up: window columns 5 to 12, raster 7 to 14, line 5. */
static void in_setup(QTestState *qts, unsigned n, unsigned source)
{
    qtest_writel(qts, VIDEO(n) + 0x10, source << 4);
    qtest_writel(qts, VIDEO(n) + 0x30, 1);
    qtest_writel(qts, VIDEO(n) + 0x40, 5 | 12 << 10);
    qtest_writel(qts, VIDEO(n) + 0x50, 5 | 5 << 10);
    qtest_writel(qts, VIDEO(n) + 0x70, 7 << 8);
    qtest_writel(qts, VIDEO(n), 0x1003);
    qtest_writel(qts, VIDEO(n) + 0x18, (TABLE_IN >> 4) | 6);
}

static void video_loopback(const void *machine)
{
    QTestState *qts = start(machine);
    uint8_t pix[32], got[32] = { 0 };

    for (unsigned i = 0; i < sizeof(pix); i++) {
        pix[i] = i * 7 + 1;
    }
    map_page(qts, TABLE_OUT, BUF_OUT);
    map_page(qts, TABLE_IN, BUF_IN);
    qtest_memwrite(qts, BUF_OUT, pix, sizeof(pix));
    out_setup(qts, 0);
    qtest_clock_step(qts, FIELD_NS + 1000);
    in_setup(qts, 3, 3);
    qtest_clock_step(qts, FIELD_NS + 1000);
    qtest_memread(qts, BUF_IN, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), pix, sizeof(pix));
    /* The pointer is taken and the buffer is not written again. */
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x18) & 4, ==, 0);
    qtest_quit(qts);
}

/* A table entry that names a device window is refused, not written to. */
static void video_dma_refuses_mmio(const void *machine)
{
    QTestState *qts = start(machine);
    uint32_t pfn = VIDEO(0) >> 12;

    qtest_writel(qts, VIDEO(0), 3);
    qtest_memwrite(qts, TABLE_IN, &pfn, 4);
    in_setup(qts, 3, 2);
    qtest_writel(qts, VIDEO(3) + 0x40, 136 | 137 << 10);
    qtest_writel(qts, VIDEO(3) + 0x50, 17 | 17 << 10);
    qtest_writel(qts, VIDEO(3) + 0x18, (TABLE_IN >> 4) | 6);
    qtest_clock_step(qts, FIELD_NS + 1000);
    g_assert_cmphex(qtest_readl(qts, VIDEO(0)), ==, 3);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x18) & 4, ==, 0);
    qtest_quit(qts);
}

static void video_pattern(const void *machine)
{
    QTestState *qts = start(machine);
    /* White's chroma and luma words, then the same for the next pixel. */
    static const uint8_t white[8] = { 0, 0x80, 0, 0xeb, 0, 0x80, 0, 0xeb };
    uint8_t got[8] = { 0 };

    map_page(qts, TABLE_IN, BUF_IN);
    in_setup(qts, 3, 2);
    qtest_clock_step(qts, FIELD_NS + 1000);
    /* Line 5 is above the picture: black until line 17. */
    qtest_memread(qts, BUF_IN, got, sizeof(got));
    g_assert_cmphex(got[3], ==, 0x10);
    qtest_writel(qts, VIDEO(3) + 0x50, 17 | 17 << 10);
    qtest_writel(qts, VIDEO(3) + 0x40, 136 | 137 << 10);
    qtest_writel(qts, VIDEO(3) + 0x18, (TABLE_IN >> 4) | 6);
    qtest_clock_step(qts, FIELD_NS + 1000);
    qtest_memread(qts, BUF_IN, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), white, sizeof(white));
    qtest_quit(qts);
}

/* The scaling test's field: window 720 by 243, vertical and horizontal half. */
static void video_scaled_capture(const void *machine)
{
    QTestState *qts = start(machine);
    uint8_t got[2 * 360 * 122];

    for (unsigned i = 0; i < 22; i++) {
        uint32_t pfn = (BUF_IN >> 12) + i;

        qtest_memwrite(qts, TABLE_IN + 4 * i, &pfn, 4);
    }
    qtest_memset(qts, BUF_IN, 0xaa, 22 * 4096);
    in_setup(qts, 3, 2);
    qtest_writel(qts, VIDEO(3) + 0x30, 22);
    qtest_writel(qts, VIDEO(3) + 0x40, 136 | 855 << 10);
    qtest_writel(qts, VIDEO(3) + 0x50, 17 | 259 << 10);
    qtest_writel(qts, VIDEO(3) + 0x60, 0x8080);
    qtest_writel(qts, VIDEO(3) + 0x70, 4 << 8);
    qtest_clock_step(qts, FIELD_NS + 1000);
    qtest_memread(qts, BUF_IN, got, sizeof(got));
    /* 360 pixels of 2 bytes on 121 lines: the next byte is untouched. */
    g_assert_cmphex(got[2 * 360 * 121], ==, 0xaa);
    /* White; then the bar edge: a quarter white, three quarters yellow. */
    g_assert_cmphex(got[0], ==, 0x80);
    g_assert_cmphex(got[1], ==, 0xeb);
    g_assert_cmpuint(got[2 * 45 + 1], ==, 216);
    /* The last line is the end of the ramp. */
    g_assert_cmphex(got[2 * 360 * 121 - 1], ==, 0xeb);
    qtest_quit(qts);
}

static void video_pattern_off(const void *machine)
{
    QTestState *qts = qtest_initf("-machine %s -nic none "
        "-global sgi-video-io.x-video-in-pattern=off",
        (const char *)machine);
    uint8_t got[8] = { 0 };

    map_page(qts, TABLE_IN, BUF_IN);
    in_setup(qts, 3, 2);
    qtest_clock_step(qts, FIELD_NS + 1000);
    qtest_memread(qts, BUF_IN, got, sizeof(got));
    g_assert_cmpuint(got[3], ==, 0);
    qtest_quit(qts);
}

static void video_sink(const void *machine)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("visws-video-XXXXXX", &error);
    g_autofree char *path = NULL;
    g_autofree char *data = NULL;
    gsize len;
    QTestState *qts;
    uint32_t head[8];

    g_assert_no_error(error);
    path = g_strdup_printf("%s/out.vwf", dir);
    qts = qtest_initf("-machine %s -nic none "
        "-global sgi-video-io.x-video-out-file=%s "
        "-global sgi-video-io.x-video-out-max-fields=1",
        (const char *)machine, path);
    map_page(qts, TABLE_OUT, BUF_OUT);
    qtest_memset(qts, BUF_OUT, 0x5a, 32);
    out_setup(qts, 0);
    qtest_clock_step(qts, FIELD_NS + 1000);
    /* A second field is taken and not written. */
    qtest_writel(qts, VIDEO(0) + 0x18, (TABLE_OUT >> 4) | 6);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x18) & 4, ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &data, &len, &error));
    /* The cap is one field: a header and the 8 pixels. */
    g_assert_cmpuint(len, ==, 32 + 32);
    memcpy(head, data, sizeof(head));
    g_assert_cmphex(head[0], ==, 0x44465756);
    g_assert_cmpuint(head[3], ==, 7);
    g_assert_cmpuint(head[4], ==, 5);
    g_assert_cmpuint(head[5], ==, 8);
    g_assert_cmpuint(head[6], ==, 1);
    g_assert_cmphex((uint8_t)data[32], ==, 0x5a);
    g_unlink(path);
    g_rmdir(dir);
}

/* The output's last field travels with a migration, so the loopback works. */
static void video_migrate_loopback(const void *machine)
{
    g_autofree char *dir = g_dir_make_tmp("visws-video-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migration.sock", dir);
    uint8_t pix[32], got[32] = { 0 };
    QTestState *from = start(machine);
    QTestState *to = qtest_initf("-machine %s -nic none -incoming defer",
                                 (const char *)machine);

    memset(pix, 0x33, sizeof(pix));
    map_page(from, TABLE_OUT, BUF_OUT);
    qtest_memwrite(from, BUF_OUT, pix, sizeof(pix));
    out_setup(from, 0);
    qtest_clock_step(from, FIELD_NS + 1000);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    map_page(to, TABLE_IN, BUF_IN);
    in_setup(to, 3, 3);
    qtest_clock_step(to, FIELD_NS + 1000);
    qtest_memread(to, BUF_IN, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), pix, sizeof(pix));
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

/* The driver's byte write: start, address, register, continue, value. */
static void jack_write_reg(QTestState *qts, uint32_t chip, uint32_t reg,
                           uint32_t val)
{
    qtest_writel(qts, J_CMD, 4);
    qtest_writel(qts, J_DATA, chip);
    qtest_writel(qts, J_DATA, reg);
    qtest_writel(qts, J_CMD, 1);
    qtest_writel(qts, J_DATA, val);
    qtest_writel(qts, J_CMD, 0);
}

/* Its byte read: a register number, then a repeated start to receive. */
static uint32_t jack_read_reg(QTestState *qts, uint32_t chip, uint32_t reg)
{
    uint32_t val;

    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, chip);
    qtest_writel(qts, J_CMD, 1);
    qtest_writel(qts, J_DATA, reg);
    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, chip | 1);
    qtest_writel(qts, J_CMD, 3);
    val = qtest_readl(qts, J_DATA);
    qtest_writel(qts, J_CMD, 0);
    return val;
}

static void jack_status_idle(const void *machine)
{
    QTestState *qts = start(machine);

    /* Idle, not busy, acknowledged, no error: after every command. */
    for (unsigned cmd = 0; cmd < 8; cmd++) {
        qtest_writel(qts, J_CMD, cmd);
        g_assert_cmphex(qtest_readl(qts, J_CMD), ==, 0);
    }
    qtest_quit(qts);
}

static void jack_chips(const void *machine)
{
    QTestState *qts = start(machine);

    jack_write_reg(qts, DECODER, 0x0a, 0x80);
    jack_write_reg(qts, ENCODER, 0x63, 0x1f);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x0a), ==, 0x80);
    g_assert_cmphex(jack_read_reg(qts, ENCODER, 0x63), ==, 0x1f);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x1f), ==, 0);
    /* The expander has no register number: address, then receive. */
    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, EXPANDER | 1);
    qtest_writel(qts, J_CMD, 3);
    g_assert_cmphex(qtest_readl(qts, J_DATA), ==, 0);
    qtest_quit(qts);
}

static uint32_t jack_read_expander(QTestState *qts)
{
    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, EXPANDER | 1);
    qtest_writel(qts, J_CMD, 3);
    return qtest_readl(qts, J_DATA);
}

/* With the board: every sense pair in state 0, version 0, also after reset. */
static void jack_sd1100_on(void)
{
    QTestState *qts = qtest_init("-machine visws540,x-sd1100=on -nic none");

    g_assert_cmphex(jack_read_expander(qts), ==, 0x15);
    jack_write_reg(qts, DECODER, 0x0a, 0x80);
    qtest_system_reset(qts);
    g_assert_cmphex(jack_read_expander(qts), ==, 0x15);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x0a), ==, 0);
    qtest_quit(qts);
}

/* The option is the 540's: off by default there, absent on the 320. */
static void jack_sd1100_option(void)
{
    QTestState *qts = qtest_init("-machine visws540 -nic none");
    QDict *rsp;
    bool found[2] = { false, false };
    const char *const types[2] = { "visws320-machine", "visws540-machine" };

    g_assert_cmphex(jack_read_expander(qts), ==, 0);
    for (unsigned i = 0; i < 2; i++) {
        rsp = qtest_qmp(qts, "{'execute': 'qom-list-properties',"
                        " 'arguments': {'typename': %s}}", types[i]);
        QList *props = qdict_get_qlist(rsp, "return");

        for (const QListEntry *e = qlist_first(props); e; e = qlist_next(e)) {
            QDict *prop = qobject_to(QDict, qlist_entry_obj(e));

            found[i] |= !strcmp(qdict_get_str(prop, "name"), "x-sd1100");
        }
        qobject_unref(rsp);
    }
    g_assert_false(found[0]);
    g_assert_true(found[1]);
    qtest_quit(qts);
}

static void jack_words_and_reset(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, JACK, 0x80);
    qtest_writel(qts, JACK + 0x1c, 0xdeadbeef);
    g_assert_cmphex(qtest_readl(qts, JACK), ==, 0x80);
    g_assert_cmphex(qtest_readl(qts, JACK + 0x1c), ==, 0xdeadbeef);
    jack_write_reg(qts, DECODER, 0x03, 0x23);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, JACK), ==, 0);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x03), ==, 0);
    /* Past the window nothing is decoded. */
    g_assert_cmphex(qtest_readl(qts, JACK + 0x20), ==, 0xffffffff);
    qtest_quit(qts);
}

static void link_window(const void *machine)
{
    QTestState *qts = start(machine);

    /* The PROM's read of the top nibble: all zero until written. */
    g_assert_cmphex(qtest_readl(qts, LINK), ==, 0);
    /* The driver's start-up writes, to link control, mask and contexts. */
    qtest_writel(qts, LINK + 0x10, 0x80000000);
    qtest_writel(qts, LINK + 0x128, 0x7f0f6003);
    qtest_writel(qts, LINK + 0x200, 0xb);
    qtest_writel(qts, LINK + 0xffc, 0x55aa);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x10), ==, 0x80000000);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x128), ==, 0x7f0f6003);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x200), ==, 0xb);
    g_assert_cmphex(qtest_readl(qts, LINK + 0xffc), ==, 0x55aa);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x1000), ==, 0xffffffff);
    qtest_quit(qts);
}

static uint32_t phy_read(QTestState *qts, uint32_t reg)
{
    uint32_t v;

    qtest_writel(qts, L_PHY, PHY_RD_REQ | reg << 8);
    v = qtest_readl(qts, L_PHY);
    g_assert_cmphex(v & PHY_RD_DONE, ==, PHY_RD_DONE);
    g_assert_cmphex(v & (PHY_RD_REQ | PHY_WR_REQ), ==, 0);
    return v >> 16 & 0xff;
}

static void link_phy_control(const void *machine)
{
    QTestState *qts = start(machine);

    /* A write request reads back idle, so the driver's poll ends. */
    qtest_writel(qts, L_PHY, PHY_WR_REQ | 1 << 8 | 0x3f);
    g_assert_cmphex(qtest_readl(qts, L_PHY) &
                    (PHY_RD_REQ | PHY_WR_REQ | PHY_RD_DONE), ==, 0);
    qtest_writel(qts, L_PHY, PHY_WR_REQ | 5 << 8 | 0xa5);
    g_assert_cmphex(phy_read(qts, 1), ==, 0x3f);
    g_assert_cmphex(phy_read(qts, 5), ==, 0xa5);
    g_assert_cmphex(phy_read(qts, 2), ==, 0);
    qtest_quit(qts);
}

static void link_irq_and_reset(const void *machine)
{
    QTestState *qts = start(machine);

    /* Cobalt entry 20 stays low even with the driver's mask written. */
    qtest_irq_intercept_in(qts, "/machine/cobalt");
    qtest_writel(qts, LINK + 0x128, 0x7f0f6003);
    qtest_writel(qts, LINK + 0x100, 0xffffffff);
    g_assert_false(qtest_get_irq(qts, 20));
    qtest_writel(qts, L_PHY, PHY_WR_REQ | 3 << 8 | 9);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x128), ==, 0);
    g_assert_cmphex(phy_read(qts, 3), ==, 0);
    qtest_quit(qts);
}

static void add(const char *name, void (*fn)(const void *))
{
    static const char *const machines[] = { "visws320", "visws540" };

    for (unsigned i = 0; i < G_N_ELEMENTS(machines); i++) {
        g_autofree char *path = g_strdup_printf("/sgi-visws-io/%s/%s",
                                                machines[i], name);

        qtest_add_data_func(path, machines[i], fn);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add("video-registers", video_registers);
    add("video-byte-lanes", video_byte_lanes);
    add("video-pairs", video_pairs);
    add("video-fields", video_fields);
    add("video-field-period", video_field_period);
    add("video-field-parity", video_field_parity);
    add("video-in-service-latch", video_in_service_latch);
    add("video-debug-read", video_debug_read);
    add("video-migrate", video_migrate);
    add("video-reset", video_reset);
    add("video-loopback", video_loopback);
    add("video-dma-refuses-mmio", video_dma_refuses_mmio);
    add("video-pattern", video_pattern);
    add("video-pattern-off", video_pattern_off);
    add("video-scaled-capture", video_scaled_capture);
    add("video-sink", video_sink);
    add("video-migrate-loopback", video_migrate_loopback);
    add("jack-status-idle", jack_status_idle);
    add("jack-chips", jack_chips);
    add("jack-words-and-reset", jack_words_and_reset);
    qtest_add_func("/sgi-visws-io/visws540/jack-sd1100-on", jack_sd1100_on);
    qtest_add_func("/sgi-visws-io/visws540/jack-sd1100-option",
                   jack_sd1100_option);
    add("link-window", link_window);
    add("link-phy-control", link_phy_control);
    add("link-irq-and-reset", link_irq_and_reset);
    return g_test_run();
}
