/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Register, timing and DMA tests for MACE revision 2 video. */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"

#define MACE        0x1f000000ULL
#define VIN1        (MACE + 0x100000)
#define VIN2        (MACE + 0x180000)
#define VOUT        (MACE + 0x200000)
#define TIMER_IN1   (MACE + 0x340038)
#define IN_PRIMARY  (3 | 0 << 2 | 2 << 10)
#define TIMER_OUT   (MACE + 0x340048)

#define CONTROL     0x00
#define STATUS      0x08
#define CONFIG      0x10
#define NEXT_DESC   0x18
#define LINE_WIDTH  0x28        /* FIELD_SIZE on the output */
#define HCLIP_ODD   0x30        /* HPAD_ODD on the output */
#define VCLIP_ODD   0x38        /* VPAD_ODD */
#define ALPHA_ODD   0x40        /* HPAD_EVEN */
#define HCLIP_EVEN  0x48        /* VPAD_EVEN */
#define VCLIP_EVEN  0x50
#define FLD_OFFSET  0x20
#define ALPHA_EVEN  0x58        /* VHW_CFG */
#define DMA_DESC    0x80

#define I2C_CONTROL (MACE + 0x330010)
#define I2C_DATA    (MACE + 0x330018)
#define I2C_NACK    0x20
#define ENCODER     0x88
#define DECODER     0x48
#define CAMERA      0x56
#define EXPANDER    0x70

#define CAUSE_VSYNC     0x002
#define CAUSE_DONE      0x004
#define CAUSE_LOST      0x008
#define CAUSE_BUFFER    0x010
#define CAUSE_H_OVER    0x020
#define CAUSE_V_OVER    0x040
#define CAUSE_MEMORY    0x100
#define SYNC_PRESENT    0x400

/* The words the IRIX driver writes for the 525-line standard. */
#define DRIVER_VIN_CONFIG   0x100e3
#define DRIVER_VOUT_CONFIG  0x980e35
#define HPAD                0xb40446b043ULL
#define VPAD_ODD            0x410540c10ULL
#define VPAD_EVEN           0x410640c10ULL
/* And for the 625-line one. */
#define HPAD_PAL            0xb40476bc46ULL
#define VPAD_PAL_ODD        0x55374d415ULL
#define VPAD_PAL_EVEN       0x59384d816ULL

/* Free running: channel and genlock reset released, port E and F YUV. */
#define OUT_YUV8    (1 | 2 << 1 | 2 << 3 | 1 << 5 | 2 << 14)
#define OUT_RGBA    (1 | 2 << 1 | 2 << 3 | 1 << 5 | 0 << 14)
/* Channel and D1 decoder running, source port E looped back. */
#define IN_YUV8     (3 | 2 << 2 | 2 << 10)
#define IN_INTERLEAVED (1 << 16)
#define IN_RGBA     (3 | 2 << 2 | 0 << 10)

#define RAM_DMA     0x40000000ULL
#define TABLE_IN    0x1000
#define TABLE_OUT   0x2000
#define BUF_IN      0x100000
#define BUF_OUT     0x200000

#define IMAGE_X     138
#define IMAGE_Y     17

static void sink_wait(QTestState *qts);

typedef struct Video {
    QTestState *qts;
    char *dir;
    char *ram;
    int fd;
} Video;

/* 858 pixels a line at 13.5 MHz. */
static int64_t lines_ns(unsigned lines)
{
    return (int64_t)lines * 858 * 2000 / 27;
}

static Video video_start(const char *extra)
{
    Video t = { 0 };

    t.dir = g_dir_make_tmp("mace-video-XXXXXX", NULL);
    g_assert_nonnull(t.dir);
    t.ram = g_build_filename(t.dir, "ram", NULL);
    t.fd = g_open(t.ram, O_CREAT | O_EXCL | O_RDWR, 0600);
    g_assert_cmpint(t.fd, >=, 0);
    g_assert_cmpint(ftruncate(t.fd, 4 << 20), ==, 0);
    t.qts = qtest_initf("-M none -cpu R10000 -nodefaults "
        "-object memory-backend-file,id=ram,size=4M,mem-path=%s,share=on "
        "-device sgi-mace,id=mace,ram=/objects/ram/ram[0] %s",
        t.ram, extra);
    qtest_sysbus_mmio_map(t.qts, "/machine/peripheral/mace", 0, MACE);
    qtest_irq_intercept_out_named(t.qts, "/machine/peripheral/mace", "crime");
    return t;
}

static void video_stop(Video *t)
{
    qtest_quit(t->qts);
    close(t->fd);
    g_assert_cmpint(unlink(t->ram), ==, 0);
    g_assert_cmpint(rmdir(t->dir), ==, 0);
    g_free(t->ram);
    g_free(t->dir);
}

static void wr(Video *t, uint64_t addr, uint64_t value)
{
    qtest_writeq(t->qts, addr, value);
}

static uint64_t rd(Video *t, uint64_t addr)
{
    return qtest_readq(t->qts, addr);
}

static void ram_write(Video *t, unsigned offset, const void *data, size_t len)
{
    g_assert_cmpint(pwrite(t->fd, data, len, offset), ==, len);
}

static void ram_read(Video *t, unsigned offset, void *data, size_t len)
{
    g_assert_cmpint(pread(t->fd, data, len, offset), ==, len);
}

/* A descriptor table whose first page is @buffer. */
static void table(Video *t, unsigned offset, unsigned buffer)
{
    uint8_t words[64] = { 0 };

    if (buffer) {
        stw_be_p(words, (RAM_DMA + buffer) >> 16);
    }
    ram_write(t, offset, words, sizeof(words));
}

static void output_raster(Video *t)
{
    wr(t, VOUT + HCLIP_ODD, HPAD);
    wr(t, VOUT + ALPHA_ODD, HPAD);
    wr(t, VOUT + VCLIP_ODD, VPAD_ODD);
    wr(t, VOUT + HCLIP_EVEN, VPAD_EVEN);
}

/* Clip both fields to the @w by @h pixels at the output's image origin. */
static void input_clip(Video *t, unsigned w, unsigned h, unsigned bytes)
{
    uint64_t hclip = (IMAGE_X - 2) | (uint64_t)(IMAGE_X - 2 + w - 1) << 10;
    uint64_t vclip = IMAGE_Y | (uint64_t)(IMAGE_Y + h - 1) << 20;

    wr(t, VIN1 + LINE_WIDTH, bytes);
    wr(t, VIN1 + HCLIP_ODD, hclip);
    wr(t, VIN1 + HCLIP_EVEN, hclip);
    wr(t, VIN1 + VCLIP_ODD, vclip);
    wr(t, VIN1 + VCLIP_EVEN, vclip);
}

/*
 * Run output and looped-back input, and queue a buffer each for the even
 * field, which starts 262 lines later.
 */
static void loop_back(Video *t, uint64_t out_config, uint64_t in_config,
                      unsigned lines, unsigned bytes)
{
    output_raster(t);
    wr(t, VOUT + LINE_WIDTH, lines << 12 | bytes);
    wr(t, VOUT + CONFIG, out_config);
    wr(t, VIN1 + CONFIG, in_config);
    table(t, TABLE_OUT, BUF_OUT);
    wr(t, VOUT + NEXT_DESC, (RAM_DMA + TABLE_OUT) | 4 | 1);
    wr(t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    wr(t, VOUT + CONTROL, 1 | CAUSE_DONE);
    wr(t, VIN1 + CONTROL, 1 | CAUSE_DONE);
}

static void test_registers(void)
{
    Video t = video_start("");

    for (unsigned i = 0; i < 3; i++) {
        uint64_t base = VIN1 + i * 0x80000;

        g_assert_cmphex(rd(&t, base + CONTROL), ==, 0);
        g_assert_cmphex(rd(&t, base + STATUS), ==, 0);
        wr(&t, base + STATUS, UINT64_MAX);
        g_assert_cmphex(rd(&t, base + STATUS), ==, 0);
        wr(&t, base + DMA_DESC + 56, 0x1122334455667788ULL);
        g_assert_cmphex(rd(&t, base + DMA_DESC + 56), ==,
                        0x1122334455667788ULL);
    }
    /* The driver sets the enables in the same store as the rest. */
    wr(&t, VIN1 + CONFIG, DRIVER_VIN_CONFIG);
    g_assert_cmphex(rd(&t, VIN1 + CONFIG), ==, DRIVER_VIN_CONFIG);
    wr(&t, VOUT + CONFIG, DRIVER_VOUT_CONFIG);
    g_assert_cmphex(rd(&t, VOUT + CONFIG), ==, DRIVER_VOUT_CONFIG);
    /* The revision field is read-only and reports 1. */
    g_assert_cmphex(rd(&t, VOUT + ALPHA_EVEN), ==, 1ULL << 32);
    wr(&t, VOUT + ALPHA_EVEN, UINT64_MAX);
    g_assert_cmphex(rd(&t, VOUT + ALPHA_EVEN), ==, 1ULL << 32 | 0x7fffff);
    qtest_qmp_assert_success(t.qts, "{ 'execute': 'system_reset' }");
    g_assert_cmphex(rd(&t, VOUT + CONFIG), ==, 0);
    g_assert_cmphex(rd(&t, VIN1 + DMA_DESC + 56), ==, 0);
    video_stop(&t);
}

static void test_output_fields(void)
{
    Video t = video_start("");
    uint64_t first, later;

    output_raster(&t);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    /* Start of field zero is the enable itself. */
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, CAUSE_VSYNC);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, 0);
    wr(&t, VOUT + CONTROL, CAUSE_VSYNC);
    g_assert_false(qtest_get_irq(t.qts, 2));
    qtest_clock_step(t.qts, lines_ns(262) - 1);
    g_assert_false(qtest_get_irq(t.qts, 2));
    qtest_clock_step(t.qts, 2);
    g_assert_true(qtest_get_irq(t.qts, 2));
    g_assert_false(qtest_get_irq(t.qts, 0));
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, CAUSE_VSYNC);
    g_assert_false(qtest_get_irq(t.qts, 2));

    /*
     * MSC high, its low bit the field in progress; UST low, at start of
     * field.  The 32-bit halves are the same, high word first.
     */
    first = rd(&t, TIMER_OUT);
    g_assert_cmphex(first >> 32 & 1, ==, 1);
    g_assert_cmpuint((uint32_t)first, ==, lines_ns(262) / 960);
    g_assert_cmphex(qtest_readl(t.qts, TIMER_OUT), ==, first >> 32);
    g_assert_cmphex(qtest_readl(t.qts, TIMER_OUT + 4), ==, (uint32_t)first);
    wr(&t, VOUT + CONTROL, 0);
    /* Fields counted over a second without any interrupt: 30 frames. */
    qtest_clock_step(t.qts, lines_ns(30 * 525));
    later = rd(&t, TIMER_OUT);
    g_assert_cmpuint((later >> 32) - (first >> 32), ==, 60);
    wr(&t, TIMER_OUT, 0x1234567800000000ULL);
    g_assert_cmphex(rd(&t, TIMER_OUT), ==, 0x1234567800000000ULL);
    qtest_writel(t.qts, TIMER_OUT + 4, 0x9abcdef0);
    g_assert_cmphex(rd(&t, TIMER_OUT), ==, 0x123456789abcdef0ULL);
    g_assert_cmphex(rd(&t, TIMER_IN1), ==, 0);
    video_stop(&t);
}

/*
 * A channel reset does not stop the media counter: the signal has not gone.
 * IRIX resets the input just before it starts, and counts from there.
 */
static void test_count_after_reset(void)
{
    Video t = video_start("-global sgi-mace.video-in-primary=pattern");
    uint32_t before, after;

    /* VHW_CFG releases the first input port. */
    wr(&t, VOUT + ALPHA_EVEN, 1);
    wr(&t, VIN1 + CONFIG, IN_PRIMARY);
    qtest_clock_step(t.qts, lines_ns(2 * 525 + 100));
    before = rd(&t, TIMER_IN1) >> 32;
    wr(&t, VIN1 + CONFIG, 0);
    wr(&t, VIN1 + CONFIG, IN_PRIMARY);
    qtest_clock_step(t.qts, lines_ns(262));
    after = rd(&t, TIMER_IN1) >> 32;
    g_assert_cmpuint(after, ==, before + 1);
    video_stop(&t);
}

static void test_loopback_yuv(void)
{
    Video t = video_start("");
    uint8_t out[32], in[40];

    /* U Y V Y with flat chroma, which the filters leave alone. */
    for (unsigned i = 0; i < sizeof(out); i += 4) {
        out[i] = 0x50;
        out[i + 1] = 0x20 + i;
        out[i + 2] = 0xc0;
        out[i + 3] = 0x21 + i;
    }
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    memset(in, 0xee, sizeof(in));
    ram_write(&t, BUF_IN, in, sizeof(in));
    input_clip(&t, 8, 2, 16);
    loop_back(&t, OUT_YUV8, IN_YUV8, 2, 16);

    /* DMA on with nothing waiting: the descriptor is taken at once. */
    g_assert_cmphex(rd(&t, VIN1 + NEXT_DESC) & 4, ==, 0);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y));
    /* Start of the even field: taken, and in progress. */
    g_assert_cmphex(rd(&t, VIN1 + NEXT_DESC) & 4, ==, 0);
    g_assert_cmphex(rd(&t, VIN1 + STATUS), ==,
                    CAUSE_VSYNC | SYNC_PRESENT | 1);
    g_assert_cmphex(rd(&t, VIN1 + DMA_DESC) >> 48, ==,
                    (RAM_DMA + BUF_IN) >> 16);
    g_assert_false(qtest_get_irq(t.qts, 0));
    ram_read(&t, BUF_IN, in, sizeof(in));
    g_assert_cmphex(in[0], ==, 0xee);

    qtest_clock_step(t.qts, lines_ns(3));
    g_assert_true(qtest_get_irq(t.qts, 0));
    g_assert_true(qtest_get_irq(t.qts, 2));
    g_assert_cmphex(rd(&t, VIN1 + STATUS), ==, CAUSE_DONE | SYNC_PRESENT);
    ram_read(&t, BUF_IN, in, sizeof(in));
    g_assert_cmpmem(in, 32, out, 32);
    g_assert_cmphex(in[32], ==, 0xee);
    video_stop(&t);
}

/* Both directions through the RGB conversions of the specification. */
static void test_loopback_rgba(void)
{
    Video t = video_start("");
    uint8_t out[32], in[32], expect[4];

    for (unsigned i = 0; i < sizeof(out); i += 4) {
        stl_be_p(out + i, 0xc86432aa);      /* R 200, G 100, B 50 */
    }
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 8, 1, 32);
    wr(&t, VIN1 + ALPHA_EVEN, 0x7f);
    loop_back(&t, OUT_RGBA, IN_RGBA, 1, 32);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    ram_read(&t, BUF_IN, in, sizeof(in));
    /* Y 123, U 91, V 176 and back. */
    expect[0] = 201;
    expect[1] = 100;
    expect[2] = 50;
    expect[3] = 0x7f;
    for (unsigned i = 0; i < sizeof(in); i += 4) {
        g_assert_cmpmem(in + i, 4, expect, 4);
    }
    video_stop(&t);
}

/* The odd pixel takes the mean of the two chroma samples, rounded down. */
static void test_chroma_upsample(void)
{
    Video t = video_start("");
    static const uint8_t out[8] = {
        100, 128, 128, 128, 103, 128, 128, 128,
    };
    uint8_t in[16];

    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 4, 1, 16);
    loop_back(&t, OUT_YUV8, IN_RGBA, 1, 8);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    ram_read(&t, BUF_IN, in, sizeof(in));
    /* U 101, not 102: blue reads 76, not 78. */
    g_assert_cmphex((uint32_t)ldl_be_p(in + 4), ==, 0x828d4c00);
    video_stop(&t);
}

static void test_empty_descriptor(void)
{
    Video t = video_start("");

    table(&t, TABLE_IN, 0);
    input_clip(&t, 8, 1, 16);
    loop_back(&t, OUT_YUV8, IN_YUV8, 1, 16);
    wr(&t, VIN1 + CONTROL, 1 | CAUSE_BUFFER);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    g_assert_true(qtest_get_irq(t.qts, 0));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & (CAUSE_BUFFER | CAUSE_DONE), ==,
                    CAUSE_BUFFER);
    video_stop(&t);
}

static void test_lost_sync(void)
{
    Video t = video_start("");

    output_raster(&t);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    wr(&t, VIN1 + CONFIG, IN_YUV8);
    g_assert_cmphex(rd(&t, VIN1 + STATUS), ==, CAUSE_VSYNC | SYNC_PRESENT);
    wr(&t, VIN1 + CONTROL, CAUSE_LOST);
    wr(&t, VOUT + CONFIG, 0);
    g_assert_true(qtest_get_irq(t.qts, 0));
    g_assert_cmphex(rd(&t, VIN1 + STATUS), ==, CAUSE_LOST);
    /* Nothing drives a D1 port, so selecting one finds no sync. */
    wr(&t, VOUT + ALPHA_EVEN, 0xf);
    wr(&t, VIN1 + CONFIG, 3);
    qtest_clock_step(t.qts, lines_ns(525));
    g_assert_cmphex(rd(&t, VIN1 + STATUS), ==, 0);
    video_stop(&t);
}

static void test_migration(void)
{
    Video from = video_start("");
    Video to = video_start("-incoming defer");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    int64_t now = lines_ns(262 + IMAGE_Y);
    uint8_t out[16], in[16];

    memset(out, 0x55, sizeof(out));
    ram_write(&from, BUF_OUT, out, sizeof(out));
    table(&from, TABLE_IN, BUF_IN);
    input_clip(&from, 8, 1, 16);
    loop_back(&from, OUT_YUV8, IN_YUV8, 1, 16);
    qtest_clock_step(from.qts, now);
    /* The RAM is the source's; the buffer it was mid-way to is not. */
    ram_write(&to, BUF_OUT, out, sizeof(out));
    qtest_clock_set(to.qts, now);
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    qtest_clock_step(to.qts, lines_ns(3));
    g_assert_true(qtest_get_irq(to.qts, 0));
    ram_read(&to, BUF_IN, in, sizeof(in));
    g_assert_cmpmem(in, sizeof(in), out, sizeof(out));
    video_stop(&to);
    video_stop(&from);
}

static void test_debug_read(void)
{
    Video t = video_start("");
    g_autofree char *seen = NULL, *physical = NULL;

    output_raster(&t);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    wr(&t, VIN1 + CONFIG, IN_YUV8);
    wr(&t, VIN1 + CONTROL, CAUSE_VSYNC);
    qtest_clock_step(t.qts, lines_ns(525));
    g_assert_true(qtest_get_irq(t.qts, 0));
    /* Reading the status as a debugger does must not acknowledge it. */
    seen = qtest_hmp(t.qts, "x /1gx 0x%" PRIx64,
                     (uint64_t)(0xffffffffa0000000ULL + VIN1 + STATUS));
    g_assert_nonnull(strstr(seen, ": 0x"));
    physical = qtest_hmp(t.qts, "xp /1gx 0x%" PRIx64,
                         (uint64_t)(VIN1 + STATUS));
    g_assert_nonnull(strstr(physical, ": 0x"));
    g_assert_true(qtest_get_irq(t.qts, 0));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_VSYNC, ==, CAUSE_VSYNC);
    video_stop(&t);
}

/* A free-running output of 12 pixels by 2 lines: a field lasts under 2 us. */
static void tiny_output(Video *t)
{
    uint64_t hpad = 1ULL << 20 | 5 << 10;
    uint64_t vpad = 1 << 20 | 1 << 10;

    wr(t, VOUT + HCLIP_ODD, hpad);
    wr(t, VOUT + ALPHA_ODD, hpad);
    wr(t, VOUT + VCLIP_ODD, vpad);
    wr(t, VOUT + HCLIP_EVEN, vpad);
    wr(t, VOUT + CONFIG, OUT_YUV8);
}

/* An input buffer too wide for its signal is taken once a wider one is back. */
static void test_refused_input(void)
{
    Video t = video_start("");

    tiny_output(&t);
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 8, 1, 16);
    wr(&t, VIN1 + CONFIG, IN_YUV8);
    wr(&t, VIN1 + CONTROL, 1);
    wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    qtest_clock_step(t.qts, lines_ns(1));
    g_assert_cmphex(rd(&t, VIN1 + NEXT_DESC) & 4, ==, 4);
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_H_OVER, ==, CAUSE_H_OVER);

    /* Only the output is written: the input's signal goes and returns. */
    wr(&t, VOUT + CONFIG, 0);
    output_raster(&t);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    qtest_clock_step(t.qts, lines_ns(525));
    g_assert_cmphex(rd(&t, VIN1 + NEXT_DESC) & 4, ==, 0);
    video_stop(&t);
}

/* A buffer no field can take must not run the timer every tiny field. */
static void test_refused_raster(void)
{
    Video t = video_start("");
    int64_t before, after;

    tiny_output(&t);
    table(&t, TABLE_OUT, BUF_OUT);
    wr(&t, VOUT + CONTROL, 1);
    wr(&t, VOUT + NEXT_DESC, (RAM_DMA + TABLE_OUT) | 4 | 1);
    before = qtest_clock_step(t.qts, lines_ns(1));
    /* A compare a millisecond out is then the next thing to happen. */
    wr(&t, MACE + 0x340008, (uint32_t)(rd(&t, MACE + 0x340000) + 1000));
    after = qtest_clock_step_next(t.qts);
    g_assert_cmpint(after - before, >, 10000);
    g_assert_cmphex(rd(&t, VOUT + NEXT_DESC) & 4, ==, 4);

    /* One line of four pixels fits, and is taken. */
    wr(&t, VOUT + LINE_WIDTH, 1 << 12 | 8);
    qtest_clock_step(t.qts, lines_ns(1));
    g_assert_cmphex(rd(&t, VOUT + NEXT_DESC) & 4, ==, 0);
    g_assert_cmphex(rd(&t, VOUT + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
    video_stop(&t);
}

static void stale_fields_hung(int signum)
{
    static const char msg[] = "the load walked every stale field\n";

    (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
    abort();    /* libqtest then kills the QEMUs */
}

/*
 * A refused channel is saved with the field count of hours ago. Loading it
 * must not walk every field since, which here would outlast the test.
 */
static void test_migration_stale_fields(void)
{
    Video from = video_start("");
    Video to = video_start("-incoming defer");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    int64_t later = 10000 * 1000000000LL;
    struct sigaction hung = { .sa_handler = stale_fields_hung };

    tiny_output(&from);
    table(&from, TABLE_OUT, BUF_OUT);
    wr(&from, VOUT + CONTROL, 1);
    wr(&from, VOUT + NEXT_DESC, (RAM_DMA + TABLE_OUT) | 4 | 1);
    qtest_clock_step(from.qts, lines_ns(1));
    qtest_clock_set(from.qts, later);
    qtest_clock_set(to.qts, later);
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    /* Nothing else times out a QEMU busy loading. */
    sigaction(SIGALRM, &hung, NULL);
    alarm(60);
    sgi_migrate_stopped(from.qts, uri);
    sgi_migrate_resume(to.qts);
    /* Skipped fields are still counted. */
    g_assert_cmpuint(rd(&to, TIMER_OUT) >> 32, ==, rd(&from, TIMER_OUT) >> 32);
    alarm(0);
    video_stop(&to);
    video_stop(&from);
}

/* Saving must not write RAM that has already been sent. */
static void test_migration_due_field(void)
{
    Video from = video_start("");
    Video to = video_start("-incoming defer");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    int64_t now = lines_ns(262 + IMAGE_Y);
    uint8_t out[16], in[16], clear[16] = { 0 };

    memset(out, 0x55, sizeof(out));
    ram_write(&from, BUF_OUT, out, sizeof(out));
    table(&from, TABLE_IN, BUF_IN);
    input_clip(&from, 8, 1, 16);
    loop_back(&from, OUT_YUV8, IN_YUV8, 1, 16);
    qtest_clock_step(from.qts, now);
    /* A stopped machine's timers do not run: the field is left due. */
    qtest_qmp_assert_success(from.qts, "{'execute':'stop'}");
    qtest_clock_step(from.qts, lines_ns(3));

    ram_write(&to, BUF_OUT, out, sizeof(out));
    qtest_clock_set(to.qts, now + lines_ns(3));
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    g_assert_false(qtest_get_irq(from.qts, 0));
    ram_read(&from, BUF_IN, in, sizeof(in));
    g_assert_cmpmem(in, sizeof(in), clear, sizeof(clear));

    sgi_migrate_resume(to.qts);
    qtest_clock_step(to.qts, lines_ns(1));
    g_assert_true(qtest_get_irq(to.qts, 0));
    ram_read(&to, BUF_IN, in, sizeof(in));
    g_assert_cmpmem(in, sizeof(in), out, sizeof(out));
    video_stop(&to);
    video_stop(&from);
}

/*
 * A field in flight is dropped by disabling the DMA, a reset or losing the
 * signal before its last line passes, and is complete once it has.
 */
static void test_field_cut(gconstpointer opaque)
{
    enum { DISABLE, RESET, SIGNAL_LOSS };
    unsigned action = GPOINTER_TO_UINT(opaque) / 2;
    bool passed = GPOINTER_TO_UINT(opaque) % 2;
    Video t = video_start("");
    /* The even field starts at line 262; its picture is one line. */
    int64_t last = lines_ns(262) + lines_ns(IMAGE_Y + 1);
    uint8_t out[16], in[16], want[16] = { 0 };
    uint64_t causes = passed && action != RESET ? CAUSE_DONE : 0;

    memset(out, 0x55, sizeof(out));
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 8, 1, 16);
    loop_back(&t, OUT_YUV8, IN_YUV8, 1, 16);
    qtest_clock_set(t.qts, passed ? last : last - 1);
    if (action == DISABLE) {
        wr(&t, VIN1 + CONTROL, 0);
    } else if (action == RESET) {
        qtest_qmp_assert_success(t.qts, "{ 'execute': 'system_reset' }");
        qtest_qmp_eventwait(t.qts, "RESET");
    } else {
        /* The looped-back output is the input's signal. */
        wr(&t, VOUT + CONFIG, 0);
        causes |= CAUSE_LOST;
    }
    qtest_clock_step(t.qts, lines_ns(525));
    if (passed) {
        memcpy(want, out, sizeof(want));
    }
    ram_read(&t, BUF_IN, in, sizeof(in));
    g_assert_cmpmem(in, sizeof(in), want, sizeof(want));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & (CAUSE_DONE | CAUSE_LOST), ==,
                    causes);
    video_stop(&t);
}

/* Both inputs capture at once, each its own signal into its own buffer. */
static void test_both_inputs(void)
{
    Video t = video_start("-global sgi-mace.video-in-primary=pattern");
    unsigned table2 = 0x3000, buf2 = 0x300000;
    uint64_t hclip = (IMAGE_X - 2) | (uint64_t)(IMAGE_X - 2 + 7) << 10;
    uint64_t vclip = IMAGE_Y | (uint64_t)IMAGE_Y << 20;
    uint8_t out[16], in[16], white[16];

    memset(out, 0x55, sizeof(out));
    for (unsigned i = 0; i < sizeof(white); i += 4) {
        stl_be_p(white + i, 0x80eb80eb);
    }
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    table(&t, table2, buf2);
    input_clip(&t, 8, 1, 16);
    loop_back(&t, OUT_YUV8, IN_YUV8, 1, 16);
    wr(&t, VOUT + ALPHA_EVEN, 1);    /* release the AB port */
    wr(&t, VIN2 + LINE_WIDTH, 16);
    wr(&t, VIN2 + HCLIP_ODD, hclip);
    wr(&t, VIN2 + HCLIP_EVEN, hclip);
    wr(&t, VIN2 + VCLIP_ODD, vclip);
    wr(&t, VIN2 + VCLIP_EVEN, vclip);
    wr(&t, VIN2 + CONFIG, IN_PRIMARY);
    wr(&t, VIN2 + NEXT_DESC, (RAM_DMA + table2) | 4 | 3);
    wr(&t, VIN2 + CONTROL, 1 | CAUSE_DONE);
    /* The next field is the even one, so the count wraps from odd to odd. */
    wr(&t, TIMER_IN1, 0xffffffffULL << 32);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    g_assert_cmpuint(rd(&t, TIMER_IN1) >> 32, ==, 1);
    g_assert_true(qtest_get_irq(t.qts, 0));
    g_assert_true(qtest_get_irq(t.qts, 1));
    ram_read(&t, BUF_IN, in, sizeof(in));
    g_assert_cmpmem(in, sizeof(in), out, sizeof(out));
    ram_read(&t, buf2, in, sizeof(in));
    g_assert_cmpmem(in, sizeof(in), white, sizeof(white));
    video_stop(&t);
}

/* The first line of the even field, captured from a fed primary port. */
static void capture_primary(Video *t, uint8_t *in, size_t len)
{
    table(t, TABLE_IN, BUF_IN);
    input_clip(t, len / 2, 1, len);
    wr(t, VOUT + ALPHA_EVEN, 1);    /* release the AB port */
    wr(t, VIN1 + CONFIG, IN_PRIMARY);
    wr(t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    wr(t, VIN1 + CONTROL, 1 | CAUSE_DONE);
    qtest_clock_step(t->qts, lines_ns(262 + IMAGE_Y + 2));
    g_assert_true(qtest_get_irq(t->qts, 0));
    g_assert_cmphex(rd(t, VIN1 + STATUS) & (CAUSE_DONE | SYNC_PRESENT), ==,
                    CAUSE_DONE | SYNC_PRESENT);
    ram_read(t, BUF_IN, in, len);
}

/* The pattern's first bar is white: Y 235 and no colour. */
static void test_pattern_input(void)
{
    Video t = video_start("-global sgi-mace.av-module=on "
                          "-global sgi-mace.video-in-primary=pattern");
    uint8_t in[16];

    /* With the port held in reset there is nothing to see. */
    wr(&t, VIN1 + CONFIG, IN_PRIMARY);
    qtest_clock_step(t.qts, lines_ns(525));
    g_assert_cmphex(rd(&t, VIN1 + STATUS), ==, 0);
    wr(&t, VIN1 + CONFIG, 0);
    qtest_qmp_assert_success(t.qts, "{ 'execute': 'system_reset' }");
    qtest_qmp_eventwait(t.qts, "RESET");
    capture_primary(&t, in, sizeof(in));
    for (unsigned i = 0; i < sizeof(in); i += 4) {
        g_assert_cmphex((uint32_t)ldl_be_p(in + i), ==, 0x80eb80eb);
    }
    video_stop(&t);
}

static void test_file_input(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-y4m-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree char *extra =
        g_strdup_printf("-global sgi-mace.video-in-primary=%s", path);
    static const char y4m[] = "YUV4MPEG2 W2 H2 C422\nFRAME\n"
                              "\x10\x10\x10\x10\x80\x80\x80\x80";
    uint8_t in[16];
    Video t;

    g_assert_true(g_file_set_contents(path, y4m, sizeof(y4m) - 1, NULL));
    t = video_start(extra);
    capture_primary(&t, in, sizeof(in));
    for (unsigned i = 0; i < sizeof(in); i += 4) {
        g_assert_cmphex((uint32_t)ldl_be_p(in + i), ==, 0x80108010);
    }
    video_stop(&t);
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A genlocked output follows the fed port, and loses it with the port. */
static void test_genlock(void)
{
    Video t = video_start("-global sgi-mace.video-in-primary=pattern");

    output_raster(&t);
    wr(&t, VOUT + 0x50, 0x5e2);
    wr(&t, VOUT + CONFIG, OUT_YUV8 | 2 << 6);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, 0);
    wr(&t, VOUT + ALPHA_EVEN, 1);
    qtest_clock_step(t.qts, lines_ns(525));
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, CAUSE_VSYNC);
    wr(&t, VOUT + ALPHA_EVEN, 0);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, CAUSE_LOST);
    video_stop(&t);
}

/* The sink writes on its own thread, which exit does not drain. */
static void sink_wait(QTestState *qts)
{
    for (unsigned i = 0; i < 50000; i++) {
        g_autoptr(QDict) reply = qtest_qmp(qts,
            "{ 'execute': 'qom-get', 'arguments':"
            " { 'path': '/machine/peripheral/rec', 'property': 'written' } }");

        if (qdict_get_int(reply, "return")) {
            return;
        }
        g_usleep(200);
    }
    g_assert_not_reached();
}

/* A played field reaches the sink at the raster the padding gives. */
static void test_sink(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-sink-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *extra = g_strdup_printf(
        "-global sgi-mace.video-sink=rec "
        "-device sgi-video-file-sink,id=rec,path=%s,lockstep=on", path);
    static const char header[] = "YUV4MPEG2 W720 H486 ";
    g_autofree char *data = NULL;
    const uint8_t *frame;
    uint8_t out[4] = { 0x50, 0x61, 0xc0, 0x72 };
    gsize len;
    Video t = video_start(extra);

    ram_write(&t, BUF_OUT, out, sizeof(out));
    output_raster(&t);
    wr(&t, VOUT + LINE_WIDTH, 1 << 12 | 8);
    table(&t, TABLE_OUT, BUF_OUT);
    /* Admitted at the second start of field, which is the even one. */
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    wr(&t, VOUT + NEXT_DESC, (RAM_DMA + TABLE_OUT) | 4 | 1);
    wr(&t, VOUT + CONTROL, 1);
    qtest_clock_step(t.qts, lines_ns(525 + 1));
    sink_wait(t.qts);
    video_stop(&t);

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_true(g_str_has_prefix(data, header));
    frame = (const uint8_t *)strstr(data, "FRAME\n") + 6;
    g_assert_cmpuint(len - (frame - (const uint8_t *)data), >=, 720 * 486 * 2);
    /* Line 1 is the even field's first image line; line 0 is black. */
    g_assert_cmphex(frame[0], ==, 16);
    g_assert_cmphex(frame[720], ==, 0x61);
    g_assert_cmphex(frame[721], ==, 0x72);
    g_assert_cmphex(frame[720 * 486 + 360], ==, 0x50);
    g_assert_cmphex(frame[720 * 486 + 360 * 486 + 360], ==, 0xc0);
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* One transaction on the MACE I2C master; false without acknowledge. */
static bool i2c_write(Video *t, uint8_t address, const uint8_t *data,
                      unsigned len)
{
    bool ack;

    wr(t, I2C_CONTROL, 5);
    wr(t, I2C_DATA, address);
    ack = !(rd(t, I2C_CONTROL) & I2C_NACK);
    for (unsigned i = 0; ack && i < len; i++) {
        wr(t, I2C_CONTROL, i + 1 < len ? 5 : 1);
        wr(t, I2C_DATA, data[i]);
        ack = !(rd(t, I2C_CONTROL) & I2C_NACK);
    }
    wr(t, I2C_CONTROL, 0);
    return ack;
}

static uint8_t i2c_read(Video *t, uint8_t address)
{
    uint8_t value;

    wr(t, I2C_CONTROL, 5);
    wr(t, I2C_DATA, address | 1);
    g_assert_false(rd(t, I2C_CONTROL) & I2C_NACK);
    wr(t, I2C_CONTROL, 3);
    value = rd(t, I2C_DATA);
    wr(t, I2C_CONTROL, 0);
    return value;
}

static uint8_t i2c_get(Video *t, uint8_t address, uint8_t reg)
{
    g_assert_true(i2c_write(t, address, &reg, 1));
    return i2c_read(t, address);
}

/* Which of the addresses IRIX probes answer: one bit each. */
static unsigned i2c_probe(Video *t)
{
    static const uint8_t addresses[] = {
        ENCODER, DECODER, 0x68, 0xb6, CAMERA, EXPANDER, 0x40,
    };
    unsigned found = 0;

    for (unsigned i = 0; i < ARRAY_SIZE(addresses); i++) {
        found |= i2c_write(t, addresses[i], NULL, 0) << i;
    }
    return found;
}

static void test_av_reset(void)
{
    Video t = video_start("-global sgi-mace.av-module=on");
    static const uint8_t brightness[] = { 0x0a, 0x55 };

    g_assert_true(i2c_write(&t, DECODER, brightness, sizeof(brightness)));
    wr(&t, VIN1 + CONFIG, IN_PRIMARY);
    g_assert_cmphex(i2c_get(&t, DECODER, 0x0a), ==, 0x55);
    qtest_qmp_assert_success(t.qts, "{ 'execute': 'system_reset' }");
    qtest_qmp_eventwait(t.qts, "RESET");
    g_assert_cmphex(rd(&t, VIN1 + CONFIG), ==, 0);
    g_assert_cmphex(i2c_get(&t, DECODER, 0x0a), ==, 0);
    video_stop(&t);
}

static void test_av_migration(void)
{
    static const uint8_t brightness[] = { 0x0a, 0x55 };
    g_autofree char *dir = g_dir_make_tmp("mace-move-XXXXXX", NULL);
    g_autofree char *a = g_build_filename(dir, "a.y4m", NULL);
    g_autofree char *b = g_build_filename(dir, "b.y4m", NULL);
    static const char args[] =
        "-global sgi-mace.av-module=on "
        "-global sgi-mace.video-in-primary=pattern "
        "-global sgi-mace.video-sink=rec "
        "-device sgi-video-file-sink,id=rec,lockstep=on,path=";
    g_autofree char *from_args = g_strconcat(args, a, NULL);
    g_autofree char *to_args = g_strconcat(args, b, " -incoming defer", NULL);
    Video from = video_start(from_args);
    Video to = video_start(to_args);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    int64_t now = lines_ns(262 + IMAGE_Y);
    g_autofree char *data = NULL;
    uint8_t in[16];
    gsize len;

    g_assert_true(i2c_write(&from, DECODER, brightness, sizeof(brightness)));
    table(&from, TABLE_IN, BUF_IN);
    input_clip(&from, 8, 1, 16);
    output_raster(&from);
    wr(&from, VOUT + ALPHA_EVEN, 1);
    wr(&from, VOUT + CONFIG, OUT_YUV8);
    wr(&from, VOUT + CONTROL, 1);
    wr(&from, VIN1 + CONFIG, IN_PRIMARY);
    wr(&from, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    wr(&from, VIN1 + CONTROL, 1 | CAUSE_DONE);
    qtest_clock_step(from.qts, now);
    qtest_clock_set(to.qts, now);
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");

    g_assert_cmphex(i2c_get(&to, DECODER, 0x0a), ==, 0x55);
    qtest_clock_step(to.qts, lines_ns(2 * 525));
    g_assert_true(qtest_get_irq(to.qts, 0));
    ram_read(&to, BUF_IN, in, sizeof(in));
    g_assert_cmphex((uint32_t)ldl_be_p(in), ==, 0x80eb80eb);
    sink_wait(to.qts);
    video_stop(&to);
    video_stop(&from);
    g_assert_true(g_file_get_contents(b, &data, &len, NULL));
    g_assert_nonnull(strstr(data, "FRAME\n"));
    g_assert_cmpint(unlink(a), ==, 0);
    g_assert_cmpint(unlink(b), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_av_absent(void)
{
    Video t = video_start("");

    g_assert_cmphex(i2c_probe(&t), ==, 0);
    video_stop(&t);
}

static void test_av_detect(void)
{
    Video t = video_start("-global sgi-mace.av-module=on");

    g_assert_cmphex(i2c_probe(&t), ==, 0x03);
    g_assert_cmphex(i2c_read(&t, ENCODER), ==, 0x80);
    /* No source: the decoder has no horizontal lock. */
    g_assert_cmphex(i2c_get(&t, DECODER, 0x1f), ==, 0x40);
    video_stop(&t);

    t = video_start("-global sgi-mace.av-module=on "
                    "-global sgi-mace.av-camera=on");
    g_assert_cmphex(i2c_probe(&t), ==, 0x33);
    video_stop(&t);
}

static void test_av_sense(void)
{
    Video t = video_start("-global sgi-mace.av-module=on "
                          "-global sgi-mace.video-in-primary=pattern");

    g_assert_cmphex(i2c_get(&t, DECODER, 0x1f), ==, 0x20);
    video_stop(&t);
    t = video_start("-global sgi-mace.av-module=on "
                    "-global sgi-mace.video-in-primary=pattern "
                    "-global sgi-mace.video-standard=pal");
    g_assert_cmphex(i2c_get(&t, DECODER, 0x1f), ==, 0x00);
    video_stop(&t);
}

/* The NTSC and PAL tables IRIX loads, registers 0x02 to 0x0e and on. */
static void test_av_tables(void)
{
    static const uint8_t ntsc[] = {
        0x02, 0xdf, 0x23, 0x00, 0x00, 0xeb, 0xe0, 0x88,
        0x82, 0x7f, 0x4b, 0x44, 0xfe, 0x01,
    };
    static const uint8_t pal[] = {
        0x02, 0xdf, 0x24, 0x98, 0xd4, 0xeb, 0xe0, 0x88,
        0x81, 0x84, 0x49, 0x38, 0xf8, 0x02,
    };
    static const uint8_t output[] = { 0x10, 0xc7, 0x0c, 0x81 };
    static const uint8_t encoder[] = { 0x61, 0x15 };
    Video t = video_start("-global sgi-mace.av-module=on");
    const uint8_t *tables[] = { ntsc, pal };

    for (unsigned n = 0; n < 2; n++) {
        g_assert_true(i2c_write(&t, DECODER, tables[n], sizeof(ntsc)));
        for (unsigned i = 1; i < sizeof(ntsc); i++) {
            g_assert_cmphex(i2c_get(&t, DECODER, tables[n][0] + i - 1), ==,
                            tables[n][i]);
        }
    }
    g_assert_true(i2c_write(&t, DECODER, output, sizeof(output)));
    g_assert_cmphex(i2c_get(&t, DECODER, 0x12), ==, 0x81);
    /* The encoder's registers are write-only: a read is its status. */
    g_assert_true(i2c_write(&t, ENCODER, encoder, sizeof(encoder)));
    g_assert_cmphex(i2c_read(&t, ENCODER), ==, 0x80);
    video_stop(&t);
}

/* 864 pixels a line. */
static int64_t pal_ns(unsigned lines)
{
    return (int64_t)lines * 864 * 2000 / 27;
}

/* Line @row of a numbered source: no two neighbours alike. */
static uint8_t row_luma(unsigned row)
{
    return 16 + row % 219;
}

/* A 4:2:2 file of numbered lines, with a chroma no RGB trip would keep. */
static char *numbered_y4m(const char *dir, unsigned w, unsigned h)
{
    g_autoptr(GString) data = g_string_new(NULL);
    char *path = g_build_filename(dir, "rows.y4m", NULL);

    g_string_printf(data, "YUV4MPEG2 W%u H%u C422\nFRAME\n", w, h);
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            g_string_append_c(data, row_luma(y));
        }
    }
    for (unsigned i = 0; i < w / 2 * h * 2; i++) {
        g_string_append_c(data, i < w / 2 * h ? 90 : 240);
    }
    g_assert_true(g_file_set_contents(path, data->str, data->len, NULL));
    return path;
}

/* A table of @pages consecutive 64 KiB pages from @buffer. */
static void table_pages(Video *t, unsigned offset, unsigned buffer,
                        unsigned pages)
{
    uint8_t words[64] = { 0 };

    for (unsigned i = 0; i < pages; i++) {
        stw_be_p(words + 2 * i, ((RAM_DMA + buffer) >> 16) + i);
    }
    ram_write(t, offset, words, sizeof(words));
}

/*
 * A whole frame as IRIX captures it by default, both fields woven from the
 * source in @path, with its video library's clip lines.  @even is where the
 * even field starts in the buffer, which takes all 32 pages in @in.
 */
static void capture_frame(bool pal, const char *path, uint64_t hclip,
                          unsigned bytes, uint64_t config, unsigned even,
                          uint8_t *in)
{
    unsigned lines = pal ? 625 : 525;
    g_autofree char *extra = g_strdup_printf(
        "-global sgi-mace.video-in-primary=%s "
        "-global sgi-mace.video-standard=%s", path, pal ? "pal" : "ntsc");
    Video t = video_start(extra);
    int64_t frame = pal ? pal_ns(lines) : lines_ns(lines);

    table_pages(&t, TABLE_IN, BUF_IN, 32);
    wr(&t, VOUT + ALPHA_EVEN, 1);
    wr(&t, VIN1 + LINE_WIDTH, bytes);
    wr(&t, VIN1 + ALPHA_ODD, 0xff);
    wr(&t, VIN1 + ALPHA_EVEN, 0xff);
    wr(&t, VIN1 + HCLIP_ODD, hclip);
    wr(&t, VIN1 + HCLIP_EVEN, hclip);
    wr(&t, VIN1 + VCLIP_ODD, pal ? 0x13505816 : 0x10004411);
    wr(&t, VIN1 + VCLIP_EVEN, pal ? 0x13605c17 : 0x0ff04010);
    wr(&t, VIN1 + CONFIG, config | 1 << 16);
    wr(&t, VIN1 + CONTROL, 1);
    wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 2);
    /* The odd field of the second frame has begun: queue the even one. */
    qtest_clock_step(t.qts, frame + 1000);
    wr(&t, VIN1 + FLD_OFFSET, even);
    wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    qtest_clock_step(t.qts, frame);
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & ~(CAUSE_VSYNC | SYNC_PRESENT),
                    ==, CAUSE_DONE);
    ram_read(&t, BUF_IN, in, 32 * 0x10000);
    video_stop(&t);
}

/* The 720-wide capture: every source line once, in order. */
static void check_default_clips(bool pal)
{
    unsigned rows = pal ? 576 : 480;
    g_autofree char *dir = g_dir_make_tmp("mace-rows-XXXXXX", NULL);
    g_autofree char *path = numbered_y4m(dir, 720, pal ? 576 : 486);
    g_autofree uint8_t *in = g_malloc(32 * 0x10000);

    capture_frame(pal, path, pal ? 0x2d0d748eULL : 0x2d0d5c88ULL, 1440,
                  IN_PRIMARY, 1440, in);
    for (unsigned y = 0; y < rows; y++) {
        const uint8_t *row = in + y * 1440;

        g_assert_cmphex(row[1], ==, row_luma(y));
        g_assert_cmphex(row[1439], ==, row_luma(y));
        g_assert_cmphex(row[0], ==, 90);
        g_assert_cmphex(row[2], ==, 240);
    }
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * A 525-line capture in square pixels runs the non-square filter: 704 pixels
 * of the line become 640.  The count is written as the specification has it
 * in its table and in its text, one less.
 */
static void test_square_capture(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-square-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "ramp.y4m", NULL);
    g_autoptr(GString) data = g_string_new("YUV4MPEG2 W720 H486 C422\nFRAME\n");
    g_autofree uint8_t *in = g_malloc(32 * 0x10000);

    for (unsigned y = 0; y < 486; y++) {
        for (unsigned x = 0; x < 720; x++) {
            g_string_append_c(data, 16 + y % 4 * 20 + x / 5);
        }
    }
    for (unsigned i = 0; i < 360 * 486 * 2; i++) {
        g_string_append_c(data, i < 360 * 486 ? 90 : 240);
    }
    g_assert_true(g_file_set_contents(path, data->str, data->len, NULL));
    for (unsigned count = 639; count <= 640; count++) {
        /* NTSC non-square filter, 8 pixels into the picture. */
        uint64_t hclip = 144 | (uint64_t)(144 + 703) << 10 |
                         (uint64_t)count << 20 | 2ULL << 39;

        capture_frame(false, path, hclip, 1280, IN_PRIMARY, 1280, in);
        for (unsigned y = 0; y < 480; y++) {
            for (unsigned x = 0; x < 640; x += 13) {
                double at = 8 + (x + 0.5) * 1.1 - 0.5;
                int want = 16 + y % 4 * 20 + (int)(at / 5);

                g_assert_cmpint(abs(in[y * 1280 + 2 * x + 1] - want), <=, 2);
            }
            g_assert_cmphex(in[y * 1280], ==, 90);
            g_assert_cmphex(in[y * 1280 + 1278], ==, 240);
        }
    }
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* Both scalers at one half: the specification's weights, 1/4, 1/2, 1/4. */
static void test_scalers(void)
{
    Video t = video_start("");
    uint8_t out[5 * 16], in[2 * 8];
    uint64_t half = 1ULL << 38 | 128ULL << 30;
    uint64_t hclip = (IMAGE_X - 2) | (uint64_t)(IMAGE_X + 5) << 10 | half;
    uint64_t vclip = IMAGE_Y | (uint64_t)(IMAGE_Y + 4) << 20 | half;

    /* One bright column and one bright line. */
    for (unsigned y = 0; y < 5; y++) {
        for (unsigned x = 0; x < 8; x++) {
            out[y * 16 + 2 * x] = x & 1 ? 140 : 100;
            out[y * 16 + 2 * x + 1] = 16 + (x == 2 ? 100 : 0) +
                                      (y == 2 ? 80 : 0);
        }
    }
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    wr(&t, VIN1 + LINE_WIDTH, 8);
    wr(&t, VIN1 + HCLIP_ODD, hclip);
    wr(&t, VIN1 + HCLIP_EVEN, hclip);
    wr(&t, VIN1 + VCLIP_ODD, vclip);
    wr(&t, VIN1 + VCLIP_EVEN, vclip);
    loop_back(&t, OUT_YUV8, IN_YUV8, 5, 16);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 8));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
    ram_read(&t, BUF_IN, in, sizeof(in));
    for (unsigned y = 0; y < 2; y++) {
        const uint8_t expect[8] = { 100, 61, 140, 61, 100, 36, 140, 36 };

        g_assert_cmpmem(in + y * 8, 8, expect, 8);
    }
    video_stop(&t);
}

/*
 * The vertical scaler delivers floor(((L - 2) * r + r / 2) / 256) + 1 lines:
 * eight lines at 192 give five, not six.
 */
static void test_scaled_lines(void)
{
    Video t = video_start("");
    uint8_t out[8 * 16], in[7 * 16];
    uint64_t hclip = (IMAGE_X - 2) | (uint64_t)(IMAGE_X + 5) << 10;
    uint64_t vclip = IMAGE_Y | (uint64_t)(IMAGE_Y + 7) << 20 |
                     1ULL << 38 | 192ULL << 30;

    memset(out, 90, sizeof(out));
    memset(in, 0xaa, sizeof(in));
    ram_write(&t, BUF_OUT, out, sizeof(out));
    ram_write(&t, BUF_IN, in, sizeof(in));
    table(&t, TABLE_IN, BUF_IN);
    wr(&t, VIN1 + LINE_WIDTH, 16);
    wr(&t, VIN1 + HCLIP_ODD, hclip);
    wr(&t, VIN1 + HCLIP_EVEN, hclip);
    wr(&t, VIN1 + VCLIP_ODD, vclip);
    wr(&t, VIN1 + VCLIP_EVEN, vclip);
    loop_back(&t, OUT_YUV8, IN_YUV8, 8, 16);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 10));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
    ram_read(&t, BUF_IN, in, sizeof(in));
    g_assert_cmpuint(in[4 * 16], ==, 90);
    g_assert_cmpuint(in[5 * 16], ==, 0xaa);
    video_stop(&t);
}

/*
 * A linear line is never cut to the width: field mode packs the lines, and
 * an interleaved field adds the width after the last byte delivered.
 */
static void test_line_width(void)
{
    static const uint8_t out[16] = { 90, 16, 240, 17, 90, 18, 240, 19,
                                     90, 20, 240, 21, 90, 22, 240, 23 };

    for (unsigned interleaved = 0; interleaved < 2; interleaved++) {
        for (unsigned width = 8; width <= 24; width += 16) {
            Video t = video_start("");
            uint8_t in[64], want[64];
            unsigned stride = 8 + (interleaved ? width : 0);

            memset(in, 0xaa, sizeof(in));
            memset(want, 0xaa, sizeof(want));
            memcpy(want, out, 8);
            memcpy(want + stride, out + 8, 8);
            ram_write(&t, BUF_OUT, out, sizeof(out));
            ram_write(&t, BUF_IN, in, sizeof(in));
            table(&t, TABLE_IN, BUF_IN);
            input_clip(&t, 4, 2, width);
            loop_back(&t, OUT_YUV8,
                      IN_YUV8 |
                      (interleaved ? IN_INTERLEAVED : 0), 2, 8);
            qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 4));
            g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==,
                            CAUSE_DONE);
            ram_read(&t, BUF_IN, in, sizeof(in));
            g_assert_cmpmem(in, sizeof(in), want, sizeof(want));
            video_stop(&t);
        }
    }
}

/*
 * IRIX stores a channel's enables together with other fields, both from
 * reset and on a running channel.
 */
static void test_combined_store(void)
{
    Video t = video_start("");
    static const uint8_t out[8] = { 90, 81, 240, 145, 90, 81, 240, 145 };
    uint8_t in[16];

    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 4, 1, 8);
    loop_back(&t, OUT_YUV8, IN_YUV8, 1, 8);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    ram_read(&t, BUF_IN, in, 8);
    g_assert_cmpmem(in, 8, out, 8);
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);

    /* Enables kept, format now ABGR. */
    table(&t, TABLE_OUT, BUF_OUT);
    wr(&t, VOUT + NEXT_DESC, (RAM_DMA + TABLE_OUT) | 4 | 1);
    wr(&t, VIN1 + LINE_WIDTH, 16);
    wr(&t, VIN1 + ALPHA_EVEN, 0x7f);
    wr(&t, VIN1 + CONFIG, 3 | 2 << 2 | 4 << 10);
    wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    qtest_clock_step(t.qts, lines_ns(525));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & (CAUSE_DONE | CAUSE_LOST), ==,
                    CAUSE_DONE);
    ram_read(&t, BUF_IN, in, sizeof(in));
    g_assert_cmphex(in[0], ==, 0x7f);
    g_assert_cmphex(in[3], ==, 254);
    video_stop(&t);
}

static unsigned count_lines(const char *path, const char *needle)
{
    g_autofree char *log = NULL;
    unsigned n = 0;

    g_assert_true(g_file_get_contents(path, &log, NULL, NULL));
    for (const char *p = log; (p = strstr(p, needle)); p++) {
        n++;
    }
    return n;
}

/*
 * Fields of two widths are no raster.  The running one stays, and no field
 * timer waits for a new one: a timer that did would visit each field and log
 * the widths.
 */
static void test_uneven_raster(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-uneven-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "log", NULL);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", path);
    Video t = video_start(extra);

    output_raster(&t);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    wr(&t, VOUT + HCLIP_ODD, HPAD_PAL);
    qtest_clock_step(t.qts, lines_ns(4 * 525));
    g_assert_cmpuint(count_lines(path, "line widths differ"), ==, 0);
    /* A read visits the fields: still 525 lines long. */
    wr(&t, VOUT + CONTROL, CAUSE_VSYNC);
    rd(&t, VOUT + STATUS);
    qtest_clock_step(t.qts, lines_ns(262) - 100);
    g_assert_false(qtest_get_irq(t.qts, 2));
    qtest_clock_step(t.qts, 200);
    g_assert_true(qtest_get_irq(t.qts, 2));
    video_stop(&t);
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_clips_ntsc(void)
{
    check_default_clips(false);
}

static void test_clips_pal(void)
{
    check_default_clips(true);
}

/* A PAL source passed through to port E reaches the sink line for line. */
static void test_passthrough_pal(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-pass-XXXXXX", NULL);
    g_autofree char *in = numbered_y4m(dir, 720, 576);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *extra = g_strdup_printf(
        "-global sgi-mace.video-in-primary=%s "
        "-global sgi-mace.video-standard=pal "
        "-global sgi-mace.video-sink=rec "
        "-device sgi-video-file-sink,id=rec,path=%s,lockstep=on", in, path);
    g_autofree char *data = NULL;
    const uint8_t *frame;
    gsize len;
    Video t = video_start(extra);

    wr(&t, VOUT + HCLIP_ODD, HPAD_PAL);
    wr(&t, VOUT + ALPHA_ODD, HPAD_PAL);
    wr(&t, VOUT + VCLIP_ODD, VPAD_PAL_ODD);
    wr(&t, VOUT + HCLIP_EVEN, VPAD_PAL_EVEN);
    wr(&t, VOUT + 0x50, 1);
    wr(&t, VOUT + ALPHA_EVEN, 1);
    wr(&t, VOUT + CONFIG, 1 | 1 << 1 | 2 << 6 | 1 << 5);
    qtest_clock_step(t.qts, pal_ns(625 + 2));
    sink_wait(t.qts);
    video_stop(&t);

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_true(g_str_has_prefix(data, "YUV4MPEG2 W720 H576 "));
    frame = (const uint8_t *)strstr(data, "FRAME\n") + 6;
    for (unsigned y = 0; y < 576; y++) {
        g_assert_cmphex(frame[y * 720], ==, row_luma(y));
    }
    g_assert_cmphex(frame[720 * 576], ==, 90);
    g_assert_cmphex(frame[720 * 576 + 360 * 576], ==, 240);
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(unlink(in), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * The driver's change to 625 lines, made in the odd field: it keeps its
 * size, the next field has the new one, and sync is never lost.
 */
static void test_padding_change(void)
{
    Video t = video_start("");
    int64_t even;

    output_raster(&t);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    wr(&t, VOUT + CONTROL, CAUSE_VSYNC);
    rd(&t, VOUT + STATUS);
    qtest_clock_step(t.qts, lines_ns(100));
    wr(&t, VOUT + HCLIP_ODD, HPAD_PAL);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, 0);
    wr(&t, VOUT + VCLIP_ODD, VPAD_PAL_ODD);
    wr(&t, VOUT + ALPHA_ODD, HPAD_PAL);
    wr(&t, VOUT + HCLIP_EVEN, VPAD_PAL_EVEN);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, 0);
    qtest_clock_step(t.qts, lines_ns(262 - 100) - 100);
    g_assert_false(qtest_get_irq(t.qts, 2));
    qtest_clock_step(t.qts, 200);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, CAUSE_VSYNC);
    even = pal_ns(313);
    qtest_clock_step(t.qts, even - 200);
    g_assert_false(qtest_get_irq(t.qts, 2));
    qtest_clock_step(t.qts, 200);
    g_assert_cmphex(rd(&t, VOUT + STATUS), ==, CAUSE_VSYNC);
    video_stop(&t);
}

/*
 * Extended clamping keeps marker codes out: 0 reads 1, 8-bit 255 is no
 * marker and stays, and the 10-bit 3ff reads as 3fb does.
 */
static void test_extended_clamping(void)
{
    Video t = video_start("");
    uint8_t out[16], in[16];

    for (unsigned i = 0; i < sizeof(out); i++) {
        out[i] = i & 1 ? 0xff : 0;
    }
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 8, 1, 16);
    loop_back(&t, OUT_YUV8 | 1 << 18, IN_YUV8, 1, 16);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    ram_read(&t, BUF_IN, in, sizeof(in));
    for (unsigned i = 0; i < sizeof(in); i++) {
        g_assert_cmphex(in[i], ==, i & 1 ? 0xff : 1);
    }
    video_stop(&t);

    /* Ten bits out: 3ff, then 3fc. */
    for (unsigned marker = 0; marker < 2; marker++) {
        uint8_t wide[32];

        for (unsigned i = 0; i < sizeof(wide); i += 2) {
            wide[i] = 0xff;
            wide[i + 1] = marker ? 0xc0 : 0;
        }
        t = video_start("");
        ram_write(&t, BUF_OUT, wide, sizeof(wide));
        table(&t, TABLE_IN, BUF_IN);
        input_clip(&t, 8, 1, 16);
        loop_back(&t, (OUT_YUV8 & ~(7 << 14)) | 3 << 14 | 1 << 18, IN_YUV8,
                  1, 32);
        qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
        ram_read(&t, BUF_IN, in, sizeof(in));
        for (unsigned i = 0; i < sizeof(in); i++) {
            g_assert_cmphex(in[i], ==, marker ? 0xfe : 0xff);
        }
        video_stop(&t);
    }
}

/* A raster of a few pixels does not keep the host recording it. */
static void test_tiny_raster(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-tiny-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *extra = g_strdup_printf(
        "-global sgi-mace.video-sink=rec "
        "-device sgi-video-file-sink,id=rec,path=%s", path);
    /* Six pixels by two lines: a field of under a microsecond. */
    uint64_t h = 2 << 10 | 1 << 20, v = 1 << 10 | 1 << 20;
    Video t = video_start(extra);
    int64_t before;

    wr(&t, VOUT + HCLIP_ODD, h);
    wr(&t, VOUT + ALPHA_ODD, h);
    wr(&t, VOUT + VCLIP_ODD, v);
    wr(&t, VOUT + HCLIP_EVEN, v);
    wr(&t, VOUT + CONFIG, OUT_YUV8);
    g_assert_cmphex(rd(&t, VOUT + HCLIP_ODD), ==, h);
    g_assert_cmphex(rd(&t, VOUT + STATUS) & CAUSE_LOST, ==, 0);
    before = qtest_clock_step(t.qts, 1);
    before = qtest_clock_step_next(t.qts) - before;
    g_assert_true(before <= 0 || before > 100000);
    video_stop(&t);
    unlink(path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * What the model does not move stays queued and logs once a descriptor:
 * mipmapped, 16-bit RGBA, a filter with no count and a scaler with
 * no ratio.
 */
static void test_unsupported(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-log-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "log", NULL);
    g_autofree char *extra =
        g_strdup_printf("-global sgi-mace.video-in-primary=pattern "
                        "-d unimp -D %s", path);
    static const struct {
        uint64_t config, hclip;
    } refused[] = {
        /* A mipmap holds 16-bit pixels only. */
        { IN_PRIMARY | 2 << 14, 0 },
        { IN_PRIMARY | 3 << 14, 0 },
        { 3 | 6 << 10, 0 },
        { IN_PRIMARY, 1ULL << 38 },
        { IN_PRIMARY, 1ULL << 39 },
    };
    Video t = video_start(extra);

    wr(&t, VOUT + ALPHA_EVEN, 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(refused); i++) {
        uint64_t desc = (RAM_DMA + TABLE_IN) | 4;

        wr(&t, VIN1 + CONFIG, 0);
        table(&t, TABLE_IN, BUF_IN);
        input_clip(&t, 8, 1, 16);
        wr(&t, VIN1 + HCLIP_ODD, (IMAGE_X - 2) |
           (uint64_t)(IMAGE_X + 5) << 10 | refused[i].hclip);
        wr(&t, VIN1 + HCLIP_EVEN, (IMAGE_X - 2) |
           (uint64_t)(IMAGE_X + 5) << 10 | refused[i].hclip);
        wr(&t, VIN1 + CONFIG, refused[i].config);
        wr(&t, VIN1 + CONTROL, 1);
        wr(&t, VIN1 + NEXT_DESC, desc);
        qtest_clock_step(t.qts, lines_ns(5 * 525));
        g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, 0);
        g_assert_cmphex(rd(&t, VIN1 + NEXT_DESC), ==, desc);
        wr(&t, VIN1 + CONTROL, 0);
    }
    video_stop(&t);
    g_assert_cmpuint(count_lines(path, "unsupported input field buffer"), ==,
                     G_N_ELEMENTS(refused));
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* The other pixel formats, from a looped-back 8-bit field. */
static void test_formats(void)
{
    static const uint8_t out[8] = { 90, 81, 240, 145, 90, 81, 240, 145 };
    static const struct {
        unsigned format, bytes;
        uint8_t alpha, expect[16];
    } formats[] = {
        /* ABGR: the alpha register, then blue, green, red. */
        { 4, 16, 0x7f, { 0x7f, 0, 0, 254, 0x7f, 73, 74, 255,
                   0x7f, 0, 0, 254, 0x7f, 73, 74, 255 } },
        /* V Y U A, the pair's chroma in both pixels. */
        { 5, 16, 0x7f, { 240, 81, 90, 0x7f, 240, 145, 90, 0x7f,
                   240, 81, 90, 0x7f, 240, 145, 90, 0x7f } },
        /* Ten bits, left justified in each halfword. */
        { 3, 16, 0x7f, { 90, 0, 81, 0, 240, 0, 145, 0,
                   90, 0, 81, 0, 240, 0, 145, 0 } },
        /* A1 R5 G5 B5: each component's top bits, alpha's top bit. */
        { 1, 8, 0x80, { 0xfc, 0, 0xfd, 0x29, 0xfc, 0, 0xfd, 0x29 } },
        { 1, 8, 0x7f, { 0x7c, 0, 0x7d, 0x29, 0x7c, 0, 0x7d, 0x29 } },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(formats); i++) {
        Video t = video_start("");
        uint8_t in[16];

        ram_write(&t, BUF_OUT, out, sizeof(out));
        table(&t, TABLE_IN, BUF_IN);
        input_clip(&t, 4, 1, formats[i].bytes);
        wr(&t, VIN1 + ALPHA_EVEN, formats[i].alpha);
        loop_back(&t, OUT_YUV8, 3 | 2 << 2 | formats[i].format << 10, 1, 8);
        qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
        ram_read(&t, BUF_IN, in, formats[i].bytes);
        g_assert_cmpmem(in, formats[i].bytes,
                        formats[i].expect, formats[i].bytes);
        video_stop(&t);
    }
}

/* Each way an input field can end in error. */
static void test_input_errors(void)
{
    static const struct {
        unsigned hend, vstart, vend, bytes;
        uint32_t cause;
        bool stray;             /* the page is outside memory */
    } cases[] = {
        { IMAGE_X - 2 + 799, IMAGE_Y, IMAGE_Y, 1600, CAUSE_H_OVER, false },
        { IMAGE_X + 5, 200, 399, 16, CAUSE_V_OVER | CAUSE_DONE, false },
        { IMAGE_X + 5, IMAGE_Y, IMAGE_Y, 16, CAUSE_MEMORY, true },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        Video t = video_start("-global sgi-mace.video-in-primary=pattern");
        uint64_t hclip = (IMAGE_X - 2) | (uint64_t)cases[i].hend << 10;
        uint64_t vclip = cases[i].vstart | (uint64_t)cases[i].vend << 20;
        uint8_t words[64] = { 0x7f, 0xff };

        table(&t, TABLE_IN, BUF_IN);
        if (cases[i].stray) {
            ram_write(&t, TABLE_IN, words, sizeof(words));
        }
        wr(&t, VOUT + ALPHA_EVEN, 1);
        wr(&t, VIN1 + LINE_WIDTH, cases[i].bytes);
        wr(&t, VIN1 + HCLIP_ODD, hclip);
        wr(&t, VIN1 + HCLIP_EVEN, hclip);
        wr(&t, VIN1 + VCLIP_ODD, vclip);
        wr(&t, VIN1 + VCLIP_EVEN, vclip);
        wr(&t, VIN1 + CONFIG, IN_PRIMARY);
        wr(&t, VIN1 + CONTROL, 1);
        wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
        qtest_clock_step(t.qts, lines_ns(2 * 525));
        g_assert_cmphex(rd(&t, VIN1 + STATUS) &
                        ~(CAUSE_VSYNC | SYNC_PRESENT), ==, cases[i].cause);
        video_stop(&t);
    }
}

/* A stream with a capture from a source the destination does not have. */
static void test_migration_no_source(void)
{
    Video from = video_start("-global sgi-mace.video-in-primary=pattern");
    Video to = video_start("-incoming defer");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    int64_t now = lines_ns(262 + IMAGE_Y);

    table(&from, TABLE_IN, BUF_IN);
    wr(&from, VOUT + ALPHA_EVEN, 1);
    input_clip(&from, 8, 1, 16);
    wr(&from, VIN1 + CONFIG, IN_PRIMARY);
    wr(&from, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
    wr(&from, VIN1 + CONTROL, 1 | CAUSE_LOST);
    qtest_clock_step(from.qts, now);
    g_assert_false(qtest_get_irq(from.qts, 0));
    qtest_clock_set(to.qts, now);
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    g_assert_true(qtest_get_irq(to.qts, 0));
    qtest_clock_step(to.qts, lines_ns(2 * 525));
    g_assert_cmphex(rd(&to, VIN1 + STATUS) &
                    (CAUSE_DONE | CAUSE_LOST | SYNC_PRESENT), ==, CAUSE_LOST);
    video_stop(&to);
    video_stop(&from);
}

static void test_av_camera(void)
{
    static const uint8_t balance[] = { 0x05, 0xb4, 0x64 };
    static const uint8_t version[] = { 0x0e, 0x55 };
    static const uint8_t expander[] = { 0x00, 0x10 };
    Video t = video_start("-global sgi-mace.av-module=on "
                          "-global sgi-mace.av-camera=on");

    g_assert_true(i2c_write(&t, CAMERA, balance, sizeof(balance)));
    g_assert_cmphex(i2c_get(&t, CAMERA, 0x05), ==, 0xb4);
    g_assert_cmphex(i2c_get(&t, CAMERA, 0x06), ==, 0x64);
    g_assert_true(i2c_write(&t, CAMERA, version, sizeof(version)));
    g_assert_cmphex(i2c_get(&t, CAMERA, 0x0e), ==, 0);
    g_assert_true(i2c_write(&t, EXPANDER, expander, sizeof(expander)));
    g_assert_cmphex(i2c_read(&t, EXPANDER), ==, 0x10);
    video_stop(&t);
}

/* The output's padding with a filter in place of the driver's none. */
static void output_filter(Video *t, unsigned mode, unsigned count)
{
    uint64_t pad = (HPAD & ~(0x3ffULL << 30)) | (uint64_t)count << 30 |
                   (uint64_t)mode << 40;

    wr(t, VOUT + HCLIP_ODD, pad);
    wr(t, VOUT + ALPHA_ODD, pad);
}

/* A ramp of 64 pixels, played out through each square to non-square filter. */
static void test_output_filter(void)
{
    static const struct {
        unsigned mode, count, width;
        double step;            /* input pixels per output pixel */
    } cases[] = {
        { 2, 70, 70, 10.0 / 11 },       /* NTSC, 11/10 */
        { 2, 69, 70, 10.0 / 11 },
        { 1, 58, 58, 12.0 / 11 },       /* PAL, 11/12 */
        { 3, 128, 128, 0.5 },           /* double width */
    };

    for (unsigned n = 0; n < ARRAY_SIZE(cases); n++) {
        Video t = video_start("");
        uint8_t out[128], in[2 * 144];

        for (unsigned i = 0; i < 64; i++) {
            out[2 * i] = 128;
            out[2 * i + 1] = 16 + 2 * i;
        }
        ram_write(&t, BUF_OUT, out, sizeof(out));
        table(&t, TABLE_IN, BUF_IN);
        input_clip(&t, 144, 1, sizeof(in));
        loop_back(&t, OUT_YUV8, IN_YUV8, 1, sizeof(out));
        output_filter(&t, cases[n].mode, cases[n].count);
        qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
        g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
        ram_read(&t, BUF_IN, in, sizeof(in));
        for (unsigned i = 0; i < 144; i++) {
            double at = (i + 0.5) * cases[n].step - 0.5;
            int want = 16;

            if (i < cases[n].width) {
                want += (int)(2 * MIN(MAX(at, 0), 63) + 0.5);
            }

            g_assert_cmpint(abs(in[2 * i + 1] - want), <=, 2);
        }
        video_stop(&t);
    }
}

/* Run @lines of memory through the loopback with output settings @config. */
static void loop_line(uint64_t config, const uint8_t *out, unsigned bytes,
                      uint8_t *in, unsigned pixels)
{
    Video t = video_start("");

    ram_write(&t, BUF_OUT, out, bytes);
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, pixels, 1, pixels * 2);
    loop_back(&t, config, IN_YUV8, 1, bytes);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
    ram_read(&t, BUF_IN, in, pixels * 2);
    video_stop(&t);
}

/* 16-bit pixels on the way out: five bits fill eight by repeating. */
static void test_output_5551(void)
{
    uint8_t out[16], in[16];

    for (unsigned i = 0; i < sizeof(out); i += 2) {
        stw_be_p(out + i, 0x4210);          /* 16, 16, 16 */
    }
    loop_line((OUT_RGBA & ~(7 << 14)) | 1 << 14, out, sizeof(out), in, 8);
    for (unsigned i = 0; i < sizeof(in); i += 2) {
        g_assert_cmpuint(in[i], ==, 128);
        g_assert_cmpuint(in[i + 1], ==, 129);
    }
}

/* The 1/2, 0, 1/2 filter: luma only for YUV memory, all three for RGB. */
static void test_notch(void)
{
    uint8_t out[32] = { 0 }, in[16];

    /* One bright pixel, and one pair with its own chroma. */
    for (unsigned i = 0; i < 8; i++) {
        out[2 * i] = 128;
        out[2 * i + 1] = i == 3 ? 216 : 16;
    }
    out[4] = 200;
    loop_line(OUT_YUV8 | 1 << 17, out, 16, in, 8);
    for (unsigned i = 0; i < 8; i++) {
        g_assert_cmphex(in[2 * i + 1], ==, i == 2 || i == 4 ? 116 : 16);
    }
    g_assert_cmphex(in[4], ==, 200);

    /* One red pixel in black, RGBA. */
    memset(out, 0, sizeof(out));
    out[4 * 4] = 255;
    loop_line(OUT_RGBA | 1 << 17, out, 32, in, 8);
    g_assert_cmpuint(in[7], ==, 49);
    g_assert_cmpuint(in[9], ==, 16);
    g_assert_cmpuint(in[11], ==, 49);
    g_assert_cmpuint(in[8], ==, 119);
    g_assert_cmpuint(in[10], ==, 156);
}

/* Special expansion puts 01 above the eight bits of the image. */
static void test_special_expansion(void)
{
    static const uint8_t out[8] = { 0x80, 0xff, 0x80, 0x10,
                                    0x80, 0xff, 0x80, 0x10 };
    static const uint8_t expect[8] = { 0x60, 0x7f, 0x60, 0x44,
                                       0x60, 0x7f, 0x60, 0x44 };
    uint8_t in[8];

    loop_line(OUT_YUV8 | 3 << 18, out, sizeof(out), in, 4);
    g_assert_cmpmem(in, sizeof(in), expect, sizeof(expect));
}

/*
 * Output buffers the model does not move stay queued: 16-bit RGBA,
 * a filter with no count and one whose pixels do not fit the line.
 */
static void test_output_refused(void)
{
    static const struct {
        uint64_t config;
        unsigned mode, count;
    } cases[] = {
        { (OUT_YUV8 & ~(7 << 14)) | 6 << 14, 0, 0 },
        { OUT_YUV8, 2, 0 },
        { OUT_YUV8, 2, 1022 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        Video t = video_start("");
        uint64_t desc = (RAM_DMA + TABLE_OUT) | 4 | 1;

        table(&t, TABLE_IN, BUF_IN);
        loop_back(&t, cases[i].config, IN_YUV8, 1, 16);
        output_filter(&t, cases[i].mode, cases[i].count);
        qtest_clock_step(t.qts, lines_ns(3 * 525));
        g_assert_cmphex(rd(&t, VOUT + STATUS) & CAUSE_DONE, ==, 0);
        g_assert_cmphex(rd(&t, VOUT + NEXT_DESC), ==, desc);
        video_stop(&t);
    }
}

/*
 * A line width the pipeline's pixels do not fill, or overfill, moves the
 * shorter of the two: a width is a multiple of eight and a count need not be.
 */
static void test_width_mismatch(void)
{
    static const unsigned widths[] = { 8, 24 };

    g_autofree char *dir = g_dir_make_tmp("mace-width-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "log", NULL);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", path);
    Video over;

    for (unsigned n = 0; n < ARRAY_SIZE(widths); n++) {
        Video t = video_start(extra);
        uint8_t out[16], in[32];

        for (unsigned i = 0; i < sizeof(out); i++) {
            out[i] = 0x40 + i;
        }
        memset(in, 0xee, sizeof(in));
        ram_write(&t, BUF_IN, in, sizeof(in));
        ram_write(&t, BUF_OUT, out, sizeof(out));
        table(&t, TABLE_IN, BUF_IN);
        input_clip(&t, 8, 1, widths[n]);
        loop_back(&t, OUT_YUV8, IN_YUV8, 1, 16);
        qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
        g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
        ram_read(&t, BUF_IN, in, sizeof(in));
        for (unsigned i = 0; i < sizeof(in); i++) {
            /* Eight pixels are sixteen bytes, whatever the width. */
            if (i >= 16) {
                g_assert_cmphex(in[i], ==, 0xee);
            } else if (i & 1) {
                g_assert_cmphex(in[i], ==, out[i]);
            }
        }
        video_stop(&t);
        g_assert_cmpuint(count_lines(path, "line width"), ==, 1);
    }
    /* A clip past the raster's line is not taken, field after field. */
    over = video_start(extra);
    table(&over, TABLE_IN, BUF_IN);
    input_clip(&over, 800, 1, 16);
    loop_back(&over, OUT_YUV8, IN_YUV8, 1, 16);
    qtest_clock_step(over.qts, lines_ns(4 * 525));
    g_assert_cmphex(rd(&over, VIN1 + STATUS) & CAUSE_H_OVER, ==,
                    CAUSE_H_OVER);
    video_stop(&over);
    g_assert_cmpuint(count_lines(path, "line width"), ==, 0);
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A stream that claims a filtered line of no pixels is refused. */
static void test_migration_empty_line(void)
{
    static const uint8_t fields[] = {
        0, 0, 0x02, 0xc0,       /* clip 704 */
        0, 0, 0x02, 0x80,       /* filtered 640 */
        0, 0, 0, 243,           /* rows */
        0, 0, 0, 2,             /* filter */
    };

    for (unsigned n = 0; n < 2; n++) {
        Video from = video_start("-global sgi-mace.video-in-primary=pattern");
        Video to = video_start("-global sgi-mace.video-in-primary=pattern "
                               "-incoming defer");
        g_autofree char *path = g_build_filename(from.dir, "state", NULL);
        g_autofree char *uri = g_strdup_printf("file:%s", path);
        g_autofree char *data = NULL;
        uint64_t hclip = 144 | (uint64_t)847 << 10 | 640ULL << 20 |
                         2ULL << 39;
        uint8_t *at = NULL;
        gsize len;

        table_pages(&from, TABLE_IN, BUF_IN, 14);
        wr(&from, VOUT + ALPHA_EVEN, 1);
        wr(&from, VIN1 + LINE_WIDTH, 1280);
        wr(&from, VIN1 + HCLIP_ODD, hclip);
        wr(&from, VIN1 + HCLIP_EVEN, hclip);
        wr(&from, VIN1 + VCLIP_ODD, 0x10304411);
        wr(&from, VIN1 + VCLIP_EVEN, 0x10304411);
        wr(&from, VIN1 + CONFIG, IN_PRIMARY);
        wr(&from, VIN1 + CONTROL, 1);
        wr(&from, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
        qtest_clock_step(from.qts, lines_ns(262 + 100));
        sgi_migrate_stopped(from.qts, uri);
        g_assert_true(g_file_get_contents(path, &data, &len, NULL));
        for (gsize i = 0; i + sizeof(fields) <= len; i++) {
            if (!memcmp(data + i, fields, sizeof(fields))) {
                at = (uint8_t *)data + i;
                break;
            }
        }
        g_assert_nonnull(at);
        /* Clear the clip, then the filtered count. */
        memset(at + 4 * n, 0, 4);
        g_assert_true(g_file_set_contents(path, data, len, NULL));
        qtest_qmp_assert_success(to.qts,
            "{'execute':'migrate-incoming',"
            " 'arguments':{'uri':%s,'exit-on-error':false}}", uri);
        sgi_wait_migration(to.qts, "failed");
        g_assert_cmpint(unlink(path), ==, 0);
        video_stop(&to);
        video_stop(&from);
    }
}

/* A mipmap buffer's lines are wider than a narrow capture's pixels. */
static void test_migration_narrow_mipmap(void)
{
    Video from = video_start("-global sgi-mace.video-in-primary=pattern");
    Video to = video_start("-global sgi-mace.video-in-primary=pattern "
                           "-incoming defer");
    g_autofree char *path = g_build_filename(from.dir, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    uint64_t hclip = 136 | (uint64_t)199 << 10;    /* 64 pixels */

    table_pages(&from, TABLE_IN, BUF_IN, 6);
    wr(&from, VOUT + ALPHA_EVEN, 1);
    wr(&from, VIN1 + HCLIP_ODD, hclip);
    wr(&from, VIN1 + HCLIP_EVEN, hclip);
    wr(&from, VIN1 + VCLIP_ODD, 0x10004411);
    wr(&from, VIN1 + VCLIP_EVEN, 0x10004411);
    wr(&from, VIN1 + LINE_WIDTH, 1024);
    wr(&from, VIN1 + CONFIG, 3 | 1 << 10 | 3 << 14);
    wr(&from, VIN1 + CONTROL, 1);
    wr(&from, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 2);
    /* The first odd field has begun: the next starts 525 lines in. */
    qtest_clock_step(from.qts, lines_ns(525 + 100));
    g_assert_cmphex(rd(&from, VIN1 + NEXT_DESC) & 4, ==, 0);
    sgi_migrate_stopped(from.qts, uri);
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(to.qts, "completed");
    g_assert_cmpint(unlink(path), ==, 0);
    video_stop(&to);
    video_stop(&from);
}

/*
 * The three default captures IRIX programs, to its words: 32-bit RGBA, frames,
 * start-of-field count 3 at 525 lines and 2 at 625.
 */
static void test_default_capture(void)
{
    static const struct {
        bool pal;
        uint64_t hclip;
        unsigned width;
    } cases[] = {
        { false, 0x00000100280d3c90ULL, 640 },  /* 525 square */
        { true, 0x00000080300d5496ULL, 768 },   /* 625 square */
        { false, 0x00000000280c248aULL, 640 },  /* O2Cam */
    };

    for (unsigned n = 0; n < ARRAY_SIZE(cases); n++) {
        bool pal = cases[n].pal;
        unsigned rows = pal ? 576 : 480, bytes = 4 * cases[n].width;
        g_autofree char *dir = g_dir_make_tmp("mace-def-XXXXXX", NULL);
        g_autofree char *path = numbered_y4m(dir, 720, pal ? 576 : 486);
        g_autofree uint8_t *in = g_malloc(32 * 0x10000);
        uint64_t config = 3 | (pal ? 2 : 3) << 6;

        capture_frame(pal, path, cases[n].hclip, bytes, config, bytes, in);
        for (unsigned y = 0; y < rows; y++) {
            const uint8_t *row = in + y * bytes;
            int l = 1192 * row_luma(y);
            uint8_t expect[4] = {
                MIN(MAX((l + 1634 * 240 - 227712) >> 10, 0), 255),
                MIN(MAX((l - 832 * 240 - 401 * 90 + 139264) >> 10, 0), 255),
                MIN(MAX((l + 2066 * 90 - 283008) >> 10, 0), 255), 255,
            };

            g_assert_cmpmem(row, 4, expect, 4);
            g_assert_cmpmem(row + bytes - 4, 4, expect, 4);
        }
        g_assert_cmpint(unlink(path), ==, 0);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
}

/*
 * The default square-pixel output: 640 RGBA pixels filtered to 704 and
 * centred in the 720 of the line, black either side.
 */
static void test_default_output(void)
{
    static uint8_t out[2560];
    uint8_t in[1440];
    Video t = video_start("");

    memset(out, 200, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 720, 1, sizeof(in));
    loop_back(&t, OUT_RGBA, IN_YUV8, 1, sizeof(out));
    ram_write(&t, BUF_OUT, out, sizeof(out));
    wr(&t, VOUT + HCLIP_ODD, 0x000002b00486b043ULL);
    wr(&t, VOUT + ALPHA_ODD, 0x000002b00486b043ULL);
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
    ram_read(&t, BUF_IN, in, sizeof(in));
    for (unsigned i = 0; i < 720; i++) {
        g_assert_cmpuint(in[2 * i + 1], ==, i >= 8 && i < 712 ? 188 : 16);
    }
    video_stop(&t);
}

/* Where byte @x of line @y lies in a tiled buffer @across tiles wide. */
static unsigned tiled_at(unsigned across, unsigned x, unsigned y)
{
    return (y / 128 * across + x / 512) * 0x10000 + y % 128 * 512 + x % 512;
}

/* Level @k of the small levels, where the MACE page's tables put it. */
static void mark_level(uint8_t *want, unsigned tile, unsigned row,
                       unsigned byte, unsigned width, unsigned rows,
                       unsigned step, unsigned pair)
{
    for (unsigned r = 0; r < rows; r++) {
        for (unsigned f = 0; f < pair; f++) {
            unsigned at = (tile * 128 + row + r * step + f) * 512 + byte;

            for (unsigned i = 0; i < 2 * width; i += 2) {
                stw_be_p(want + at + i, 0xc210);
            }
        }
    }
}

/*
 * A black and white checkerboard captured into a mipmap buffer: level 0 keeps
 * it, every smaller level is mid grey and nothing else is written.
 */
static void test_mipmap(void)
{
    static const struct {
        unsigned mode, interleave, tiles, base, vclip;
    } cases[] = {
        { 2, 1, 7, 4, 0x09004411 },
        { 2, 0, 3, 2, 0x09004411 },
        { 3, 0, 6, 4, 0x10004411 },
    };
    g_autofree char *dir = g_dir_make_tmp("mace-mip-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "check.y4m", NULL);
    g_autoptr(GString) data = g_string_new("YUV4MPEG2 W720 H486 C422\nFRAME\n");
    g_autofree char *extra =
        g_strdup_printf("-global sgi-mace.video-in-primary=%s", path);

    for (unsigned i = 0; i < 720 * 486; i++) {
        g_string_append_c(data, (i + i / 720) & 1 ? 235 : 16);
    }
    for (unsigned i = 0; i < 720 * 486; i++) {
        g_string_append_c(data, 128);
    }
    g_assert_true(g_file_set_contents(path, data->str, data->len, NULL));

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        unsigned size = cases[i].tiles * 0x10000;
        g_autofree uint8_t *in = g_malloc(size);
        g_autofree uint8_t *want = g_malloc(size);
        Video t = video_start(extra);

        memset(in, 0xee, size);
        ram_write(&t, BUF_IN, in, size);
        table_pages(&t, TABLE_IN, BUF_IN, cases[i].tiles);
        wr(&t, VOUT + ALPHA_EVEN, 1);
        wr(&t, VIN1 + ALPHA_ODD, 0xff);
        wr(&t, VIN1 + HCLIP_ODD, 0xa1c88);
        wr(&t, VIN1 + HCLIP_EVEN, 0xa1c88);
        wr(&t, VIN1 + VCLIP_ODD, cases[i].vclip);
        wr(&t, VIN1 + VCLIP_EVEN, cases[i].vclip);
        wr(&t, VIN1 + LINE_WIDTH, 1024);
        wr(&t, VIN1 + CONFIG, 3 | 1 << 10 | cases[i].mode << 14 |
                              cases[i].interleave << 16);
        wr(&t, VIN1 + CONTROL, 1);
        wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 2);
        qtest_clock_step(t.qts, lines_ns(525 + 1000));
        ram_read(&t, BUF_IN, in, size);
        video_stop(&t);

        /* Level 0 is the lines of the odd field, the rest the same again. */
        memcpy(want, in, size);
        memset(want + cases[i].base * 0x10000, 0xee,
               size - cases[i].base * 0x10000);
        g_assert_cmphex(lduw_be_p(in) ^ lduw_be_p(in + 2), ==, 0x7fff);
        if (cases[i].mode == 2 && cases[i].interleave) {
            mark_level(want, 4, 0, 0, 256, 64, 2, 1);
            mark_level(want, 5, 0, 0, 128, 32, 2, 1);
            mark_level(want, 5, 64, 0, 64, 16, 2, 1);
            mark_level(want, 5, 66, 128, 32, 8, 4, 1);
            mark_level(want, 5, 70, 192, 16, 4, 8, 1);
            mark_level(want, 5, 78, 224, 8, 2, 16, 1);
            mark_level(want, 5, 94, 240, 4, 1, 32, 1);
        } else if (cases[i].mode == 2) {
            mark_level(want, 2, 0, 0, 256, 64, 1, 1);
            mark_level(want, 2, 64, 0, 128, 32, 1, 1);
            mark_level(want, 2, 96, 0, 64, 16, 1, 1);
            mark_level(want, 2, 97, 128, 32, 8, 2, 1);
            mark_level(want, 2, 99, 192, 16, 4, 4, 1);
            mark_level(want, 2, 103, 224, 8, 2, 8, 1);
            mark_level(want, 2, 111, 240, 4, 1, 16, 1);
        } else {
            /* 240 lines of 256: the black below them averages in. */
            g_assert_cmphex(lduw_be_p(in + 5 * 0x10000 + 79 * 512 + 240),
                            !=, 0xeeee);
            g_assert_cmphex(lduw_be_p(in + 5 * 0x10000 + 95 * 512 + 246),
                            !=, 0xeeee);
            g_assert_cmphex(lduw_be_p(in + 5 * 0x10000 + 111 * 512 + 240),
                            ==, 0xeeee);
            continue;
        }
        for (unsigned at = cases[i].base * 0x10000; at < size; at++) {
            if (in[at] != want[at]) {
                g_error("case %u byte 0x%x is 0x%02x, not 0x%02x",
                        i, at, in[at], want[at]);
            }
        }
    }
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static uint8_t speckle(unsigned x, unsigned y)
{
    return 16 + (7 * y + x / 16) % 200;
}

/* A frame captured into tiles: three across and four down. */
static void test_tiled_capture(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-tile-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "speckle.y4m", NULL);
    g_autoptr(GString) data = g_string_new("YUV4MPEG2 W720 H486 C422\nFRAME\n");
    g_autofree uint8_t *in = g_malloc(32 * 0x10000);

    for (unsigned y = 0; y < 486; y++) {
        for (unsigned x = 0; x < 720; x++) {
            g_string_append_c(data, speckle(x, y));
        }
    }
    for (unsigned i = 0; i < 720 * 486; i++) {
        g_string_append_c(data, 128);
    }
    g_assert_true(g_file_set_contents(path, data->str, data->len, NULL));
    capture_frame(false, path, 0x2d0d5c88ULL, 1440, IN_PRIMARY | 1 << 14,
                  512, in);
    for (unsigned y = 0; y < 480; y++) {
        for (unsigned x = 0; x < 720; x++) {
            g_assert_cmpuint(in[tiled_at(3, 2 * x + 1, y)], ==, speckle(x, y));
        }
    }
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * Play tiles two across: past the first row of tiles, as one field and as the
 * even field of a frame, which starts a line down and takes every other one.
 */
static void test_tiled_output(void)
{
    static const struct {
        unsigned rows, step, first;
    } cases[] = {
        { 130, 1, 0 },
        { 70, 2, 1 },
    };

    for (unsigned n = 0; n < ARRAY_SIZE(cases); n++) {
        unsigned rows = cases[n].rows, step = cases[n].step;
        Video t = video_start("");
        g_autofree uint8_t *in = g_malloc(rows * 720);

        table(&t, TABLE_IN, BUF_IN);
        input_clip(&t, 360, rows, 720);
        wr(&t, VOUT + FLD_OFFSET, cases[n].first * 512);
        loop_back(&t, OUT_YUV8 | 1 << 21 | (step - 1) << 20, IN_YUV8, rows,
                  720);
        table_pages(&t, TABLE_IN, BUF_IN, 2);
        table_pages(&t, TABLE_OUT, BUF_OUT, 4);
        for (unsigned y = 0; y < rows; y++) {
            unsigned line = cases[n].first + y * step;
            uint8_t row[720];

            for (unsigned i = 0; i < 720; i += 2) {
                row[i] = 128;
                row[i + 1] = speckle(i, y);
            }
            ram_write(&t, BUF_OUT + tiled_at(2, 0, line), row, 512);
            ram_write(&t, BUF_OUT + tiled_at(2, 512, line), row + 512, 208);
        }
        qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + rows + 2));
        g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
        ram_read(&t, BUF_IN, in, rows * 720);
        for (unsigned y = 0; y < rows; y++) {
            for (unsigned i = 0; i < 720; i += 2) {
                g_assert_cmpuint(in[y * 720 + i + 1], ==, speckle(i, y));
            }
        }
        video_stop(&t);
    }
}

/*
 * A table without a line's second tile ends the field.  An offset off the
 * 512-byte boundary is rounded down, with one message for the descriptor.
 */
static void test_tiled_errors(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-tiled-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", path);
    Video t = video_start(extra);

    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 360, 1, 720);
    wr(&t, VOUT + FLD_OFFSET, 8);
    loop_back(&t, OUT_YUV8 | 1 << 21, IN_YUV8, 1, 720);
    qtest_clock_step(t.qts, lines_ns(4 * 525));
    g_assert_cmphex(rd(&t, VOUT + STATUS) & CAUSE_BUFFER, ==, CAUSE_BUFFER);
    video_stop(&t);
    g_assert_cmpuint(count_lines(path, "not 512-byte aligned"), ==, 1);
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* At three quarters, 16 pixels make 10: the pairs IRIX counts on, not 12. */
static void test_zoom_count(void)
{
    Video t = video_start("");
    uint8_t out[32], in[32];
    uint64_t hclip = (IMAGE_X - 2) | (uint64_t)(IMAGE_X + 13) << 10 |
                     1ULL << 38 | 192ULL << 30;

    for (unsigned i = 0; i < sizeof(out); i++) {
        out[i] = i & 1 ? 100 : 128;
    }
    memset(in, 0xee, sizeof(in));
    ram_write(&t, BUF_IN, in, sizeof(in));
    ram_write(&t, BUF_OUT, out, sizeof(out));
    table(&t, TABLE_IN, BUF_IN);
    input_clip(&t, 16, 1, 24);
    wr(&t, VIN1 + HCLIP_ODD, hclip);
    wr(&t, VIN1 + HCLIP_EVEN, hclip);
    loop_back(&t, OUT_YUV8, IN_YUV8, 1, sizeof(out));
    qtest_clock_step(t.qts, lines_ns(262 + IMAGE_Y + 2));
    g_assert_cmphex(rd(&t, VIN1 + STATUS) & CAUSE_DONE, ==, CAUSE_DONE);
    ram_read(&t, BUF_IN, in, sizeof(in));
    for (unsigned i = 0; i < sizeof(in); i++) {
        g_assert_cmphex(in[i], ==, i < 20 ? out[i] : 0xee);
    }
    video_stop(&t);
}

/*
 * IRIX starts a capture by writing a frame's two descriptors back to back,
 * each with its own field offset: the first with DMA off, then on.  Both
 * fields have to arrive.  Turning DMA off drops what was not yet used.
 */
static void test_two_queued(void)
{
    for (unsigned stop = 0; stop < 2; stop++) {
        Video t = video_start("-global sgi-mace.video-in-primary=pattern");
        uint8_t in[64];

        memset(in, 0xee, sizeof(in));
        ram_write(&t, BUF_IN, in, sizeof(in));
        table(&t, TABLE_IN, BUF_IN);
        wr(&t, VOUT + ALPHA_EVEN, 1);
        input_clip(&t, 8, 2, 16);
        wr(&t, VIN1 + CONFIG, IN_PRIMARY | 1 << 16);
        wr(&t, VIN1 + FLD_OFFSET, 16);
        wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 2);
        wr(&t, VIN1 + CONTROL, 1);
        /* Copied at once, so a second write does not replace it. */
        g_assert_cmphex(rd(&t, VIN1 + NEXT_DESC) & 4, ==, 0);
        wr(&t, VIN1 + FLD_OFFSET, 0);
        wr(&t, VIN1 + NEXT_DESC, (RAM_DMA + TABLE_IN) | 4 | 3);
        if (stop) {
            wr(&t, VIN1 + CONTROL, 0);
            wr(&t, VIN1 + NEXT_DESC, 0);
            wr(&t, VIN1 + CONTROL, 1);
        }
        qtest_clock_step(t.qts, lines_ns(4 * 525));
        ram_read(&t, BUF_IN, in, sizeof(in));
        for (unsigned i = 0; i < sizeof(in); i++) {
            g_assert_cmphex(in[i], ==, stop ? 0xee : i & 1 ? 0xeb : 0x80);
        }
        video_stop(&t);
    }
}

/*
 * IRIX takes a chip for present when both halves of its probe read are
 * acknowledged, and hinv reports the module and camera from that alone.
 * With neither fitted, no probed address may acknowledge either way.
 */
static void test_av_absent_o2(void)
{
    static const uint8_t addresses[] = {
        ENCODER, DECODER, 0x68, 0xb6, CAMERA, EXPANDER, 0x40,
    };
    Video t = {
        .qts = qtest_init("-m 64M -M o2,register-test-profile=on"),
    };

    for (unsigned i = 0; i < ARRAY_SIZE(addresses); i++) {
        for (unsigned read = 0; read < 2; read++) {
            wr(&t, I2C_CONTROL, 5);
            wr(&t, I2C_DATA, addresses[i] | read);
            g_assert_cmphex(rd(&t, I2C_CONTROL) & I2C_NACK, ==, I2C_NACK);
            wr(&t, I2C_CONTROL, 0);
        }
    }
    qtest_quit(t.qts);
}

/* On the machine, the registers answer and the output interrupts CRIME. */
static void test_o2(void)
{
    QTestState *s = qtest_init("-m 64M -M o2,register-test-profile=on");

    g_assert_cmphex(qtest_readq(s, VOUT + ALPHA_EVEN), ==, 1ULL << 32);
    qtest_writeq(s, VOUT + HCLIP_ODD, HPAD);
    qtest_writeq(s, VOUT + ALPHA_ODD, HPAD);
    qtest_writeq(s, VOUT + VCLIP_ODD, VPAD_ODD);
    qtest_writeq(s, VOUT + HCLIP_EVEN, VPAD_EVEN);
    qtest_writeq(s, VOUT + CONTROL, CAUSE_VSYNC);
    g_assert_cmphex(qtest_readq(s, 0x14000010) & 7, ==, 0);
    qtest_writeq(s, VOUT + CONFIG, OUT_YUV8);
    g_assert_cmphex(qtest_readq(s, 0x14000010) & 7, ==, 4);
    qtest_quit(s);
}

/* CRIME names the channel whose DMA reaches unmatched RAM. */
static void test_o2_unmatched_dma(void)
{
    static const struct {
        bool output, stray_table;
        uint32_t status;
        bool input2;
    } cases[] = {
        { false, true, 0x02000081 },    /* input 1 reads its table */
        { false, false, 0x04000081 },   /* input 1 writes a line */
        { true, true, 0x02000085 },     /* output reads its table */
        { true, false, 0x02000085 },    /* output reads a line */
        { false, true, 0x02000083, true },  /* input 2 reads its table */
        { false, false, 0x04000083, true }, /* input 2 writes a line */
    };
    const uint64_t good = 0x40000000 + TABLE_IN;
    const uint64_t stray = 0x48001000;

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        uint64_t vin = VIN1;
        QTestState *s = qtest_init("-m 1G -M o2,register-test-profile=on,"
            "bank-profile=8x128m-synthetic "
            "-global sgi-mace.video-in-primary=pattern "
            "-global sgi-mace.video-in-secondary=pattern");
        bool stray_table = cases[i].stray_table;
        uint64_t table = stray_table ? stray : good;
        uint64_t hclip = (IMAGE_X - 2) | (uint64_t)(IMAGE_X + 5) << 10;
        uint64_t vclip = IMAGE_Y | (uint64_t)IMAGE_Y << 20;
        uint8_t words[64] = { 0x48, 0x00 };     /* its first page is stray */

        if (cases[i].input2) {
            vin = VIN2;
        }
        for (unsigned bank = 0; bank < 8; bank++) {
            qtest_writeq(s, 0x14000208 + 8 * bank, 0x100);
        }
        qtest_memwrite(s, good, words, sizeof(words));
        if (cases[i].output) {
            qtest_writeq(s, VOUT + HCLIP_ODD, HPAD);
            qtest_writeq(s, VOUT + ALPHA_ODD, HPAD);
            qtest_writeq(s, VOUT + VCLIP_ODD, VPAD_ODD);
            qtest_writeq(s, VOUT + HCLIP_EVEN, VPAD_EVEN);
            qtest_writeq(s, VOUT + LINE_WIDTH, 1 << 12 | 16);
            qtest_writeq(s, VOUT + CONFIG, OUT_YUV8);
            qtest_writeq(s, VOUT + NEXT_DESC, table | 4 | 1);
            qtest_writeq(s, VOUT + CONTROL, 1);
        } else {
            qtest_writeq(s, VOUT + ALPHA_EVEN, 1);  /* release the AB port */
            qtest_writeq(s, vin + LINE_WIDTH, 16);
            qtest_writeq(s, vin + HCLIP_ODD, hclip);
            qtest_writeq(s, vin + HCLIP_EVEN, hclip);
            qtest_writeq(s, vin + VCLIP_ODD, vclip);
            qtest_writeq(s, vin + VCLIP_EVEN, vclip);
            qtest_writeq(s, vin + CONFIG, IN_PRIMARY);
            qtest_writeq(s, vin + CONTROL, 1);
            qtest_writeq(s, vin + NEXT_DESC, table | 4 | 3);
        }
        qtest_clock_step(s, lines_ns(2 * 525));
        g_assert_cmphex(qtest_readq(s, 0x14000250), ==, cases[i].status);
        g_assert_true(qtest_readq(s, 0x14000010) & (1ULL << 21));
        qtest_quit(s);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sgi-mace-video/registers", test_registers);
    qtest_add_func("sgi-mace-video/o2-unmatched-dma",
                   test_o2_unmatched_dma);
    qtest_add_func("sgi-mace-video/output-fields", test_output_fields);
    qtest_add_func("sgi-mace-video/count-after-reset",
                   test_count_after_reset);
    qtest_add_func("sgi-mace-video/loopback-yuv", test_loopback_yuv);
    qtest_add_func("sgi-mace-video/loopback-rgba", test_loopback_rgba);
    qtest_add_func("sgi-mace-video/empty-descriptor", test_empty_descriptor);
    qtest_add_func("sgi-mace-video/lost-sync", test_lost_sync);
    qtest_add_func("sgi-mace-video/chroma-upsample", test_chroma_upsample);
    qtest_add_func("sgi-mace-video/migration", test_migration);
    qtest_add_func("sgi-mace-video/clips-ntsc", test_clips_ntsc);
    qtest_add_func("sgi-mace-video/clips-pal", test_clips_pal);
    qtest_add_func("sgi-mace-video/passthrough-pal", test_passthrough_pal);
    qtest_add_func("sgi-mace-video/square-capture", test_square_capture);
    qtest_add_func("sgi-mace-video/output-filter", test_output_filter);
    qtest_add_func("sgi-mace-video/notch", test_notch);
    qtest_add_func("sgi-mace-video/special-expansion", test_special_expansion);
    qtest_add_func("sgi-mace-video/output-refused", test_output_refused);
    qtest_add_func("sgi-mace-video/default-capture", test_default_capture);
    qtest_add_func("sgi-mace-video/default-output", test_default_output);
    qtest_add_func("sgi-mace-video/mipmap", test_mipmap);
    qtest_add_func("sgi-mace-video/tiled-capture", test_tiled_capture);
    qtest_add_func("sgi-mace-video/tiled-output", test_tiled_output);
    qtest_add_func("sgi-mace-video/tiled-errors", test_tiled_errors);
    qtest_add_func("sgi-mace-video/zoom-count", test_zoom_count);
    qtest_add_func("sgi-mace-video/two-queued", test_two_queued);
    qtest_add_func("sgi-mace-video/scalers", test_scalers);
    qtest_add_func("sgi-mace-video/scaled-lines", test_scaled_lines);
    qtest_add_func("sgi-mace-video/line-width", test_line_width);
    qtest_add_func("sgi-mace-video/combined-store", test_combined_store);
    qtest_add_func("sgi-mace-video/uneven-raster", test_uneven_raster);
    qtest_add_func("sgi-mace-video/width-mismatch", test_width_mismatch);
    qtest_add_func("sgi-mace-video/migration-empty-line",
                   test_migration_empty_line);
    qtest_add_func("sgi-mace-video/padding-change", test_padding_change);
    qtest_add_func("sgi-mace-video/extended-clamping", test_extended_clamping);
    qtest_add_func("sgi-mace-video/tiny-raster", test_tiny_raster);
    qtest_add_func("sgi-mace-video/unsupported", test_unsupported);
    qtest_add_func("sgi-mace-video/formats", test_formats);
    qtest_add_func("sgi-mace-video/output-5551", test_output_5551);
    qtest_add_func("sgi-mace-video/input-errors", test_input_errors);
    qtest_add_func("sgi-mace-video/migration-no-source",
                   test_migration_no_source);
    qtest_add_func("sgi-mace-video/pattern-input", test_pattern_input);
    qtest_add_func("sgi-mace-video/file-input", test_file_input);
    qtest_add_func("sgi-mace-video/genlock", test_genlock);
    qtest_add_func("sgi-mace-video/sink", test_sink);
    qtest_add_func("sgi-mace-video/av-reset", test_av_reset);
    for (unsigned i = 0; i < 6; i++) {
        static const char *const name[] = { "disable", "reset", "loss" };
        g_autofree char *path = g_strdup_printf("sgi-mace-video/cut-%s-%s",
            name[i / 2], i % 2 ? "after" : "before");

        qtest_add_data_func(path, GUINT_TO_POINTER(i), test_field_cut);
    }
    qtest_add_func("sgi-mace-video/both-inputs", test_both_inputs);
    qtest_add_func("sgi-mace-video/debug-read", test_debug_read);
    qtest_add_func("sgi-mace-video/refused-raster", test_refused_raster);
    qtest_add_func("sgi-mace-video/refused-input", test_refused_input);
    qtest_add_func("sgi-mace-video/migration-stale-fields",
                   test_migration_stale_fields);
    qtest_add_func("sgi-mace-video/migration-due-field",
                   test_migration_due_field);
    qtest_add_func("sgi-mace-video/migration-narrow-mipmap",
                   test_migration_narrow_mipmap);
    qtest_add_func("sgi-mace-video/av-migration", test_av_migration);
    qtest_add_func("sgi-mace-video/av-absent", test_av_absent);
    qtest_add_func("sgi-mace-video/av-detect", test_av_detect);
    qtest_add_func("sgi-mace-video/av-sense", test_av_sense);
    qtest_add_func("sgi-mace-video/av-tables", test_av_tables);
    qtest_add_func("sgi-mace-video/av-camera", test_av_camera);
    if (g_str_equal(qtest_get_arch(), "mips64") &&
        qtest_has_machine("o2")) {
        qtest_add_func("sgi-mace-video/av-absent-o2", test_av_absent_o2);
        qtest_add_func("sgi-mace-video/o2", test_o2);
    }
    return g_test_run();
}
