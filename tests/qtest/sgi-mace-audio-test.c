/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Firmware-free tests of the selected MACE/AD1843 functional contract. */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "memtx.h"

#define AUDIO 0x1f300000ULL
#define FIXTURE 0x1f3f0000ULL
#define PATH "/machine/peripheral/audio"

typedef struct AudioFixture {
    QTestState *qts;
    char *dir;
    char *ram;
    int fd;
} AudioFixture;

static const uint16_t reset_words[32] = {
    0xc001, 0, 0, 0x8888, 0x8888, 0x8888, 0x8888, 0x8888,
    0x8868, 0x8888, 0x8888, 0, 0, 0x8080, 0x8080, 0,
    0x00ff, 0xbb80, 0, 0x00ff, 0xbb80, 0, 0x00ff, 0xbb80,
    0, 0, 0, 0x00c0, 0xc400, 0, 0, 0,
};

static const uint16_t masks[32] = {
    0xc00f, 0x030f, 0xffff, 0x9f9f, 0x9f9f, 0x9f9f, 0x9f9f, 0x9f9f,
    0x9ffb, 0xbfbf, 0xbfbf, 0xbfbf, 0xbfbf, 0xbfbf, 0xbfbf, 0x0f0f,
    0xfcff, 0xffff, 0x01ff, 0xfcff, 0xffff, 0x01ff, 0xfcff, 0xffff,
    0x01ff, 0xc3f3, 0xcfff, 0x93d3, 0xffff, 0, 0, 0,
};

static AudioFixture fixture_start_config(const char *extra, bool o2)
{
    AudioFixture t = { 0 };

    t.dir = g_dir_make_tmp("mace-audio-XXXXXX", NULL);
    g_assert_nonnull(t.dir);
    t.ram = g_build_filename(t.dir, "ram", NULL);
    t.fd = g_open(t.ram, O_CREAT | O_EXCL | O_RDWR, 0600);
    g_assert_cmpint(t.fd, >=, 0);
    g_assert_cmpint(ftruncate(t.fd, o2 ? 1ULL << 30 : 64 * 1024), ==, 0);
    if (o2) {
        t.qts = qtest_initf("-M o2,register-test-profile=on,"
        "bank-profile=8x128m-synthetic,"
            "crime-profile=1.5,memory-backend=ram -m 1G -cpu R10000 "
            "-nodefaults -object memory-backend-file,id=ram,size=1G,"
            "mem-path=%s,share=on %s", t.ram, extra);
        return t;
    }
    t.qts = qtest_initf("-M none -cpu R10000 -nodefaults "
        "-object memory-backend-file,id=ram,size=64K,mem-path=%s,share=on "
        "-device sgi-mace-audio-test,id=audio,ram=/objects/ram/ram[0] "
        MEMTX_TEST_DEVICE " %s", t.ram, extra);
    qtest_sysbus_mmio_map(t.qts, PATH, 0, AUDIO);
    qtest_sysbus_mmio_map(t.qts, PATH, 1, FIXTURE);
    qtest_irq_intercept_out(t.qts, PATH);
    qtest_writeq(t.qts, FIXTURE + 0x188, 0x40000000);
    return t;
}

static AudioFixture fixture_start(const char *extra)
{
    return fixture_start_config(extra, false);
}

static void fixture_stop(AudioFixture *t)
{
    qtest_quit(t->qts);
    close(t->fd);
    g_assert_cmpint(unlink(t->ram), ==, 0);
    g_assert_cmpint(rmdir(t->dir), ==, 0);
    g_free(t->ram);
    g_free(t->dir);
}

static uint16_t raw(AudioFixture *t, unsigned reg)
{
    return qtest_readq(t->qts, FIXTURE + 0x200 + reg * 8);
}

static uint64_t observe(AudioFixture *t, unsigned offset)
{
    return qtest_readq(t->qts, FIXTURE + offset);
}

/* A channel's time stamp pair holds MSC above UST. */
static uint32_t msc(AudioFixture *t, unsigned channel)
{
    return observe(t, 0x400 + channel * 8) >> 32;
}

static void step(AudioFixture *t, int64_t ns)
{
    qtest_clock_step(t->qts, ns);
}

static void next_serial(AudioFixture *t)
{
    uint64_t now = observe(t, 0x180);
    uint64_t next = observe(t, 0x178);

    g_assert_cmpuint(next, !=, INT64_MAX);
    g_assert_cmpuint(next, >=, now);
    step(t, next - now);
}

static void before_stage(AudioFixture *t, unsigned stage, unsigned group)
{
    for (unsigned i = 0; i < 24; i++) {
        if (observe(t, 0x160) == group * 8 + stage) {
            return;
        }
        next_serial(t);
    }
    g_assert_not_reached();
}

static void codec_set(AudioFixture *t, unsigned reg, uint16_t value)
{
    qtest_writeq(t->qts, AUDIO + 8, (reg << 17) | value);
    step(t, 80000);
}

static uint16_t codec_get(AudioFixture *t, unsigned reg)
{
    qtest_writeq(t->qts, AUDIO + 8, (reg << 17) | 0x10000);
    step(t, 80000);
    return qtest_readq(t->qts, AUDIO + 0x18);
}

static void codec_init(AudioFixture *t)
{
    step(t, 100);
    qtest_writeq(t->qts, AUDIO, 0);
    step(t, 400000);
    g_assert_cmphex(raw(t, 0), ==, 0x4001);
    g_assert_cmphex(qtest_readq(t->qts, AUDIO), ==, 2);
}

static void codec_power(AudioFixture *t)
{
    codec_init(t);
    codec_set(t, 28, 0x4400);
    step(t, 474000000);
    g_assert_cmphex(raw(t, 0), ==, 1);
}

static void memory_pair(AudioFixture *t, unsigned offset,
                         uint32_t left, uint32_t right)
{
    uint8_t data[8];

    stl_be_p(data, left);
    stl_be_p(data + 4, right);
    g_assert_cmpint(pwrite(t->fd, data, sizeof(data), offset), ==,
                    sizeof(data));
}

static void controller_registers(void)
{
    AudioFixture t = fixture_start("");
    uint64_t value;

    for (unsigned alias = 0; alias < 4; alias++) {
        uint64_t addr = AUDIO + alias * 0x1780;

        g_assert_cmphex(qtest_readq(t.qts, addr), ==, 3);
        g_assert_cmphex(qtest_readq(t.qts, addr + 8), ==, 0x10000);
        g_assert_cmphex(qtest_readl(t.qts, addr), ==, 0);
        g_assert_cmphex(qtest_readl(t.qts, addr + 4), ==, 3);
        for (unsigned reg = 2; reg < 16; reg++) {
            g_assert_cmphex(qtest_readq(t.qts, addr + 8 * reg), ==,
                            reg >= 4 && !(reg & 3) ? 0x400 : 0);
        }
    }
    qtest_writeq(t.qts, FIXTURE + 0x148, 3);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 0x1800003);
    qtest_writel(t.qts, AUDIO, 0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 0x1800003);
    qtest_writel(t.qts, AUDIO + 4, 0x1000001);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 0x1000003);
    qtest_writeq(t.qts, AUDIO + 0x18, 0xffff);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, 0);
    qtest_writeq(t.qts, AUDIO + 0x10, UINT64_MAX);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x10), ==, 0xffff);
    for (unsigned size = 1; size <= 2; size++) {
        memtx_store(t.qts, AUDIO + 4, 0, size);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 0x1000003);
    }
    memtx_store(t.qts, AUDIO + 5, 0, 4);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 0x1000003);
    memtx_load(t.qts, AUDIO + 3, &value, 8);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, 0);
    fixture_stop(&t);
}

/* Observed events are timed one by one; idle ones only by a slow tick. */
static void expect_timer(AudioFixture *t, bool observed)
{
    uint64_t wait;

    g_assert_cmpuint(observe(t, 0x380), ==, 1);
    wait = observe(t, 0x390);
    if (observed) {
        g_assert_cmpuint(wait, <, 1000000);
    } else {
        g_assert_cmpuint(wait, >=, 50000000);
        g_assert_cmpuint(wait, <=, 100000000);
    }
}

static void idle_events_deferred(void)
{
    AudioFixture t = fixture_start("");

    codec_init(&t);
    step(&t, 1000000);
    /* Idle: the next access replays the elapsed events. */
    expect_timer(&t, false);
    g_assert_cmpuint(observe(&t, 0x178), >, observe(&t, 0x180));
    qtest_writeq(t.qts, AUDIO + 0x10, 1);
    expect_timer(&t, true);
    qtest_writeq(t.qts, AUDIO + 0x10, 0);
    expect_timer(&t, false);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    expect_timer(&t, true);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    expect_timer(&t, false);
    qtest_writeq(t.qts, FIXTURE + 0x388, 1);
    expect_timer(&t, true);
    qtest_writeq(t.qts, FIXTURE + 0x388, 0);
    expect_timer(&t, false);
    /* A playback ring with data is observed while its DAC runs. */
    codec_set(&t, 28, 0x4400);
    step(&t, 474000000);
    codec_set(&t, 26, 0x150);
    codec_set(&t, 27, 0x100);
    qtest_writeq(t.qts, AUDIO + 0x40, 0);
    qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x280);
    expect_timer(&t, true);
    fixture_stop(&t);
}

static void idle_matches_timed(void)
{
    AudioFixture idle = fixture_start("");
    AudioFixture timed = fixture_start("");
    uint64_t state[] = { 0x150, 0x158, 0x160, 0x178, 0x500, 0x540, 0x580 };

    codec_init(&idle);
    codec_init(&timed);
    /* A pending interrupt mask keeps the timer armed on one side only. */
    qtest_writeq(timed.qts, AUDIO + 0x10, 1);
    step(&idle, 5000000);
    step(&timed, 5000000);
    expect_timer(&idle, false);
    expect_timer(&timed, true);
    for (unsigned i = 0; i < ARRAY_SIZE(state); i++) {
        g_assert_cmpuint(observe(&idle, state[i]), ==,
                         observe(&timed, state[i]));
    }
    fixture_stop(&idle);
    fixture_stop(&timed);
}

static void codec_registers(void)
{
    AudioFixture t = fixture_start("");

    for (unsigned reg = 0; reg < 32; reg++) {
        g_assert_cmphex(raw(&t, reg), ==, reset_words[reg]);
    }
    qtest_writeq(t.qts, AUDIO + 8, (2 << 17) | 0xffff);
    step(&t, 1000000);
    g_assert_cmphex(raw(&t, 2), ==, 0);
    codec_init(&t);
    codec_set(&t, 2, 0xffff);
    g_assert_cmphex(raw(&t, 2), ==, 0);
    codec_set(&t, 28, 0x7c00);
    step(&t, 474000000);
    for (unsigned reg = 2; reg < 32; reg++) {
        if (reg == 27 || reg == 28) {
            continue;
        }
        codec_set(&t, reg, 0xffff);
        g_assert_cmphex(raw(&t, reg) & ~masks[reg], ==, 0);
        if (reg == 2 || (reg >= 11 && reg <= 26 &&
                         reg != 18 && reg != 21 && reg != 24)) {
            g_assert_cmphex(raw(&t, reg), ==, masks[reg]);
        }
    }
    for (unsigned reg = 29; reg < 32; reg++) {
        g_assert_cmphex(codec_get(&t, reg), ==, 0);
    }
    qtest_writeq(t.qts, AUDIO + 8, (64 << 17) | 0x1234);
    step(&t, 80000);
    g_assert_cmphex(raw(&t, 0), ==, 1);
    codec_set(&t, 25, 0);
    codec_set(&t, 26, 0);
    codec_set(&t, 27, 0);
    for (unsigned reg = 3; reg <= 10; reg++) {
        codec_set(&t, reg, 0);
        g_assert_cmphex(raw(&t, reg) & (reg == 8 ? 0xff00 : 0xffff), ==,
                        reset_words[reg] & (reg == 8 ? 0xff00 : 0xffff));
    }
    fixture_stop(&t);
}

static void power_timing(void)
{
    AudioFixture t = fixture_start("");
    uint64_t time;

    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 0);
    for (unsigned i = 0; i < 32; i++) {
        g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 2);
    }
    step(&t, 399999);
    g_assert_cmphex(raw(&t, 0), ==, 0xc001);
    step(&t, 1);
    g_assert_cmphex(raw(&t, 0), ==, 0x4001);
    before_stage(&t, 5, 0);
    qtest_writeq(t.qts, AUDIO + 8, 0x10000);
    /* Latch a power write and observe its commit deadline exactly. */
    before_stage(&t, 1, 1);
    qtest_writeq(t.qts, AUDIO + 8, (28 << 17) | 0x0400);
    next_serial(&t);
    before_stage(&t, 5, 1);
    time = observe(&t, 0x178);
    next_serial(&t);
    g_assert_cmphex(raw(&t, 28) & 0xc000, ==, 0x4000);
    codec_set(&t, 28, 0x8400);
    g_assert_cmphex(raw(&t, 28) & 0x8000, ==, 0);
    /* Stop retrying the rejected write before startup completes. */
    qtest_writeq(t.qts, AUDIO + 8, 0x10000);
    step(&t, time + 474000000 - observe(&t, 0x180) - 1);
    g_assert_cmphex(raw(&t, 0) & 0x4000, ==, 0x4000);
    step(&t, 1);
    g_assert_cmphex(raw(&t, 0), ==, 1);
    codec_set(&t, 28, 0x8400);
    g_assert_cmphex(raw(&t, 0), ==, 0x4001);
    step(&t, 5000000);
    codec_set(&t, 28, 0x0400);
    step(&t, 470000000);
    g_assert_cmphex(raw(&t, 0), ==, 1);
    qtest_writeq(t.qts, AUDIO, 1);
    g_assert_cmphex(raw(&t, 0), ==, 0xc001);
    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 0);
    step(&t, 400000);
    codec_set(&t, 28, 0x0400);
    step(&t, 100000000);
    qtest_writeq(t.qts, AUDIO, 1);
    step(&t, 500000000);
    g_assert_cmphex(raw(&t, 0), ==, 0xc001);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 1);
    fixture_stop(&t);
}

static void response_pipeline(void)
{
    AudioFixture t = fixture_start("");
    uint16_t before;

    codec_power(&t);
    codec_set(&t, 2, 0x1234);
    codec_get(&t, 17);
    before = qtest_readq(t.qts, AUDIO + 0x18);
    before_stage(&t, 1, 0);
    qtest_writeq(t.qts, AUDIO + 8, (2 << 17) | 0xabcd);
    next_serial(&t);
    qtest_writeq(t.qts, AUDIO + 8, (17 << 17) | 0x10000);
    g_assert_cmphex(raw(&t, 2), ==, 0x1234);
    for (unsigned i = 0; i < 64; i++) {
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, before);
    }
    before_stage(&t, 5, 0);
    next_serial(&t);
    g_assert_cmphex(raw(&t, 2), ==, 0xabcd);
    before_stage(&t, 2, 1);
    next_serial(&t);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, 0x1234);
    qtest_writeq(t.qts, AUDIO + 0x10, 0x1000);
    g_assert_cmphex(observe(&t, 0x190) & 1, ==, 1);
    qtest_writeq(t.qts, FIXTURE + 0x198, 1);
    g_assert_true(qtest_get_irq(t.qts, 0));
    qtest_writeq(t.qts, AUDIO + 0x10, 0);
    g_assert_false(qtest_get_irq(t.qts, 0));
    codec_set(&t, 26, 0x40);
    g_assert_cmphex(raw(&t, 26), ==, 0x40);
    codec_set(&t, 26, 0xe0);
    g_assert_cmpuint(observe(&t, 0x158), ==, 16384000);
    fixture_stop(&t);
}

static void thresholds(void)
{
    AudioFixture t = fixture_start("");

    for (unsigned channel = 0; channel < 3; channel++) {
        unsigned control = 0x20 + 0x20 * channel;

        for (unsigned mode = 0; mode < 8; mode++) {
            for (unsigned blocks = 0; blocks <= 127; blocks++) {
                bool expected = mode >= 1 && mode <= 3 ?
                    (channel ? blocks < 32 * mode : blocks >= 32 * mode) :
                    mode == 4 ? blocks == 0 : mode == 5 ? blocks != 0 :
                    mode == 6 ? blocks == 127 : mode == 7 ? blocks != 127 :
                    false;

                qtest_writeq(t.qts, AUDIO + control, mode << 5);
                qtest_writeq(t.qts, AUDIO + control + 8, 0);
                qtest_writeq(t.qts, AUDIO + control + 16, blocks * 32);
                g_assert_cmphex(qtest_readq(t.qts, AUDIO + control + 24), ==,
                                blocks * 32);
                g_assert_cmpint(!!(observe(&t, 0x190) &
                                   (1 << (2 + channel * 2))), ==, expected);
            }
        }
        qtest_writeq(t.qts, AUDIO + control, 0x400);
        qtest_writeq(t.qts, AUDIO + control + 8, 0xfe0);
        qtest_writeq(t.qts, AUDIO + control + 16, 0xfe0);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + control + 8), ==, 0);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + control + 16), ==, 0);
        g_assert_cmphex(observe(&t, 0x190) & (3 << (2 + channel * 2)), ==, 0);
    }
    qtest_writeq(t.qts, AUDIO + 0x20, 0);
    qtest_writeq(t.qts, FIXTURE + 0x188, 0x80000000);
    g_assert_cmphex(observe(&t, 0x188), ==, 0x80000000);
    qtest_writeq(t.qts, FIXTURE + 0x188, 0x40000001);
    g_assert_cmphex(observe(&t, 0x188), ==, 0x40000001);
    fixture_stop(&t);
}

static void rates_and_domains(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 26, 0x10);
    codec_set(&t, 28, 0x7c00);
    codec_set(&t, 17, 12000);
    codec_set(&t, 20, 24000);
    codec_set(&t, 23, 32000);
    codec_set(&t, 15, 0x0919);
    g_assert_cmphex(raw(&t, 15), ==, 0x0909);
    codec_set(&t, 27, 0x303);
    g_assert_cmphex(raw(&t, 27), ==, 0xc0);
    codec_set(&t, 15, 0x0905);
    codec_set(&t, 27, 0x303);
    g_assert_cmphex(raw(&t, 27), ==, 0x303);
    codec_set(&t, 27, 0x301);
    g_assert_cmphex(raw(&t, 27), ==, 0x303);
    codec_set(&t, 27, 0x300);
    g_assert_cmphex(raw(&t, 27), ==, 0x300);
    codec_set(&t, 25, 0x8000);
    g_assert_cmphex(raw(&t, 25), ==, 0);
    codec_set(&t, 27, 0);
    codec_set(&t, 25, 0x8000);
    codec_set(&t, 27, 0x200);
    g_assert_cmphex(raw(&t, 27), ==, 0);
    codec_set(&t, 25, 0);
    codec_set(&t, 26, 0);
    codec_set(&t, 15, 0x0101);
    codec_set(&t, 17, 49000);
    codec_set(&t, 27, 0x100);
    g_assert_cmphex(raw(&t, 27), ==, 0x100);
    codec_set(&t, 17, 49001);
    g_assert_cmpuint(raw(&t, 17), ==, 49000);
    codec_set(&t, 27, 0x8100);
    codec_set(&t, 17, 54000);
    g_assert_cmpuint(raw(&t, 17), ==, 54000);
    codec_set(&t, 17, 54001);
    g_assert_cmpuint(raw(&t, 17), ==, 54000);
    codec_set(&t, 27, 0);
    codec_set(&t, 16, 0x8000);
    codec_set(&t, 27, 0x100);
    g_assert_cmphex(raw(&t, 27), ==, 0);
    codec_set(&t, 16, 0);
    codec_set(&t, 17, 24000);
    for (unsigned converter = 0; converter < 4; converter++) {
        unsigned bit = converter < 2 ? converter : converter + 6;
        unsigned selector_shift = converter < 2 ? converter * 2 :
                                  8 + (converter - 2) * 2;

        codec_set(&t, 27, 0);
        codec_set(&t, 15, 1 << selector_shift);
        codec_set(&t, 25, 1 << bit);
        codec_set(&t, 27, 1 << bit);
        g_assert_cmphex(raw(&t, 27), ==, 1 << bit);
        codec_set(&t, 17, 24001);
        g_assert_cmpuint(raw(&t, 17), ==, 24000);
        codec_set(&t, 27, 0);
        codec_set(&t, 17, 24001);
        codec_set(&t, 27, 1 << bit);
        g_assert_cmphex(raw(&t, 27), ==, 0);
        codec_set(&t, 17, 24000);
        codec_set(&t, 16, 0x0800);
        codec_set(&t, 27, 1 << bit);
        g_assert_cmphex(raw(&t, 27), ==, 0);
        codec_set(&t, 16, 0);
        codec_set(&t, 25, 0);
    }
    fixture_stop(&t);
}

static void serial_start_and_status(void)
{
    AudioFixture t = fixture_start("");
    uint64_t start_frame;
    uint16_t snapshot;

    codec_power(&t);
    codec_set(&t, 26, 0x100);
    before_stage(&t, 1, 0);
    qtest_writeq(t.qts, AUDIO + 8, (27 << 17) | 0x100);
    next_serial(&t);
    before_stage(&t, 5, 0);
    next_serial(&t);
    start_frame = observe(&t, 0x150);
    g_assert_cmpuint((observe(&t, 0x170) >> 16) & 255, ==, 6);
    while (observe(&t, 0x150) < start_frame + 5) {
        next_serial(&t);
    }
    g_assert_cmpuint((observe(&t, 0x170) >> 16) & 255, ==, 1);
    g_assert_cmphex(raw(&t, 1) & 0x100, ==, 0);
    while (observe(&t, 0x150) < start_frame + 6) {
        next_serial(&t);
    }
    g_assert_cmpuint((observe(&t, 0x170) >> 16) & 255, ==, 0);
    codec_set(&t, 27, 0);
    codec_set(&t, 26, 0x40);
    codec_set(&t, 27, 3);
    qtest_writeq(t.qts, FIXTURE, 35000);
    qtest_writeq(t.qts, FIXTURE + 8, 30000);
    step(&t, 1000000);
    g_assert_cmphex(raw(&t, 1) & 15, ==, 6);
    before_stage(&t, 1, 0);
    snapshot = raw(&t, 1);
    qtest_writeq(t.qts, AUDIO + 8, (1 << 17) | 0x10000);
    next_serial(&t);
    g_assert_cmphex(raw(&t, 1), ==, 0);
    qtest_writeq(t.qts, AUDIO + 8, (17 << 17) | 0x10000);
    before_stage(&t, 2, 0);
    next_serial(&t);
    before_stage(&t, 2, 0);
    next_serial(&t);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, snapshot);
    g_assert_cmphex(raw(&t, 1) & 15, ==, 6);
    for (unsigned attempt = 0; attempt < 2; attempt++) {
        before_stage(&t, 1, 0);
        qtest_writeq(t.qts, AUDIO + 8, (1 << 17) |
                      (attempt ? 0xffff : 0));
        next_serial(&t);
        qtest_writeq(t.qts, AUDIO + 8, (17 << 17) | 0x10000);
        before_stage(&t, 5, 0);
        snapshot = raw(&t, 1);
        next_serial(&t);
        g_assert_cmphex(raw(&t, 1), ==, 0);
        before_stage(&t, 2, 0);
        next_serial(&t);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, snapshot);
        step(&t, 50000);
        g_assert_cmphex(raw(&t, 1) & 15, ==, 6);
    }
    codec_set(&t, 27, 0);
    g_assert_cmphex(raw(&t, 1), ==, 0);
    fixture_stop(&t);
}

static void dma_formats(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned format = 0; format < 4; format++) {
        uint16_t left = format == 0 ? 0xe100 : format == 1 ? 12345 :
                        format == 2 ? 0x9b00 : 0xb600;
        uint16_t right = format == 0 ? 0x2600 : format == 1 ? -23456 :
                         format == 2 ? 0x1b00 : 0x3600;
        uint8_t data[32];

        for (unsigned i = 0; i < 127 * 4; i++) {
            memory_pair(&t, 0x1000 + i * 8,
                          ((uint32_t)(int32_t)(int16_t)left << 8) | 0x12,
                          ((uint32_t)(int32_t)(int16_t)right << 8) | 0x34);
        }
        codec_set(&t, 25, 0xa0);
        codec_set(&t, 26, 0x50 | (format << 8) | format | (format << 2));
        qtest_writeq(t.qts, AUDIO + 0x40, 0);
        qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
        codec_set(&t, 27, 0x103);
        step(&t, 2000000);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), !=, 0);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), !=, 0);
        g_assert_cmpint(pread(t.fd, data, sizeof(data), 0x100), ==,
                        sizeof(data));
        for (unsigned i = 0; i < 4; i++) {
            uint32_t got_left = ldl_be_p(data + i * 8);
            uint32_t got_right = ldl_be_p(data + i * 8 + 4);

            g_assert_cmphex(got_left & 255, ==, 255);
            g_assert_cmphex(got_right & 255, ==, 255);
            g_assert_cmphex((got_left >> 8) & 0xffff, ==, left);
            g_assert_cmphex((got_right >> 8) & 0xffff, ==, right);
        }
        qtest_writeq(t.qts, AUDIO + 0x40, 0);
        unsigned frozen = qtest_readq(t.qts, AUDIO + 0x48);
        uint32_t frozen_msc = msc(&t, 1);
        step(&t, 500000);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), ==, frozen);
        g_assert_cmpuint(msc(&t, 1), >, frozen_msc);
        codec_set(&t, 27, 0);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x400);
    }
    fixture_stop(&t);
}

static void power_on_presence(void)
{
    AudioFixture t = fixture_start("");

    /* The PROM, IRIX and NetBSD read bit 1 before writing anything. */
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 3);
    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 1);
    qtest_writeq(t.qts, AUDIO, 0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 2);
    step(&t, 400000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 2);
    /* A reset asserted from released state stops the clock again. */
    qtest_writeq(t.qts, AUDIO, 1);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 1);
    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 0);
    step(&t, 399999);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 0);
    step(&t, 80001);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO), ==, 2);
    fixture_stop(&t);
}

static void init_write_window(void)
{
    AudioFixture t = fixture_start("");

    /*
     * Guests write register 26 at 100-170 us and register 28 380-480 us
     * later; the model clears INIT at 400 us, between the two.
     */
    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 0);
    step(&t, 100000);
    qtest_writeq(t.qts, AUDIO + 8, (26 << 17) | 0x0595);
    step(&t, 376000);
    qtest_writeq(t.qts, AUDIO + 8, (28 << 17) | 0x4400);
    step(&t, 80000);
    g_assert_cmphex(raw(&t, 26), ==, 0x0595);
    fixture_stop(&t);
}

static void ring_low_offsets(void)
{
    for (unsigned policy = 0; policy < 2; policy++) {
        AudioFixture t = fixture_start(policy ?
            "-global sgi-mace-audio-test.ring-offsets=1" : "");
        uint8_t data[32];

        /* The PROM's ring base is a RAM offset below 0x40000000. */
        qtest_writeq(t.qts, FIXTURE + 0x188, 0);
        codec_power(&t);
        for (unsigned i = 0; i < 127 * 4; i++) {
            memory_pair(&t, 0x1000 + i * 8, (12345 << 8) | 0x12,
                        ((uint32_t)-23456 << 8) | 0x34);
        }
        codec_set(&t, 25, 0xa0);
        codec_set(&t, 26, 0x155);
        qtest_writeq(t.qts, AUDIO + 0x40, 0);
        qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
        codec_set(&t, 27, 0x103);
        step(&t, 2000000);
        if (!policy) {
            g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), ==, 0);
            g_assert_cmpuint((observe(&t, 0x168) >> 8) & 255, ==, 2);
        } else {
            g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), !=, 0);
            g_assert_cmpuint((observe(&t, 0x168) >> 8) & 255, ==, 0);
            g_assert_cmpint(pread(t.fd, data, sizeof(data), 0x100), ==,
                            sizeof(data));
            g_assert_cmphex((ldl_be_p(data) >> 8) & 0xffff, ==, 12345);
        }
        fixture_stop(&t);
    }
}

static unsigned g711_table_character(unsigned format, unsigned interval)
{
    return format == 2 ? 255 - interval : (128 + interval) ^ 0x55;
}

static void g711_capture_check(AudioFixture *t, int32_t left, int32_t right,
                                unsigned left_code, unsigned right_code)
{
    uint8_t data[32];
    unsigned codes[2] = { left_code, right_code };

    qtest_writeq(t->qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t->qts, FIXTURE, left);
    qtest_writeq(t->qts, FIXTURE + 8, right);
    step(t, 100000);
    qtest_writeq(t->qts, AUDIO + 0x20, 0x200);
    step(t, 125000);
    g_assert_cmpuint(qtest_readq(t->qts, AUDIO + 0x30), >=, 32);
    g_assert_cmpint(pread(t->fd, data, sizeof(data), 0), ==, sizeof(data));
    for (unsigned pair = 0; pair < 4; pair++) {
        for (unsigned side = 0; side < 2; side++) {
            uint32_t expected = (codes[side] & 128 ? 0xff000000U : 0) |
                                (codes[side] << 16) | 255;
            uint32_t actual = ldl_be_p(data + pair * 8 + side * 4);

            if (actual != expected) {
                g_test_message("input %d/%d, character %02x/%02x, pair %u",
                               left, right, left_code, right_code, pair);
            }
            g_assert_cmphex(actual, ==, expected);
        }
    }
}

static void g711_encoding(void)
{
    /* G.711 tables 1a/1b/2a/2b: normalized upper decisions and widths. */
    static const unsigned a_ranges[][2] = {
        { 64, 2 }, { 128, 4 }, { 256, 8 }, { 512, 16 },
        { 1024, 32 }, { 2048, 64 }, { 4096, 128 },
    };
    static const unsigned mu_ranges[][2] = {
        { 1, 1 }, { 31, 2 }, { 95, 4 }, { 223, 8 }, { 479, 16 },
        { 991, 32 }, { 2015, 64 }, { 4063, 128 }, { 8159, 256 },
    };
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned format = 2; format < 4; format++) {
        const unsigned (*ranges)[2] = format == 2 ? mu_ranges : a_ranges;
        unsigned groups = format == 2 ? ARRAY_SIZE(mu_ranges) :
                                       ARRAY_SIZE(a_ranges);
        unsigned scale = format == 2 ? 4 : 8;
        unsigned lower = 0, intervals = 0;
        int32_t decisions[129], levels[128];
        unsigned positive = format == 2 ? 0xcf : 0x95;
        int32_t interior = format == 2 ? 896 : 2056;
        uint8_t playback[0xfe0];

        g_test_message("G.711 format %u", format);
        codec_set(&t, 27, 0);
        codec_set(&t, 25, 0);
        codec_set(&t, 26, 0x50 | format | (format << 2));
        codec_set(&t, 27, 0x83);
        step(&t, 500000);
        g711_capture_check(&t, interior, -interior, positive, positive ^ 128);
        interior = format == 2 ? 893 : 2050;
        g711_capture_check(&t, interior, -interior, positive, positive ^ 128);
        for (unsigned group = 0; group < groups; group++) {
            unsigned width = ranges[group][1];

            for (; lower < ranges[group][0]; lower += width) {
                g_assert_cmpuint(intervals, <, 128);
                decisions[intervals] = lower * scale;
                levels[intervals] = (2 * lower + width) * scale / 2;
                intervals++;
            }
        }
        g_assert_cmpuint(intervals, ==, 128);
        decisions[128] = lower * scale;
        if (format == 2) {
            levels[0] = 0;
        }
        for (unsigned interval = 0; interval < intervals; interval++) {
            int32_t first = decisions[interval] + 1;
            int32_t last = decisions[interval + 1] - 1;
            unsigned code = g711_table_character(format, interval);

            g711_capture_check(&t, first, -first, code, code ^ 128);
            g711_capture_check(&t, last, -last, code, code ^ 128);
            if (interval) {
                int32_t boundary = decisions[interval];
                int32_t below = boundary - levels[interval - 1];
                int32_t above = levels[interval] - boundary;
                unsigned previous = g711_table_character(format, interval - 1);
                unsigned selected = below < above ? previous :
                    above < below ? code : MIN(previous, code);

                g711_capture_check(&t, boundary, -boundary, selected,
                                     selected ^ 128);
            }
        }
        positive = g711_table_character(format, 0);
        g711_capture_check(&t, 0, 0, positive, positive);
        positive = g711_table_character(format, 127);
        g711_capture_check(&t, decisions[128], -decisions[128],
                             positive, positive ^ 128);
        g711_capture_check(&t, INT16_MAX, INT16_MIN, positive, positive ^ 128);
        g711_capture_check(&t, 40000, -40000, positive, positive ^ 128);

        /* Check strict interiors through real signed16 DAC serial DMA too. */
        codec_set(&t, 27, 0);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x400);
        interior = format == 2 ? 896 : 2056;
        positive = format == 2 ? 0xcf : 0x95;
        for (unsigned offset = 0; offset < sizeof(playback); offset += 8) {
            stl_be_p(playback + offset, ((uint32_t)interior << 8) | 0x12);
            stl_be_p(playback + offset + 4, ((uint32_t)-interior << 8) | 0x34);
        }
        g_assert_cmpint(pwrite(t.fd, playback, sizeof(playback), 0x1000), ==,
                        sizeof(playback));
        codec_set(&t, 25, 0xa0);
        codec_set(&t, 26, 0x150 | format | (format << 2));
        qtest_writeq(t.qts, AUDIO + 0x40, 0);
        qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
        codec_set(&t, 27, 0x103);
        step(&t, 2000000);
        g711_capture_check(&t, interior, -interior, positive, positive ^ 128);
        codec_set(&t, 27, 0);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x400);
    }
    fixture_stop(&t);
}

static void capture_nodes(void)
{
    AudioFixture t = fixture_start("");
    uint8_t data[32];

    codec_power(&t);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 0x93);
    for (unsigned source = 0; source < 6; source++) {
        unsigned node = source == 0 ? 0 : source == 1 ? 4 :
                        source == 5 ? 5 : source - 1;

        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        qtest_writeq(t.qts, FIXTURE + node * 16, 1000 + source * 100);
        qtest_writeq(t.qts, FIXTURE + node * 16 + 8, -2000 - source * 100);
        codec_set(&t, 2, (source << 13) | (source << 5));
        step(&t, 200000);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
        step(&t, 100000);
        g_assert_cmpint(pread(t.fd, data, sizeof(data), 0), ==, sizeof(data));
        g_assert_cmphex((ldl_be_p(data) >> 8) & 0xffff, ==,
                        1000 + source * 100);
        g_assert_cmphex((ldl_be_p(data + 4) >> 8) & 0xffff, ==,
                        (uint16_t)(-2000 - source * 100));
    }
    codec_set(&t, 2, 0);
    qtest_writeq(t.qts, FIXTURE, 10000);
    qtest_writeq(t.qts, FIXTURE + 8, 11000);
    qtest_writeq(t.qts, FIXTURE + 0x90, 2000);
    qtest_writeq(t.qts, FIXTURE + 0x98, 3000);
    codec_set(&t, 28, 0x4403);
    step(&t, 100000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 100000);
    g_assert_cmpint(pread(t.fd, data, sizeof(data), 0), ==, sizeof(data));
    g_assert_cmphex((ldl_be_p(data) >> 8) & 0xffff, ==, 8000);
    g_assert_cmphex((ldl_be_p(data + 4) >> 8) & 0xffff, ==, 8000);
    fixture_stop(&t);
}

static int32_t node(AudioFixture *t, unsigned offset)
{
    return (int32_t)observe(t, offset);
}

static void analog_routing(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 27, 0x90);
    codec_set(&t, 8, 0x8808);
    for (unsigned input = 1; input <= 4; input++) {
        qtest_writeq(t.qts, FIXTURE + input * 16, 2000);
        qtest_writeq(t.qts, FIXTURE + input * 16 + 8, -1000);
        codec_set(&t, 3 + input, 0x0808);
        g_assert_cmpint(node(&t, 0x100), ==, 2000);
        g_assert_cmpint(node(&t, 0x108), ==, -1000);
        codec_set(&t, 8, 0x8888);
        g_assert_cmpint(node(&t, 0x100), ==, 0);
        codec_set(&t, 8, 0x8808);
        codec_set(&t, 3 + input, 0x8888);
        qtest_writeq(t.qts, FIXTURE + input * 16, 0);
        qtest_writeq(t.qts, FIXTURE + input * 16 + 8, 0);
    }
    qtest_writeq(t.qts, FIXTURE + 0x50, 3000);
    qtest_writeq(t.qts, FIXTURE + 0x58, 1000);
    codec_set(&t, 8, 0x0888);
    g_assert_cmpint(node(&t, 0x100), ==, 3000);
    g_assert_cmpint(node(&t, 0x130), ==, 2000);
    codec_set(&t, 8, 0x08c8);
    g_assert_cmpint(node(&t, 0x100), ==, 3000);
    g_assert_cmpint(node(&t, 0x130), ==, 0);
    codec_set(&t, 8, 0x08a8);
    codec_set(&t, 27, 0xd0);
    g_assert_cmpint(node(&t, 0x120), ==, 0);
    codec_set(&t, 8, 0x0888);
    g_assert_cmpint(node(&t, 0x120), ==, 1500);
    codec_set(&t, 8, 0x0898);
    g_assert_cmpint(node(&t, 0x120), ==, 3000);
    codec_set(&t, 27, 0x90);
    g_assert_cmpint(node(&t, 0x120), ==, 0);
    g_assert_cmpint(node(&t, 0x130), ==, 2000);
    codec_set(&t, 8, 0x8800);
    qtest_writeq(t.qts, FIXTURE + 0x60, 5000);
    qtest_writeq(t.qts, FIXTURE + 0x68, -2000);
    step(&t, 80000);
    g_assert_cmpint(node(&t, 0x100), ==, 5000);
    g_assert_cmpint(node(&t, 0x108), ==, -2000);
    codec_set(&t, 8, 0x8880);
    g_assert_cmpint(node(&t, 0x100), ==, 5000);
    codec_set(&t, 8, 0x8888);
    g_assert_cmpint(node(&t, 0x100), ==, 0);
    codec_set(&t, 27, 0);
    qtest_writeq(t.qts, FIXTURE + 0x138, 1);
    step(&t, 80000);
    g_assert_cmpint(node(&t, 0x130), ==, 2000);
    qtest_writeq(t.qts, FIXTURE + 0x138, 0);
    step(&t, 80000);
    g_assert_cmpint(node(&t, 0x130), ==, 0);
    fixture_stop(&t);
}


/* A stereo file for the wav backend: constant 1000/-2000, or the ramp n/-n. */
static void write_wav_input(const char *path, unsigned frames, bool ramp)
{
    g_autofree uint8_t *wav = g_malloc0(44 + frames * 4);

    memcpy(wav, "RIFF", 4);
    stl_le_p(wav + 4, 36 + frames * 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    stl_le_p(wav + 16, 16);
    stw_le_p(wav + 20, 1);
    stw_le_p(wav + 22, 2);
    stl_le_p(wav + 24, 48000);
    stl_le_p(wav + 28, 48000 * 4);
    stw_le_p(wav + 32, 4);
    stw_le_p(wav + 34, 16);
    memcpy(wav + 36, "data", 4);
    stl_le_p(wav + 40, frames * 4);
    for (unsigned i = 0; i < frames; i++) {
        stw_le_p(wav + 44 + i * 4, ramp ? i + 1 : 1000);
        stw_le_p(wav + 46 + i * 4, (uint16_t)(ramp ? -(int)(i + 1) : -2000));
    }
    g_assert_true(g_file_set_contents(path, (char *)wav, 44 + frames * 4,
                                      NULL));
}

/* Capture one frame at offset 0 with the given ADC select and gain word. */
static void capture_reg2(AudioFixture *t, uint16_t reg2, int32_t *l,
                         int32_t *r)
{
    uint8_t data[8];

    memory_pair(t, 0, 0, 0);
    qtest_writeq(t->qts, AUDIO + 0x20, 0x400);
    codec_set(t, 2, reg2);
    step(t, 5000000);
    qtest_writeq(t->qts, AUDIO + 0x20, 0x200);
    step(t, 1000000);
    g_assert_cmpint(pread(t->fd, data, sizeof(data), 0), ==, sizeof(data));
    *l = (int16_t)(ldl_be_p(data) >> 8);
    *r = (int16_t)(ldl_be_p(data + 4) >> 8);
}

static void capture_frame(AudioFixture *t, unsigned left, unsigned right,
                          int32_t *l, int32_t *r)
{
    capture_reg2(t, (left << 13) | (right << 5), l, r);
}

/* The host input is heard on the jacks the board has, and only there. */
static void host_input_on_jacks(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = NULL;
    AudioFixture t;
    int32_t l, r;

    write_wav_input(in, 4800, false);
    args = g_strdup_printf("-audiodev wav,id=host,path=%s,input-path=%s,"
                           "input-loop=on "
                           "-global sgi-mace-audio-test.audiodev=host",
                           out, in);
    t = fixture_start(args);
    codec_power(&t);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 0x93);
    /* Line pins, microphone and line in; AUX2, AUX3 and mono are bare. */
    for (unsigned source = 0; source < 8; source++) {
        capture_frame(&t, source, source, &l, &r);
        g_assert_cmpint(l, ==, source < 3 ? 1000 : 0);
        g_assert_cmpint(r, ==, source < 3 ? -2000 : 0);
    }
    capture_frame(&t, 0, 6, &l, &r);
    g_assert_cmpint(l, ==, 1000);
    g_assert_cmpint(r, ==, 0);
    capture_frame(&t, 7, 2, &l, &r);
    g_assert_cmpint(l, ==, 0);
    g_assert_cmpint(r, ==, -2000);
    /* The mixer hears the line-in jack whatever the ADC selects. */
    codec_set(&t, 27, 0x90);
    codec_set(&t, 8, 0x8808);
    codec_set(&t, 4, 0x0808);
    codec_set(&t, 2, 1 << 13 | 1 << 5);
    step(&t, 1000000);
    g_assert_cmpint(node(&t, 0x100), ==, 1000);
    g_assert_cmpint(node(&t, 0x108), ==, -2000);
    codec_set(&t, 4, 0x8888);
    codec_set(&t, 7, 0x0808);
    step(&t, 1000000);
    g_assert_cmpint(node(&t, 0x100), ==, 1000);
    codec_set(&t, 7, 0x8888);
    codec_set(&t, 5, 0x0808);
    step(&t, 1000000);
    g_assert_cmpint(node(&t, 0x100), ==, 0);
    fixture_stop(&t);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

#define RING_FRAMES 508

/* Fill the capture ring from the ADC and return its left/right samples. */
static void capture_ring(AudioFixture *t, int32_t *l, int32_t *r)
{
    uint8_t data[RING_FRAMES * 8];

    qtest_writeq(t->qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t->qts, AUDIO + 0x20, 0x200);
    for (unsigned i = 0; i < 20 &&
         qtest_readq(t->qts, AUDIO + 0x30) != 0xfe0; i++) {
        step(t, 1000000);
    }
    g_assert_cmphex(qtest_readq(t->qts, AUDIO + 0x30), ==, 0xfe0);
    g_assert_cmpint(pread(t->fd, data, sizeof(data), 0), ==, sizeof(data));
    for (unsigned i = 0; i < RING_FRAMES; i++) {
        l[i] = (int16_t)(ldl_be_p(data + i * 8) >> 8);
        r[i] = (int16_t)(ldl_be_p(data + i * 8 + 4) >> 8);
    }
}

static AudioFixture ramp_fixture(unsigned frames, const char *opts,
                                 char **dir)
{
    g_autofree char *in = NULL;
    g_autofree char *out = NULL;
    g_autofree char *args = NULL;

    *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    in = g_build_filename(*dir, "in.wav", NULL);
    out = g_build_filename(*dir, "out.wav", NULL);
    write_wav_input(in, frames, true);
    args = g_strdup_printf("-audiodev wav,id=host,path=%s,input-path=%s%s "
                           "-global sgi-mace-audio-test.audiodev=host",
                           out, in, opts);
    return fixture_start(args);
}

static void ramp_cleanup(char *dir)
{
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);

    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
    g_free(dir);
}

/* Every ADC frame is the next host frame, not one sample per host batch. */
static void host_input_every_frame(void)
{
    int32_t l[RING_FRAMES], r[RING_FRAMES];
    char *dir;
    AudioFixture t = ramp_fixture(40000, "", &dir);

    codec_power(&t);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 0x93);
    capture_ring(&t, l, r);
    g_assert_cmpint(l[0], >, 0);
    g_assert_cmpint(l[RING_FRAMES - 1], <=, 40000);
    for (unsigned i = 0; i < RING_FRAMES; i++) {
        if (i) {
            g_assert_cmpint(l[i], ==, l[i - 1] + 1);
        }
        g_assert_cmpint(r[i], ==, -l[i]);
    }
    fixture_stop(&t);
    ramp_cleanup(dir);
}

/* After a non-looping file ends the input reads as silence. */
static void host_input_eof_is_silence(void)
{
    const int32_t last = 30000;
    int32_t l[RING_FRAMES], r[RING_FRAMES];
    unsigned end = 1;
    char *dir;
    AudioFixture t = ramp_fixture(last, "", &dir);

    codec_power(&t);
    codec_set(&t, 26, 0x55);
    /* ADC still off: wait for the stream to near its last frames. */
    for (unsigned i = 0; i < 20000 && node(&t, 0x138) < last - 300; i++) {
        step(&t, 100000);
    }
    g_assert_cmpint(node(&t, 0x138), >=, last - 300);
    codec_set(&t, 27, 0x93);
    capture_ring(&t, l, r);
    while (end < RING_FRAMES && l[end] == l[end - 1] + 1) {
        end++;
    }
    /* The ramp reaches its last frame, one blended frame, then silence. */
    g_assert_cmpint(end, <, RING_FRAMES);
    g_assert_cmpint(l[end - 1], >=, last - 1);
    g_assert_cmpint(l[end - 1], <=, last);
    for (unsigned i = 0; i < RING_FRAMES; i++) {
        g_assert_cmpint(r[i], ==, -l[i]);
        g_assert_cmpint(l[i], ==, i > end ? 0 : l[i]);
    }
    fixture_stop(&t);
    ramp_cleanup(dir);
}

/* The queue starts at 1024 frames and does not starve across batches. */
static void host_input_prime_and_refill(void)
{
    int32_t l[RING_FRAMES], r[RING_FRAMES];
    char *dir;
    AudioFixture t = ramp_fixture(1500, ",input-loop=on", &dir);

    codec_init(&t);
    for (unsigned i = 0; i < 1000 && !node(&t, 0x138); i++) {
        step(&t, 100000);
    }
    g_assert_cmpint(node(&t, 0x138), !=, 0);
    g_assert_cmpuint(observe(&t, 0x360), >=, 1000);
    codec_set(&t, 28, 0x4400);
    step(&t, 474000000);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 0x93);
    /* A 1500-frame loop never yields zero unless the queue ran dry. */
    for (unsigned ring = 0; ring < 6; ring++) {
        capture_ring(&t, l, r);
        for (unsigned i = 0; i < RING_FRAMES; i++) {
            g_assert_cmpint(l[i], !=, 0);
            g_assert_cmpint(r[i], ==, -l[i]);
        }
    }
    fixture_stop(&t);
    ramp_cleanup(dir);
}

/* A batch bigger than the queue waits in the backend; nothing is lost. */
static void host_input_queue_full(void)
{
    int32_t last = 0;
    unsigned peak = 0;
    char *dir;
    AudioFixture t = ramp_fixture(40000,
        ",timer-period=100000,in.mixing-engine=off", &dir);

    codec_init(&t);
    for (unsigned i = 0; i < 400; i++) {
        int32_t v = node(&t, 0x138);
        unsigned count = observe(&t, 0x360);

        g_assert_cmpuint(count, <=, 2048);
        peak = MAX(peak, count);
        if (v && last) {
            /* A dropped batch would show as a jump of about 2000. */
            g_assert_cmpint(v - last, >=, 1);
            g_assert_cmpint(v - last, <=, 100);
        }
        last = v ? v : last;
        step(&t, 1000000);
    }
    g_assert_cmpuint(peak, >=, 2000);
    fixture_stop(&t);
    ramp_cleanup(dir);
}

/* A dry queue reads zero, then resumes the stream where it stopped. */
static void host_input_underrun_and_reprime(void)
{
    int32_t last = 0;
    unsigned dry = 0, resumed = 0;
    bool zero = false;
    char *dir;
    AudioFixture t = ramp_fixture(40000, ",timer-period=60000", &dir);

    codec_init(&t);
    for (unsigned i = 0; i < 400; i++) {
        int32_t v = node(&t, 0x138);

        if (v) {
            if (last) {
                /* At most two polls of 48 frames; a lost batch is far more. */
                g_assert_cmpint(v - last, >=, 1);
                g_assert_cmpint(v - last, <=, 100);
            }
            if (zero) {
                resumed++;
                g_assert_cmpuint(observe(&t, 0x360), >=, 900);
            }
            zero = false;
            last = v;
        } else if (last) {
            dry++;
            zero = true;
        }
        step(&t, 1000000);
    }
    g_assert_cmpuint(dry, >, 0);
    g_assert_cmpuint(resumed, >, 1);
    fixture_stop(&t);
    ramp_cleanup(dir);
}

/* Whether the wav holds a stereo frame of exactly these two samples. */
static bool wav_has(const char *wav, size_t len, int16_t l, int16_t r)
{
    for (size_t i = 44; i + 4 <= len; i += 4) {
        if ((int16_t)lduw_le_p(wav + i) == l &&
            (int16_t)lduw_le_p(wav + i + 2) == r) {
            return true;
        }
    }
    return false;
}

typedef struct CodecWrite {
    uint8_t reg;
    uint16_t value;
} CodecWrite;

/*
 * Play the DACs named in a mask after some codec writes and return the host's
 * wav. A read pointer pair, if asked for, is sampled 2 ms in.
 */
static char *play_dacs(const CodecWrite *writes, unsigned count, unsigned dacs,
                       uint64_t *read, size_t *len)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    /* No mixing engine: the file gets the model's own 48 kHz frames. */
    g_autofree char *args = g_strdup_printf("-audiodev wav,id=host,path=%s,"
        "out.mixing-engine=off "
        "-global sgi-mace-audio-test.audiodev=host", out);
    AudioFixture t = fixture_start(args);
    char *wav;

    codec_power(&t);
    for (unsigned i = 0; i < 127 * 4; i++) {
        memory_pair(&t, 0x1000 + i * 8, 0x001000ff, 0xfff000ff);
        memory_pair(&t, 0x2000 + i * 8, 0x001800ff, 0xfff400ff);
    }
    for (unsigned i = 0; i < count; i++) {
        codec_set(&t, writes[i].reg, writes[i].value);
    }
    for (unsigned dac = 0; dac < 2; dac++) {
        uint64_t ch = AUDIO + 0x40 + dac * 0x20;

        if (dacs & (1 << dac)) {
            qtest_writeq(t.qts, ch, 0);
            qtest_writeq(t.qts, ch + 0x10, 0xfe0);
            qtest_writeq(t.qts, ch, 0x200);
        }
    }
    step(&t, 2000000);
    for (unsigned dac = 0; read && dac < 2; dac++) {
        read[dac] = qtest_readq(t.qts, AUDIO + 0x48 + dac * 0x20);
    }
    /* Long enough for the backend to drain past the 508 ring frames. */
    step(&t, 198000000);
    fixture_stop(&t);
    g_assert_true(g_file_get_contents(out, &wav, len, NULL));
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
    return wav;
}

/* Both DACs at 48 kHz and 0 dB, 16-bit unless reg 26 says otherwise. */
static char *play_plain(uint16_t mono, uint16_t format, uint16_t gain2,
                        unsigned dacs, size_t *len)
{
    const CodecWrite writes[] = {
        { 26, format }, { 8, mono }, { 27, 0x393 },
        { 9, 0x0808 }, { 10, gain2 },
    };

    return play_dacs(writes, ARRAY_SIZE(writes), dacs, NULL, len);
}

static void host_output_both_dacs(void)
{
    size_t len;
    g_autofree char *wav = play_plain(0x0003, 0x555, 0x0808, 3, &len);

    g_assert_true(wav_has(wav, len, 0x1000 + 0x1800, -0x1000 - 0xc00));
}

/* DAC1 is silent only when speaker and headphones are both muted. */
static void host_output_speaker_mutes(void)
{
    static const struct {
        uint16_t mono;
        bool heard;
    } cases[] = { { 0x0043, true }, { 0x0023, true }, { 0x0063, false } };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        size_t len;
        g_autofree char *wav = play_plain(cases[i].mono, 0x555, 0x0808, 3,
                                          &len);

        g_assert_cmpint(wav_has(wav, len, 0x2800, -0x1c00), ==,
                        cases[i].heard);
        g_assert_cmpint(wav_has(wav, len, 0x1800, -0xc00), ==,
                        !cases[i].heard);
    }
}

/* An enabled DAC2 with no DMA is silent in the 8-bit and mu-law formats. */
static void host_output_dac2_idle(void)
{
    static const uint16_t formats[] = { 0x155, 0x955 };

    for (unsigned i = 0; i < ARRAY_SIZE(formats); i++) {
        size_t len;
        g_autofree char *wav = play_plain(0x0003, formats[i], 0x0808, 1,
                                          &len);

        g_assert_true(wav_has(wav, len, 0x1000, -0x1000));
    }
}

static void host_output_dac2_muted(void)
{
    size_t len;
    g_autofree char *wav = play_plain(0x0003, 0x555, 0x8888, 3, &len);

    g_assert_true(wav_has(wav, len, 0x1000, -0x1000));
    g_assert_false(wav_has(wav, len, 0x2800, -0x1c00));
}

/* DAC2 at half DAC1's rate: each ring drains at its own, the host sums. */
static void host_output_dac_rates(void)
{
    static const CodecWrite writes[] = {
        { 26, 0x555 }, { 8, 0x0003 }, { 28, 0x4c00 }, { 17, 24000 },
        { 15, 0x400 }, { 27, 0x393 }, { 9, 0x0808 }, { 10, 0x0808 },
    };
    uint64_t read[2];
    size_t len;
    g_autofree char *wav = play_dacs(writes, ARRAY_SIZE(writes), 3, read,
                                     &len);

    g_assert_cmpuint(read[1], >, 0);
    g_assert_cmpuint(read[0], >=, 2 * read[1] - 64);
    g_assert_cmpuint(read[0], <=, 2 * read[1] + 64);
    g_assert_true(wav_has(wav, len, 0x2800, -0x1c00));
}

/*
 * The PROM chime's codec writes: DAC mix mode puts DAC1 + DAC2 on both
 * outputs, so the host must take the sum once, at gain code 13 (-7.5 dB).
 */
static void host_output_dac_mix(void)
{
    static const struct {
        uint16_t gain1, mono;
    } cases[] = { { 0x0d0d, 0x8800 }, { 0x0d0d, 0x8860 }, { 0x8d8d, 0x8800 } };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        const CodecWrite writes[] = {
            { 26, 0x0595 }, { 25, 0x4000 }, { 27, 0x03d3 }, { 28, 0x7c00 },
            { 15, 0x0d0a }, { 17, 0x84d0 }, { 9, cases[i].gain1 },
            { 10, 0x0d0d }, { 8, cases[i].mono },
        };
        size_t len;
        g_autofree char *wav = play_dacs(writes, ARRAY_SIZE(writes), 1, NULL,
                                         &len);

        g_assert_true(wav_has(wav, len, 1727, -1727));
        g_assert_false(wav_has(wav, len, 3455, -3455));
    }
}

/* Line-in recording after the IRIX 6.5.30 driver's start-up writes. */
/* The monitor records a backend's voices, so it shows whether any opened. */
static void o2_none_voices(void)
{
    for (unsigned named = 0; named < 2; named++) {
        g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
        g_autofree char *out = g_build_filename(dir, "capture.wav", NULL);
        g_autofree gchar *wav = NULL;
        g_autofree char *reply = NULL;
        g_autofree char *stopped = NULL;
        gsize len;
        /* libqtest's own "-audio none" is the default, "audiodev0". */
        AudioFixture t = fixture_start_config(
            named ? "-audiodev none,id=host "
                    "-global sgi-mace.audiodev=host" : "", true);

        reply = qtest_hmp(t.qts, "wavcapture %s %s", out,
                          named ? "host" : "audiodev0");
        /* HMP warns once per QEMU that the command is deprecated. */
        g_assert_cmpstr(reply, ==, "warning: 'wavcapture' is deprecated since "
                        "v10.2, to be removed\r\n");
        step(&t, 100);
        qtest_writeq(t.qts, AUDIO, 0);
        step(&t, 100000000);
        stopped = qtest_hmp(t.qts, "stopcapture 0");
        g_assert_cmpstr(stopped, ==, "warning: 'stopcapture' is deprecated "
                        "since v10.2, to be removed\r\n");
        fixture_stop(&t);
        g_assert_true(g_file_get_contents(out, &wav, &len, NULL));
        if (named) {
            g_assert_cmpuint(len, >, 44);
        } else {
            g_assert_cmpuint(len, ==, 44);
        }
        unlink(out);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
}

static void irix_line_in_record(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = NULL;
    int32_t l[RING_FRAMES], r[RING_FRAMES];
    AudioFixture t;

    write_wav_input(in, 4800, false);
    args = g_strdup_printf("-audiodev wav,id=host,path=%s,input-path=%s,"
                           "input-loop=on "
                           "-global sgi-mace-audio-test.audiodev=host",
                           out, in);
    t = fixture_start(args);
    codec_init(&t);
    codec_set(&t, 26, 0x595);
    codec_set(&t, 28, 0x4400);
    step(&t, 480000000);
    codec_set(&t, 27, 0x3d3);
    codec_set(&t, 28, 0x7c00);
    codec_set(&t, 15, 0x0d0a);
    codec_set(&t, 9, 0x0808);
    codec_set(&t, 10, 0x0808);
    codec_set(&t, 8, 0);
    codec_set(&t, 2, 2 << 13 | 2 << 5);
    step(&t, 10000000);
    capture_ring(&t, l, r);
    for (unsigned i = 0; i < RING_FRAMES; i++) {
        g_assert_cmpint(l[i], ==, 1000);
        g_assert_cmpint(r[i], ==, -2000);
    }
    fixture_stop(&t);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* The O2 machine records the host's line input into RAM, with its stamps. */
static void o2_host_record(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = NULL;
    uint8_t data[32];
    AudioFixture t;

    write_wav_input(in, 4800, false);
    args = g_strdup_printf("-audiodev wav,id=host,path=%s,input-path=%s,"
                           "input-loop=on -global sgi-mace.audiodev=host",
                           out, in);
    t = fixture_start_config(args, true);
    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(t.qts, 0x14000208 + 8 * bank, 0x100);
    }
    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 0);
    step(&t, 700000);
    codec_set(&t, 28, 0x4400);
    step(&t, 474000000);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 0x93);
    codec_set(&t, 2, 2 << 13 | 2 << 5);
    step(&t, 30000000);
    qtest_writeq(t.qts, 0x1f310000, 0x40000000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200 | (5 << 5));
    g_assert_cmphex(qtest_readq(t.qts, 0x1f310010) & 4, ==, 0);
    step(&t, 1000000);
    g_assert_cmphex(qtest_readq(t.qts, 0x1f310010) & 4, ==, 4);
    g_assert_cmpuint(qtest_readq(t.qts, AUDIO + 0x30), >=, 32);
    g_assert_cmpuint((uint32_t)qtest_readq(t.qts, 0x1f340020), >=, 40);
    g_assert_cmpint(pread(t.fd, data, sizeof(data), 0), ==, sizeof(data));
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex((uint32_t)ldl_be_p(data + i * 8), ==, 0x0003e8ff);
        g_assert_cmphex((uint32_t)ldl_be_p(data + i * 8 + 4), ==,
                        0xfff830ff);
    }
    fixture_stop(&t);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void dac_graph_and_gains(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned i = 0; i < 127 * 4; i++) {
        memory_pair(&t, 0x1000 + i * 8, 0x001000ff, 0xfff000ff);
        memory_pair(&t, 0x2000 + i * 8, 0x001800ff, 0xfff400ff);
    }
    codec_set(&t, 26, 0x555);
    codec_set(&t, 8, 0x8803);
    codec_set(&t, 27, 0x1393);
    codec_set(&t, 3, 0x0808);
    qtest_writeq(t.qts, AUDIO + 0x40, 0);
    qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
    qtest_writeq(t.qts, AUDIO + 0x60, 0);
    qtest_writeq(t.qts, AUDIO + 0x70, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x60, 0x200);
    step(&t, 1000000);
    g_assert_cmpint(node(&t, 0x100), ==, 6144);
    g_assert_cmpint(node(&t, 0x108), ==, -3072);
    g_assert_cmpint(node(&t, 0x110), ==, 0);
    codec_set(&t, 10, 0x0808);
    g_assert_cmpint(node(&t, 0x100), ==, 6144);
    g_assert_cmpint(node(&t, 0x110), ==, 6144);
    codec_set(&t, 10, 0x8888);
    g_assert_cmpint(node(&t, 0x100), ==, 6144);
    g_assert_cmpint(node(&t, 0x110), ==, 0);
    codec_set(&t, 9, 0x0808);
    g_assert_cmpint(node(&t, 0x100), ==, 10240);
    g_assert_cmpint(node(&t, 0x108), ==, -7168);
    codec_set(&t, 11, 0x8080);
    step(&t, 100000);
    g_assert_cmpint(node(&t, 0x100), ==, 6144);
    codec_set(&t, 11, 0);
    codec_set(&t, 8, 0x8800);
    codec_set(&t, 9, 0x0c0c);
    g_assert_cmphex(observe(&t, 0x310) & 0xffff, ==, 0x0808);
    g_assert_cmpuint(observe(&t, 0x348) & 0xffff, >, 0);
    step(&t, 384 * 1000000000ULL / 48000);
    g_assert_cmphex(observe(&t, 0x310) & 0xffff, ==, 0x0c0c);
    codec_set(&t, 8, 0x8801);
    codec_set(&t, 9, 0x0808);
    g_assert_cmphex(observe(&t, 0x310) & 0xffff, ==, 0x0808);
    codec_set(&t, 27, 0x1093);
    codec_set(&t, 25, 0xa0);
    codec_set(&t, 27, 0x1193);
    g_assert_cmphex(raw(&t, 27), ==, 0x1193);
    codec_set(&t, 27, 0);
    codec_set(&t, 25, 0x50);
    g_assert_cmphex(raw(&t, 25), ==, 0x50);
    codec_set(&t, 27, 3);
    g_assert_cmphex(raw(&t, 27), ==, 0);
    fixture_stop(&t);
}

/* Every DAC attenuation code, both sides, against the gain formula. */
static void dac_gain_codes(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned i = 0; i < 127 * 4; i++) {
        memory_pair(&t, 0x1000 + i * 8, 0x001000ff, 0xfff000ff);
        memory_pair(&t, 0x2000 + i * 8, 0x001800ff, 0xfff400ff);
    }
    codec_set(&t, 26, 0x555);
    codec_set(&t, 8, 0x8803);
    codec_set(&t, 27, 0x1393);
    codec_set(&t, 3, 0x0808);
    qtest_writeq(t.qts, AUDIO + 0x40, 0);
    qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
    qtest_writeq(t.qts, AUDIO + 0x60, 0);
    qtest_writeq(t.qts, AUDIO + 0x70, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x60, 0x200);
    step(&t, 1000000);
    for (unsigned code = 0; code < 63; code++) {
        double left = 6144 + 4096 * pow(10.0, (12.0 - 1.5 * code) / 20.0);
        double right = -3072 - 4096 * pow(10.0, (12.0 - 1.5 * (62 - code)) /
                                          20.0);

        codec_set(&t, 9, (code << 8) | (62 - code));
        g_assert_cmpint(node(&t, 0x100), ==, (int32_t)MIN(left, 32767.0));
        g_assert_cmpint(node(&t, 0x108), ==, (int32_t)MAX(right, -32768.0));
    }
    fixture_stop(&t);
}

/* Every ADC gain nibble on line and microphone, against the gain formula. */
static void adc_gain_codes(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = NULL;
    AudioFixture t;
    int32_t l, r;

    write_wav_input(in, 4800, false);
    args = g_strdup_printf("-audiodev wav,id=host,path=%s,input-path=%s,"
                           "input-loop=on "
                           "-global sgi-mace-audio-test.audiodev=host",
                           out, in);
    t = fixture_start(args);
    codec_power(&t);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 0x93);
    for (unsigned mic = 0; mic < 2; mic++) {
        for (unsigned code = 0; code < 32; code++) {
            double db = 1.5 * (code & 15) + (mic && (code & 16) ? 20 : 0);
            double gain = pow(10.0, db / 20.0);
            unsigned low = (mic << 13) | (mic << 5);

            capture_reg2(&t, low | (code << 8) | (code ^ 15), &l, &r);
            g_assert_cmpint(ABS(l - (int32_t)round(MIN(1000 * gain,
                                                       32767.0))), <=, 1);
            gain = pow(10.0, (1.5 * ((code ^ 15) & 15) +
                       (mic && ((code ^ 15) & 16) ? 20 : 0)) / 20.0);
            g_assert_cmpint(ABS(r - (int32_t)round(MAX(-2000 * gain,
                                                       -32768.0))), <=, 1);
        }
    }
    fixture_stop(&t);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void codec_perf(void)
{
    const char *seconds = getenv("MACE_AUDIO_PERF_SECONDS");
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned i = 0; i < 127 * 4; i++) {
        memory_pair(&t, 0x1000 + i * 8, 0x001000ff, 0xfff000ff);
        memory_pair(&t, 0x2000 + i * 8, 0x001800ff, 0xfff400ff);
    }
    codec_set(&t, 26, 0x555);
    codec_set(&t, 8, 0x8803);
    codec_set(&t, 27, 0x1393);
    codec_set(&t, 3, 0x0808);
    codec_set(&t, 9, 0x0808);
    for (unsigned i = 0; seconds && i < 10 * atoi(seconds); i++) {
        step(&t, 100000000);
    }
    fixture_stop(&t);
}

static void digital_mix_constraints(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 13, 0);
    codec_set(&t, 27, 0x103);
    g_assert_cmphex(raw(&t, 27), ==, 0xc0);
    codec_set(&t, 26, 0x40);
    codec_set(&t, 27, 0x103);
    g_assert_cmphex(raw(&t, 27), ==, 0x103);
    codec_set(&t, 27, 0);
    codec_set(&t, 26, 0);
    codec_set(&t, 28, 0x4c00);
    codec_set(&t, 17, 24000);
    codec_set(&t, 15, 0x105);
    codec_set(&t, 27, 0x103);
    g_assert_cmphex(raw(&t, 27), ==, 0x103);
    codec_set(&t, 27, 0);
    codec_set(&t, 28, 0x5c00);
    codec_set(&t, 20, 24000);
    codec_set(&t, 15, 0x205);
    codec_set(&t, 27, 0x103);
    g_assert_cmphex(raw(&t, 27), ==, 0);
    fixture_stop(&t);
}

static void dma_faults_and_wrap(void)
{
    AudioFixture t = fixture_start("");
    uint8_t data[32];
    uint32_t pointer;

    codec_power(&t);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 3);
    qtest_writeq(t.qts, FIXTURE, 1234);
    qtest_writeq(t.qts, FIXTURE + 8, -2345);
    qtest_writeq(t.qts, AUDIO + 0x20, 0);
    qtest_writeq(t.qts, AUDIO + 0x28, 0x20);
    qtest_writeq(t.qts, AUDIO + 0x30, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 1000000);
    /* Full from the start: nothing is stored and nothing faults. */
    g_assert_cmphex(observe(&t, 0x190) & 8, ==, 0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
    qtest_writeq(t.qts, AUDIO + 0x28, 0x40);
    step(&t, 100000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0x20);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    g_assert_cmphex(observe(&t, 0x190) & 8, ==, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0);
    qtest_writeq(t.qts, AUDIO + 0x28, 0xfc0);
    qtest_writeq(t.qts, AUDIO + 0x30, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 100000);
    g_assert_cmpint(pread(t.fd, data, sizeof(data), 0xfe0), ==, sizeof(data));
    g_assert_cmphex((ldl_be_p(data) >> 8) & 0xffff, ==, 1234);
    g_assert_cmphex((ldl_be_p(data + 4) >> 8) & 0xffff, ==,
                    (uint16_t)-2345);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t.qts, FIXTURE + 0x188, 0x80000000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 200000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), !=, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t.qts, FIXTURE + 0x188, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 200000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
    g_assert_cmphex(observe(&t, 0x168) & 255, ==, 2);
    g_assert_cmphex(observe(&t, 0x190) & 8, ==, 0);
    for (unsigned channel = 1; channel < 3; channel++) {
        unsigned control = 0x20 + channel * 0x20;

        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        qtest_writeq(t.qts, FIXTURE + 0x188, 0x44000000);
        codec_set(&t, 27, channel == 1 ? 0x103 : 0x203);
        qtest_writeq(t.qts, AUDIO + control, 0);
        qtest_writeq(t.qts, AUDIO + control + 16, 32);
        qtest_writeq(t.qts, AUDIO + control, 0x200);
        step(&t, 1000000);
        pointer = qtest_readq(t.qts, AUDIO + control + 8);
        g_assert_cmphex(pointer, ==, 0);
        g_assert_cmphex(observe(&t, 0x190) & (1 << (3 + channel * 2)), ==,
                        1 << (3 + channel * 2));
        qtest_writeq(t.qts, AUDIO + control, 0x400);
    }
    fixture_stop(&t);
}

static void timestamps(void)
{
    AudioFixture t = fixture_start("");
    uint64_t old[3], now[3];

    codec_power(&t);
    codec_set(&t, 26, 0x555);
    codec_set(&t, 27, 0x303);
    step(&t, 1000000);
    for (unsigned i = 0; i < 3; i++) {
        qtest_writeq(t.qts, AUDIO + 0x20 + i * 0x20, 0);
        qtest_writeq(t.qts, FIXTURE + 0x400 + i * 8, 0xfffffffe12345678ULL);
        old[i] = observe(&t, 0x400 + i * 8);
        g_assert_cmphex(old[i], ==, 0xfffffffe12345678ULL);
    }
    step(&t, 300000);
    for (unsigned i = 0; i < 3; i++) {
        now[i] = observe(&t, 0x400 + i * 8);
        g_assert_cmpuint(now[i] >> 32, <, 20);
        g_assert_cmpuint((uint32_t)now[i], >, 0);
        g_assert_cmpuint((uint32_t)now[i], <=, observe(&t, 0x180) / 960);
        g_assert_cmphex(qtest_readl(t.qts, FIXTURE + 0x400 + i * 8), ==,
                        now[i] >> 32);
        g_assert_cmphex(qtest_readl(t.qts, FIXTURE + 0x404 + i * 8), ==,
                        (uint32_t)now[i]);
        for (unsigned poll = 0; poll < 100; poll++) {
            g_assert_cmphex(observe(&t, 0x400 + i * 8), ==, now[i]);
        }
        qtest_writel(t.qts, FIXTURE + 0x400 + i * 8, 0xabcdef12);
        g_assert_cmphex(observe(&t, 0x400 + i * 8), ==,
                        0xabcdef1200000000ULL | (uint32_t)now[i]);
        qtest_writel(t.qts, FIXTURE + 0x404 + i * 8, 0x456789ab);
        g_assert_cmphex(observe(&t, 0x400 + i * 8), ==,
                        0xabcdef12456789abULL);
        qtest_writeq(t.qts, AUDIO + 0x20 + i * 0x20, 0x400);
    }
    step(&t, 500000);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_cmphex(observe(&t, 0x400 + i * 8), ==, 0);
    }
    fixture_stop(&t);
}

static void phase_latches(void)
{
    AudioFixture t = fixture_start("");
    uint16_t old;

    codec_power(&t);
    codec_set(&t, 28, 0x7c00);
    for (unsigned generator = 0; generator < 3; generator++) {
        unsigned reg = 18 + 3 * generator;

        before_stage(&t, 1, 0);
        qtest_writeq(t.qts, AUDIO + 8, (reg << 17) | 255);
        next_serial(&t);
        before_stage(&t, 5, 0);
        next_serial(&t);
        g_assert_cmpuint(observe(&t, 0x318 + generator * 8), ==, 255);
        before_stage(&t, 1, 1);
        qtest_writeq(t.qts, AUDIO + 8, (reg << 17) | 0x10000);
        next_serial(&t);
        g_assert_cmpuint(observe(&t, 0x330 + generator * 8), ==, 0);
        before_stage(&t, 2, 0);
        next_serial(&t);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x18), ==, 0);
        before_stage(&t, 1, 1);
        qtest_writeq(t.qts, AUDIO + 8, (reg << 17) | 0x1ff);
        next_serial(&t);
        before_stage(&t, 5, 1);
        old = observe(&t, 0x318 + generator * 8);
        next_serial(&t);
        g_assert_cmpuint(observe(&t, 0x318 + generator * 8), ==, 0x1ff);
        qtest_writeq(t.qts, AUDIO + 8, 0x10000);
        before_stage(&t, 2, 0);
        next_serial(&t);
        /* Commit samples live work, rather than the previous slot-0 latch. */
        g_assert_cmpuint(qtest_readq(t.qts, AUDIO + 0x18), <=, old);
        step(&t, 100000);
        g_assert_cmpuint(observe(&t, 0x318 + generator * 8), ==, 0x100);
    }
    fixture_stop(&t);
}

static void dma_raw_and_mono(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned dac = 0; dac < 2; dac++) {
        uint8_t data[32];
        unsigned control = 0x40 + dac * 0x20;

        for (unsigned i = 0; i < 127 * 4; i++) {
            memory_pair(&t, (dac + 1) * 0x1000 + i * 8,
                          0x01800001, 0xfe000002);
        }
        codec_set(&t, 25, dac ? 0xf0 : 0xa0);
        codec_set(&t, 26, 0x55 | (1 << (8 + dac * 2)));
        qtest_writeq(t.qts, AUDIO + control, 0);
        qtest_writeq(t.qts, AUDIO + control + 16, 0xfe0);
        qtest_writeq(t.qts, AUDIO + control, 0x200);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
        codec_set(&t, 27, (0x100 << dac) | 3);
        step(&t, 1000000);
        g_assert_cmpint(pread(t.fd, data, sizeof(data), 0x100), ==,
                        sizeof(data));
        for (unsigned i = 0; i < 8; i++) {
            g_assert_cmphex((uint32_t)ldl_be_p(data + i * 4), ==, 0xffffffff);
        }
        codec_set(&t, 27, 0);
        qtest_writeq(t.qts, AUDIO + control, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        for (unsigned i = 0; i < 127 * 4; i++) {
            memory_pair(&t, (dac + 1) * 0x1000 + i * 8,
                          0x001234ab, 0xffcdef12);
        }
        codec_set(&t, 26, 0x55 | (1 << (8 + dac * 2)) |
                           (1 << (14 + dac)));
        qtest_writeq(t.qts, AUDIO + control, 0);
        qtest_writeq(t.qts, AUDIO + control + 16, 0xfe0);
        qtest_writeq(t.qts, AUDIO + control, 0x200);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
        codec_set(&t, 27, (0x100 << dac) | 3);
        step(&t, 1000000);
        g_assert_cmpint(pread(t.fd, data, sizeof(data), 0x100), ==,
                        sizeof(data));
        for (unsigned i = 0; i < 8; i++) {
            g_assert_cmphex((uint32_t)ldl_be_p(data + i * 4), ==, 0x001234ff);
        }
        codec_set(&t, 27, 0);
        qtest_writeq(t.qts, AUDIO + control, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    }
    fixture_stop(&t);
}

static void fifo_requests(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 26, 0x100);
    qtest_writeq(t.qts, AUDIO + 0x40, 0);
    qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
    before_stage(&t, 1, 0);
    qtest_writeq(t.qts, AUDIO + 8, (27 << 17) | 0x100);
    next_serial(&t);
    before_stage(&t, 5, 0);
    next_serial(&t);
    qtest_writeq(t.qts, AUDIO + 8, 0x10000);
    before_stage(&t, 2, 1);
    g_assert_cmpuint(msc(&t, 1), ==, 0);
    next_serial(&t);
    g_assert_cmpuint(msc(&t, 1), ==, 1);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), ==, 0);
    g_assert_cmpuint((observe(&t, 0x300) >> 16) & 255, ==, 0);
    step(&t, 150000);
    g_assert_cmpuint((observe(&t, 0x300) >> 16) & 255, ==, 4);
    g_assert_cmpuint(observe(&t, 0x308) & 1, ==, 0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), ==, 32);
    g_assert_cmpuint(msc(&t, 1), ==, 4);
    step(&t, 250000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), >, 32);
    fixture_stop(&t);
}

static void partial_capture(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 26, 0x45);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    codec_set(&t, 27, 1);
    step(&t, 500000);
    g_assert_cmphex(observe(&t, 0x168) & 255, ==, 3);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
    g_assert_cmphex(observe(&t, 0x190) & 8, ==, 0);
    fixture_stop(&t);
}

static void dma_full_ring(void)
{
    AudioFixture t = fixture_start("");
    uint8_t data[32];

    codec_power(&t);
    codec_set(&t, 26, 0x155);
    codec_set(&t, 27, 0x103);
    qtest_writeq(t.qts, FIXTURE, 1111);
    qtest_writeq(t.qts, FIXTURE + 8, -2222);
    step(&t, 500000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x2c0);
    for (unsigned event = 0; event < 10000; event++) {
        if (qtest_readq(t.qts, AUDIO + 0x30) == 0xfe0) {
            break;
        }
        next_serial(&t);
    }
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0xfe0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x38), ==, 0xfe0);
    g_assert_cmphex(observe(&t, 0x190) & 12, ==, 4);
    g_assert_cmpint(pread(t.fd, data, sizeof(data), 0xfc0), ==, sizeof(data));
    g_assert_cmphex((uint32_t)ldl_be_p(data), ==, (1111 << 8) | 255);
    g_assert_cmphex((uint32_t)ldl_be_p(data + 4), ==,
                    ((uint32_t)-2222 << 8) | 255);
    qtest_writeq(t.qts, AUDIO + 0x28, 0xfe0);
    g_assert_cmphex(observe(&t, 0x190) & 4, ==, 0);
    step(&t, 100000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
    g_assert_cmphex(observe(&t, 0x168) & 255, ==, 0);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    for (unsigned pair = 0; pair < 127 * 4; pair++) {
        memory_pair(&t, 0x1000 + pair * 8,
                      (pair << 8) | 0x12, ((uint32_t)-pair << 8) | 0x34);
    }
    qtest_writeq(t.qts, AUDIO + 0x40, 0);
    qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x280);
    step(&t, 12000000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), ==, 0xfe0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x58), ==, 0);
    g_assert_cmphex(observe(&t, 0x190) & 0x30, ==, 0x10);
    fixture_stop(&t);
}

/* A full input ring loses pairs without a fault, and resumes by itself. */
static void capture_full_ring(void)
{
    AudioFixture t = fixture_start("");
    uint64_t msc, wakes;

    codec_power(&t);
    codec_set(&t, 26, 0x155);
    codec_set(&t, 27, 0x103);
    step(&t, 500000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x2c0);
    /* The ring holds 10.6 ms; stay well past it, as a stalled host does. */
    step(&t, 100000000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0xfe0);
    g_assert_cmphex(observe(&t, 0x168) & 255, ==, 0);
    g_assert_cmphex(observe(&t, 0x190) & 12, ==, 4);
    msc = (uint32_t)observe(&t, 0x400);
    wakes = observe(&t, 0x3c0);
    step(&t, 100000000);
    g_assert_cmpuint((uint32_t)observe(&t, 0x400), >, msc);
    g_assert_cmpuint(observe(&t, 0x3c0) - wakes, <=, 2);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x28, 0xfe0);
    g_assert_cmphex(observe(&t, 0x190) & 12, ==, 0);
    /* A register read would replay missed events, so check the wakes first. */
    wakes = observe(&t, 0x3c0);
    step(&t, 1000000);
    g_assert_cmpuint(observe(&t, 0x3c0), >, wakes);
    /* 1 ms is 48 pairs: the ring has moved on past its end. */
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), >, 0);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), <, 0x200);
    g_assert_cmphex(observe(&t, 0x168) & 255, ==, 0);
    fixture_stop(&t);
}

static void capture_staged_resume(void)
{
    AudioFixture t = fixture_start("");
    uint8_t guard[96], data[sizeof(guard)];

    codec_power(&t);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 17, 8000);
    codec_set(&t, 28, 0x4c00);
    codec_set(&t, 15, 5);
    qtest_writeq(t.qts, FIXTURE + 0x198, 4);
    for (unsigned paused = 0; paused < 2; paused++) {
        uint64_t stamp;

        memset(guard, 0x59, sizeof(guard));
        g_assert_cmpint(pwrite(t.fd, guard, sizeof(guard), 0xfc0), ==,
                        sizeof(guard));
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x20, 0);
        qtest_writeq(t.qts, AUDIO + 0x30, 0xfe0);
        qtest_writeq(t.qts, AUDIO + 0x20, 0x220);
        qtest_writeq(t.qts, FIXTURE, 1111);
        qtest_writeq(t.qts, FIXTURE + 8, -2222);
        codec_set(&t, 27, 0x83);
        for (unsigned pair = 0; pair < 4; pair++) {
            qtest_writeq(t.qts, FIXTURE, 1111 + 17 * pair);
            qtest_writeq(t.qts, FIXTURE + 8, -2222 - 29 * (int)pair);
            for (unsigned event = 0; event < 2000; event++) {
                if (msc(&t, 0) == pair + 1) {
                    break;
                }
                next_serial(&t);
            }
            g_assert_cmpuint(msc(&t, 0), ==, pair + 1);
        }
        /* Disable before the next 8 kHz pair can overflow the held stage. */
        codec_set(&t, 27, 0x80);
        step(&t, 250000);
        stamp = observe(&t, 0x400);
        g_assert_cmpuint(stamp >> 32, ==, 4);
        g_assert_cmphex(observe(&t, 0x168) & 255, ==, 0);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0xfe0);
        if (paused) {
            qtest_writeq(t.qts, AUDIO + 0x20, 0x20);
        }
        /* Leave 31 blocks: publication must restore the 32-block threshold. */
        qtest_writeq(t.qts, AUDIO + 0x28, 0xc00);
        step(&t, 50000);
        if (paused) {
            g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0xfe0);
            g_assert_false(qtest_get_irq(t.qts, 0));
            g_assert_cmpint(pread(t.fd, data, sizeof(data), 0xfc0), ==,
                            sizeof(data));
            g_assert_cmpmem(guard, sizeof(guard), data, sizeof(data));
            qtest_writeq(t.qts, AUDIO + 0x20, 0x220);
            step(&t, 50000);
        }
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x38), ==, 0x400);
        g_assert_cmphex(observe(&t, 0x400), ==, stamp);
        g_assert_cmphex(observe(&t, 0x168) & 255, ==, 0);
        g_assert_true(qtest_get_irq(t.qts, 0));
        g_assert_cmpint(pread(t.fd, data, sizeof(data), 0xfc0), ==,
                        sizeof(data));
        g_assert_cmpmem(guard, 32, data, 32);
        g_assert_cmpmem(guard + 64, 32, data + 64, 32);
        for (unsigned pair = 0; pair < 4; pair++) {
            int32_t right = -2222 - 29 * (int)pair;

            g_assert_cmphex((uint32_t)ldl_be_p(data + 32 + pair * 8), ==,
                            ((1111 + 17 * pair) << 8) | 255);
            g_assert_cmphex((uint32_t)ldl_be_p(data + 36 + pair * 8), ==,
                            ((uint32_t)right << 8) | 255);
        }
        qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    }
    fixture_stop(&t);
}

static void digital_attenuation(void)
{
    AudioFixture t = fixture_start("");
    uint8_t data[32];

    codec_power(&t);
    for (unsigned pair = 0; pair < 127 * 4; pair++) {
        memory_pair(&t, 0x1000 + pair * 8, 0x007fff12, 0x007fff34);
    }
    codec_set(&t, 25, 0xa0);
    codec_set(&t, 26, 0x155);
    codec_set(&t, 11, 0x3f3f);
    qtest_writeq(t.qts, AUDIO + 0x40, 0);
    qtest_writeq(t.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
    codec_set(&t, 27, 0x103);
    step(&t, 500000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 100000);
    g_assert_cmpint(pread(t.fd, data, sizeof(data), 0), ==, sizeof(data));
    g_assert_cmphex((uint32_t)ldl_be_p(data), ==, 0x000001ff);
    g_assert_cmphex((uint32_t)ldl_be_p(data + 4), ==, 0x000001ff);
    codec_set(&t, 11, 0xbfbf);
    step(&t, 100000);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 100000);
    g_assert_cmpint(pread(t.fd, data, sizeof(data), 0), ==, sizeof(data));
    g_assert_cmphex((uint32_t)ldl_be_p(data), ==, 255);
    g_assert_cmphex((uint32_t)ldl_be_p(data + 4), ==, 255);
    fixture_stop(&t);
}

static uint64_t codec_once(AudioFixture *t, unsigned reg, uint16_t value)
{
    uint64_t commit;

    before_stage(t, 1, 0);
    qtest_writeq(t->qts, AUDIO + 8, (reg << 17) | value);
    next_serial(t);
    qtest_writeq(t->qts, AUDIO + 8, 0x10000);
    before_stage(t, 5, 0);
    commit = observe(t, 0x178);
    next_serial(t);
    return commit;
}

static void step_to(AudioFixture *t, uint64_t when)
{
    uint64_t now = observe(t, 0x180);

    g_assert_cmpuint(when, >=, now);
    step(t, when - now);
}

static void actual_phase(void)
{
    const unsigned rates[] = { 8000, 48000 };

    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned r = 0; r < ARRAY_SIZE(rates); r++) {

        codec_set(&t, 27, 0);
        codec_set(&t, 28, 0x4400);
        codec_set(&t, 17, rates[r]);
        codec_set(&t, 28, 0x4c00);
        codec_set(&t, 15, 5);
        codec_set(&t, 26, 0x55);
        codec_set(&t, 27, 3);
        step(&t, 500000);
        for (unsigned direction = 0; direction < 2; direction++) {
            uint64_t original, work, actual, count;
            double displacement = 1000000000.0 / (rates[r] * 3000.0);
            double expected, baseline;

            codec_once(&t, 18, (direction << 8) | 1);
            original = observe(&t, 0x500);
            work = observe(&t, 0x518);
            baseline = original;
            if (original <= work) {
                baseline += 1000000000.0 / rates[r];
            }
            step_to(&t, work);
            actual = observe(&t, 0x500);
            expected = baseline + (direction ? displacement : -displacement);
            g_assert_cmpfloat(fabs((double)actual - expected), <=, 1.0);
            count = observe(&t, 0x600);
            step_to(&t, actual);
            g_assert_cmpuint(observe(&t, 0x600), ==, count + 1);
            g_assert_cmpuint(observe(&t, 0x608), ==, actual);
        }
        /* The fixed source keeps its INIT anchor while generator 1 moves. */
        codec_set(&t, 27, 0);
        codec_set(&t, 15, 0);
        codec_set(&t, 27, 3);
        step(&t, 500000);
        codec_once(&t, 18, 255);
        for (unsigned i = 0; i < 4; i++) {
            uint64_t fixed_edge = observe(&t, 0x5c0);

            step_to(&t, fixed_edge);
            g_assert_cmpuint(observe(&t, 0x608), ==, fixed_edge);
        }
    }
    fixture_stop(&t);
}

static void bit_conversion_frequencies(void)
{
    static const unsigned bit[] = {
        2400, 4800, 7200, 9600, 12000, 14400,
        16800, 19200, 21600, 24000, 26400, 28800,
    };
    static const unsigned conversion[] = {
        50400, 58800, 63000, 67200, 78400, 84000,
        89600, 57600, 72000, 76800, 96000,
    };
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 28, 0x7c00);
    for (unsigned g = 0; g < 3; g++) {
        codec_set(&t, 17 + 3 * g, 9600);
        for (unsigned high = 0; high < 16; high++) {
            for (unsigned low = 0; low < 16; low++) {
                bool defined = (high < ARRAY_SIZE(conversion) &&
                                low < ARRAY_SIZE(bit)) ||
                               (high == 15 && low == 15);
                uint64_t numerator, denominator;

                codec_set(&t, 16 + g * 3, (high << 4) | low);
                numerator = observe(&t, 0x700 + g * 0x20);
                denominator = observe(&t, 0x708 + g * 0x20);
                if (!defined) {
                    g_assert_cmpuint(denominator, ==, 0);
                    g_assert_cmpuint(numerator, ==, UINT64_MAX);
                } else if (high == 15) {
                    g_assert_cmpuint(numerator / denominator, ==,
                                     128 * 9600);
                } else {
                    g_assert_cmpuint(numerator * conversion[high], ==,
                                     (uint64_t)bit[low] * 9600 * 7 *
                                     denominator);
                }
                g_assert_cmpuint(observe(&t, 0x500 + g * 0x40 + 16), ==,
                                 9600 * 7);
            }
        }
        codec_set(&t, 16 + g * 3, 0);
        g_assert_cmpuint(observe(&t, 0x700 + g * 0x20) /
                         observe(&t, 0x708 + g * 0x20), ==, 3200);
        codec_set(&t, 16 + g * 3, 0x1000);
        g_assert_cmpuint(observe(&t, 0x700 + g * 0x20) /
                         observe(&t, 0x708 + g * 0x20), ==, 3400);
        codec_set(&t, 17 + g * 3, 48000);
        codec_set(&t, 16 + g * 3, 0x10ff);
        g_assert_cmpuint(observe(&t, 0x700 + g * 0x20) /
                         observe(&t, 0x708 + g * 0x20), ==, 6144200);
        codec_set(&t, 16 + g * 3, 0x14ff);
        g_assert_cmpuint(observe(&t, 0x710 + g * 0x20) /
                         observe(&t, 0x718 + g * 0x20), ==, 6144000);
        codec_set(&t, 16 + g * 3, 0x8000);
        g_assert_cmpuint(observe(&t, 0x708 + g * 0x20), ==, 0);
    }
    fixture_stop(&t);
}

static void phase_crossings(void)
{
    AudioFixture t = fixture_start("");
    bool advanced = false, retarded = false;

    codec_power(&t);
    codec_set(&t, 17, 48000);
    codec_set(&t, 28, 0x4c00);
    codec_set(&t, 15, 5);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 3);
    step(&t, 500000);
    qtest_writeq(t.qts, AUDIO + 8, (18 << 17) | 255);
    step(&t, 40000);
    for (unsigned tick = 0; tick < 12000 && !advanced; tick++) {
        uint64_t work = observe(&t, 0x518);
        uint64_t next = observe(&t, 0x500);
        uint64_t count = observe(&t, 0x600);

        g_assert_cmpuint(work, !=, INT64_MAX);
        step_to(&t, work);
        if (next > work && observe(&t, 0x608) == work) {
            double expected = work + 1000000000.0 / 48000 -
                              1000000000.0 / (48000 * 3000.0) + next - work;

            g_assert_cmpuint(observe(&t, 0x600), ==, count + 1);
            g_assert_cmpfloat(fabs((double)observe(&t, 0x500) - expected),
                              <=, 1.0);
            advanced = true;
        }
    }
    g_assert_true(advanced);
    qtest_writeq(t.qts, AUDIO + 8, (18 << 17) | 0x1ff);
    step(&t, 40000);
    for (unsigned tick = 0; tick < 12000 && !retarded; tick++) {
        uint64_t work = observe(&t, 0x518);
        uint64_t count = observe(&t, 0x600);

        step_to(&t, work);
        if ((int64_t)observe(&t, 0x508) < 0) {
            uint64_t after = observe(&t, 0x600);

            g_assert_cmpuint(after, >=, count);
            g_assert_cmpuint(after, <=, count + 1);
            g_assert_cmpuint(observe(&t, 0x500), >, work + 20833);
            retarded = true;
        }
    }
    g_assert_true(retarded);
    fixture_stop(&t);
}

static void dac_mix_branches(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    for (unsigned pair = 0; pair < 127 * 4; pair++) {
        memory_pair(&t, 0x1000 + pair * 8, 0x00100012, 0xfff00034);
        memory_pair(&t, 0x2000 + pair * 8, 0x00180056, 0xfff40078);
    }
    codec_set(&t, 25, 0x4000);
    codec_set(&t, 26, 0x550);
    codec_set(&t, 8, 0x8803);
    codec_set(&t, 27, 0x390);
    codec_set(&t, 10, 0x0808);
    for (unsigned d = 0; d < 2; d++) {
        qtest_writeq(t.qts, AUDIO + 0x40 + d * 0x20, 0);
        qtest_writeq(t.qts, AUDIO + 0x50 + d * 0x20, 0xfe0);
        qtest_writeq(t.qts, AUDIO + 0x40 + d * 0x20, 0x200);
    }
    step(&t, 1000000);
    g_assert_cmpint(node(&t, 0x100), ==, 0);
    g_assert_cmpint(node(&t, 0x110), ==, 10240);
    g_assert_cmpint(node(&t, 0x118), ==, -7168);
    qtest_writeq(t.qts, FIXTURE + 0x10, 2000);
    qtest_writeq(t.qts, FIXTURE + 0x18, -1000);
    codec_set(&t, 4, 0x0808);
    g_assert_cmpint(node(&t, 0x100), ==, 2000);
    g_assert_cmpint(node(&t, 0x108), ==, -1000);
    g_assert_cmpint(node(&t, 0x110), ==, 10240);
    codec_set(&t, 27, 0x290);
    step(&t, 100000);
    g_assert_cmpint(node(&t, 0x110), ==, 6144);
    g_assert_cmpint(node(&t, 0x118), ==, -3072);
    fixture_stop(&t);
}

static void underrun_mix(void)
{
    AudioFixture t = fixture_start("");

    codec_power(&t);
    codec_set(&t, 28, 0x4c00);
    codec_set(&t, 17, 48000);
    codec_set(&t, 15, 0x105);
    codec_set(&t, 26, 0x155);
    codec_set(&t, 13, 0);
    codec_set(&t, 8, 0x8801);
    codec_set(&t, 27, 0x183);
    codec_set(&t, 9, 0x0808);
    qtest_writeq(t.qts, FIXTURE, 20000);
    qtest_writeq(t.qts, FIXTURE + 8, -20000);
    qtest_writeq(t.qts, AUDIO + 8, (18 << 17) | 255);
    step(&t, 10000000);
    g_assert_cmphex(raw(&t, 1) & 0x100, ==, 0x100);
    g_assert_cmpint(node(&t, 0x100), ==, 20000);
    g_assert_cmpint(node(&t, 0x108), ==, -20000);
    codec_set(&t, 13, 0x3f3f);
    step(&t, 100000);
    g_assert_cmpint(node(&t, 0x100), ==, 0);
    g_assert_cmpint(node(&t, 0x108), ==, 0);
    fixture_stop(&t);
}

static void clock_continuity_and_reentry(void)
{
    AudioFixture t = fixture_start("");
    uint64_t before, commit, now, expected, edge;
    int64_t progress;

    codec_power(&t);
    codec_set(&t, 17, 48000);
    codec_set(&t, 28, 0x4c00);
    codec_set(&t, 15, 5);
    codec_set(&t, 26, 0x55);
    codec_set(&t, 27, 3);
    step(&t, 500000);
    before_stage(&t, 1, 0);
    qtest_writeq(t.qts, AUDIO + 8, (17 << 17) | 8000);
    next_serial(&t);
    qtest_writeq(t.qts, AUDIO + 8, 0x10000);
    before_stage(&t, 5, 0);
    now = observe(&t, 0x180);
    commit = observe(&t, 0x178);
    progress = observe(&t, 0x508);
    progress = (progress + (commit - now) * 48000 * 7 * 3) % 21000000000LL;
    expected = commit + (21000000000LL - progress + 8000 * 7 * 3 - 1) /
                         (8000 * 7 * 3);
    next_serial(&t);
    g_assert_cmpuint(observe(&t, 0x500), ==, expected);
    before = observe(&t, 0x600);
    step_to(&t, expected);
    g_assert_cmpuint(observe(&t, 0x600), ==, before + 1);
    g_assert_cmpuint(observe(&t, 0x608), ==, expected);
    codec_set(&t, 27, 0);
    codec_set(&t, 16, 0x80ff);
    codec_once(&t, 18, 0x1ab);
    step(&t, 1000000);
    g_assert_cmphex(observe(&t, 0x318), ==, 0x1ab);
    g_assert_cmpuint(observe(&t, 0x500), ==, INT64_MAX);
    commit = codec_once(&t, 16, 0xff);
    g_assert_cmpuint(observe(&t, 0x500), ==, commit + 125000);
    edge = observe(&t, 0x518);
    g_assert_cmpuint(edge, >, commit);
    step_to(&t, edge);
    g_assert_cmphex(observe(&t, 0x318), ==, 0x1aa);
    g_assert_cmpuint(observe(&t, 0x500), >, commit + 125000);
    codec_once(&t, 18, 1);
    edge = observe(&t, 0x518);
    step_to(&t, edge);
    g_assert_cmphex(observe(&t, 0x318), ==, 0);
    codec_once(&t, 18, 0x1ff);
    codec_once(&t, 18, 0x107);
    g_assert_cmphex(observe(&t, 0x318), ==, 0x107);
    step(&t, 10000);
    g_assert_cmphex(observe(&t, 0x318), ==, 0x100);
    fixture_stop(&t);
}

static void migration_active(gconstpointer opaque)
{
    bool backend = GPOINTER_TO_UINT(opaque);
    const char *args = backend ? "-audiodev none,id=host "
        "-global sgi-mace-audio-test.audiodev=host" : "";
    g_autofree char *incoming = g_strdup_printf("%s -incoming defer", args);
    AudioFixture from = fixture_start(args);
    AudioFixture to = fixture_start(incoming);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    uint8_t first[4096], second[4096];

    codec_power(&from);
    for (unsigned i = 0; i < 127 * 4; i++) {
        memory_pair(&from, 0x1000 + i * 8,
                      0x00123400 | (i & 255), 0xffcdef00 | (i & 255));
    }
    codec_set(&from, 28, 0x7c00);
    /* The pending response below crosses the two 32-slot ownership groups. */
    codec_set(&from, 26, 0x115);
    codec_set(&from, 25, 0xa0);
    qtest_writeq(from.qts, AUDIO + 0x40, 0);
    qtest_writeq(from.qts, AUDIO + 0x50, 0xfe0);
    qtest_writeq(from.qts, AUDIO + 0x40, 0x2e0);
    qtest_writeq(from.qts, AUDIO + 0x20, 0x2a0);
    codec_set(&from, 27, 0x183);
    step(&from, 350000);
    codec_set(&from, 9, 0x0808);
    before_stage(&from, 1, 1);
    qtest_writeq(from.qts, AUDIO + 8, (18 << 17) | 255);
    next_serial(&from);
    before_stage(&from, 5, 1);
    next_serial(&from);
    qtest_writeq(from.qts, AUDIO + 8, (18 << 17) | 0x10000);
    before_stage(&from, 2, 0);
    next_serial(&from);
    /* The qtest accelerator clock is not part of the migration stream. */
    qtest_clock_set(to.qts, observe(&from, 0x180));
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    g_assert_cmpuint(observe(&from, 0x180), ==, observe(&to, 0x180));
    if (backend) {
        g_assert_cmpuint(observe(&from, 0x350), ==, 3);
        g_assert_cmpuint(observe(&to, 0x350), ==, 3);
    }
    for (unsigned offset = 0; offset < 0x80; offset += 8) {
        g_assert_cmphex(qtest_readq(from.qts, AUDIO + offset), ==,
                        qtest_readq(to.qts, AUDIO + offset));
    }
    for (unsigned offset = 0x100; offset <= 0x130; offset += 8) {
        g_assert_cmphex(observe(&from, offset), ==, observe(&to, offset));
    }
    for (unsigned offset = 0x150; offset <= 0x178; offset += 8) {
        g_assert_cmphex(observe(&from, offset), ==, observe(&to, offset));
    }
    for (unsigned offset = 0x300; offset <= 0x348; offset += 8) {
        g_assert_cmphex(observe(&from, offset), ==, observe(&to, offset));
    }
    step(&from, 500000);
    step(&to, 500000);
    for (unsigned offset = 0; offset < 0x80; offset += 8) {
        g_assert_cmphex(qtest_readq(from.qts, AUDIO + offset), ==,
                        qtest_readq(to.qts, AUDIO + offset));
    }
    for (unsigned offset = 0x100; offset <= 0x130; offset += 8) {
        g_assert_cmphex(observe(&from, offset), ==, observe(&to, offset));
    }
    g_assert_cmpint(pread(from.fd, first, sizeof(first), 0), ==, sizeof(first));
    g_assert_cmpint(pread(to.fd, second, sizeof(second), 0), ==,
                    sizeof(second));
    g_assert_cmpmem(first, sizeof(first), second, sizeof(second));
    qtest_qmp_assert_success(to.qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(to.qts, AUDIO), ==, 3);
    g_assert_cmphex(raw(&to, 0), ==, 0xc001);
    fixture_stop(&to);
    if (g_file_test(uri + 5, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(unlink(uri + 5), ==, 0);
    }
    fixture_stop(&from);
}

static void migration_host_input(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=host,path=%s,input-path=%s "
        "-global sgi-mace-audio-test.audiodev=host", out, in);
    AudioFixture from, to;
    g_autofree char *uri = NULL;
    int32_t left, previous;
    uint64_t when, queued;

    write_wav_input(in, 40000, true);
    from = fixture_start(args);
    /* No input on the destination: only the stream can carry the samples. */
    to = fixture_start("-incoming defer -audiodev none,id=host "
                       "-global sgi-mace-audio-test.audiodev=host");
    uri = g_strdup_printf("unix:%s/migrate", from.dir);
    codec_power(&from);
    codec_set(&from, 27, 0x93);
    step(&from, 5000000);
    left = node(&from, 0x138);
    g_assert_cmpint(left, >, 0);
    g_assert_cmpint(node(&from, 0x140), ==, -left);
    previous = node(&from, 0x368);
    when = observe(&from, 0x378);
    queued = observe(&from, 0x360);
    g_assert_cmpint(previous, ==, left - 1);
    g_assert_cmpuint(queued, >, 0);
    qtest_clock_set(to.qts, observe(&from, 0x180));
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    g_assert_cmpint(node(&to, 0x138), ==, left);
    g_assert_cmpint(node(&to, 0x140), ==, -left);
    /* The blend's other end, its tick time and the queue come across. */
    g_assert_cmpint(node(&to, 0x368), ==, previous);
    g_assert_cmpuint(observe(&to, 0x378), ==, when);
    g_assert_cmpuint(observe(&to, 0x360), ==, queued);
    /* The queued frames carry on: 1 ms later the ramp is 48 frames on. */
    step(&to, 1000000);
    g_assert_cmpint(node(&to, 0x138), >=, left + 47);
    g_assert_cmpint(node(&to, 0x138), <=, left + 49);
    g_assert_cmpint(node(&to, 0x140), ==, -node(&to, 0x138));
    fixture_stop(&to);
    if (g_file_test(uri + 5, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(unlink(uri + 5), ==, 0);
    }
    fixture_stop(&from);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void migration_calibration(void)
{
    AudioFixture from = fixture_start("");
    AudioFixture to = fixture_start("-incoming defer");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    uint64_t commit;

    codec_init(&from);
    commit = codec_once(&from, 28, 0x0400);
    step(&from, 100000000);
    /* The qtest accelerator clock is not part of the migration stream. */
    qtest_clock_set(to.qts, observe(&from, 0x180));
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    g_assert_cmpuint(observe(&from, 0x180), ==, observe(&to, 0x180));
    g_assert_cmphex(raw(&from, 0), ==, 0x4001);
    g_assert_cmphex(raw(&to, 0), ==, 0x4001);
    step_to(&from, commit + 474000000 - 1);
    step_to(&to, commit + 474000000 - 1);
    g_assert_cmphex(raw(&from, 0), ==, 0x4001);
    g_assert_cmphex(raw(&to, 0), ==, 0x4001);
    step(&from, 1);
    step(&to, 1);
    g_assert_cmphex(raw(&from, 0), ==, 1);
    g_assert_cmphex(raw(&to, 0), ==, 1);
    fixture_stop(&to);
    if (g_file_test(uri + 5, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(unlink(uri + 5), ==, 0);
    }
    fixture_stop(&from);
}

static void capture_partial_ram(void)
{
    AudioFixture t = fixture_start(
        "-global sgi-mace-audio-test.mapped-bytes=17");
    uint8_t guard[32], actual[sizeof(guard)];

    memset(guard, 0x59, sizeof(guard));
    g_assert_cmpint(pwrite(t.fd, guard, sizeof(guard), 0), ==, sizeof(guard));
    codec_power(&t);
    codec_set(&t, 26, 0x15);
    codec_set(&t, 27, 0x83);
    qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
    step(&t, 500000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
    g_assert_cmpuint(observe(&t, 0x168) & 255, ==, 2);
    g_assert_cmphex(observe(&t, 0x190) & 8, ==, 0);
    g_assert_cmpint(pread(t.fd, actual, sizeof(actual), 0), ==, sizeof(actual));
    g_assert_cmpmem(guard, sizeof(guard), actual, sizeof(actual));
    fixture_stop(&t);
}

/* A SYNC reference has nothing on the pin, and says so. */
static void sync_clock_logs(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-log-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "log", NULL);
    g_autofree char *args = g_strdup_printf("-d unimp -D %s", log);
    g_autofree char *text = NULL;
    AudioFixture t = fixture_start(args);

    codec_power(&t);
    codec_set(&t, 19, 0x8000);
    /* An idle codec applies the write at the next access. */
    g_assert_cmphex(raw(&t, 19), ==, 0x8000);
    fixture_stop(&t);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "no signal on SYNC2"));
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A capture block due at save is the destination's to write, and only its. */
static void migration_capture_due(void)
{
    AudioFixture from = fixture_start("");
    AudioFixture to = fixture_start("-incoming defer");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);
    static const uint8_t zero[1024];
    uint8_t data[1024];
    uint64_t wptr;
    int64_t now;

    codec_power(&from);
    codec_set(&from, 26, 0x55);
    codec_set(&from, 27, 0x93);
    qtest_writeq(from.qts, AUDIO + 0x20, 0);
    qtest_writeq(from.qts, AUDIO + 0x20, 0x200);
    qtest_writeq(from.qts, FIXTURE + 0x3d0, 0);
    now = qtest_clock_step(from.qts, 1000000);
    qtest_clock_set(to.qts, now);
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    g_assert_cmpint(pread(from.fd, data, sizeof(data), 0), ==, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), zero, sizeof(zero));

    step(&to, 1000);
    /* 1 ms is 48 frames, so about 12 blocks of 32 bytes, each full. */
    wptr = qtest_readq(to.qts, AUDIO + 0x30);
    g_assert_cmpuint(wptr, >=, 11 * 32);
    g_assert_cmpuint(wptr, <=, 13 * 32);
    g_assert_cmpint(pread(to.fd, data, sizeof(data), 0), ==, sizeof(data));
    for (unsigned i = 0; i < wptr; i += 4) {
        g_assert_cmphex((uint32_t)ldl_be_p(data + i), ==, 0xff);
    }
    g_assert_cmpmem(data + wptr, sizeof(data) - wptr, zero,
                    sizeof(data) - wptr);
    fixture_stop(&to);
    if (g_file_test(uri + 5, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(unlink(uri + 5), ==, 0);
    }
    fixture_stop(&from);
}

static void crime_dma_holes(void)
{
    AudioFixture t = fixture_start_config("", true);
    uint8_t guard[0x2000], actual[sizeof(guard)];

    for (unsigned bank = 0; bank < 8; bank++) {
        qtest_writeq(t.qts, 0x14000208 + 8 * bank, 0x100);
    }
    step(&t, 100);
    qtest_writeq(t.qts, AUDIO, 0);
    step(&t, 700000);
    codec_set(&t, 28, 0x4400);
    step(&t, 474000000);
    codec_set(&t, 26, 0x115);
    codec_set(&t, 27, 0x183);
    memset(guard, 0x59, sizeof(guard));
    for (unsigned view = 0; view < 2; view++) {
        uint32_t base = view ? 0x80000000 : 0x40000000;

        for (unsigned i = 0; i < 3; i++) {
            qtest_writeq(t.qts, AUDIO + 0x20 + i * 0x20, 0x400);
        }
        for (unsigned out = 0; out < 2; out++) {
            uint64_t ch = AUDIO + 0x40 + out * 0x20;
            uint32_t error = 0x20 << (2 * out);

            codec_set(&t, 27, out ? 0x283 : 0x183);
            qtest_writeq(t.qts, 0x1f310000, base);
            for (unsigned pair = 0; pair < 4; pair++) {
                memory_pair(&t, 0x1000 * (out + 1) + pair * 8,
                            0x001234ff, 0xffedccff);
            }
            qtest_writeq(t.qts, ch, 0);
            qtest_writeq(t.qts, ch + 0x10, 32);
            qtest_writeq(t.qts, ch, 0x200);
            step(&t, 300000);
            g_assert_cmphex(qtest_readq(t.qts, ch + 8), ==, 32);
            qtest_writeq(t.qts, ch, 0x400);
            qtest_writeq(t.qts, 0x1f310000, base + 0x08000000);
            qtest_writeq(t.qts, 0x14000250, 0);
            qtest_writeq(t.qts, ch, 0);
            qtest_writeq(t.qts, ch + 0x10, 32);
            qtest_writeq(t.qts, ch, 0x200);
            step(&t, 300000);
            g_assert_cmphex(qtest_readq(t.qts, ch + 8), ==, 0);
            g_assert_cmphex(qtest_readq(t.qts, 0x1f310010) & error, ==, error);
            /* A MACE read, by audio output 1 or 2. */
            g_assert_cmphex(qtest_readq(t.qts, 0x14000250), ==,
                            0x02000092 + out);
            g_assert_cmphex(qtest_readq(t.qts, 0x14000258), ==,
                            0x08001000 + 0x1000 * out);
            qtest_writeq(t.qts, ch, 0x400);
        }
        qtest_writeq(t.qts, 0x14000250, 0);
        g_assert_cmpint(pwrite(t.fd, guard, sizeof(guard), 0), ==,
                        sizeof(guard));
        qtest_writeq(t.qts, AUDIO + 0x20, 0x200);
        step(&t, 300000);
        g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x30), ==, 0);
        g_assert_cmphex(qtest_readq(t.qts, 0x1f310010) & 8, ==, 0);
        /* A MACE write, by audio input. */
        g_assert_cmphex(qtest_readq(t.qts, 0x14000250), ==, 0x04000097);
        g_assert_cmphex(qtest_readq(t.qts, 0x14000258), ==, 0x08000000);
        g_assert_cmpint(pread(t.fd, actual, sizeof(actual), 0), ==,
                        sizeof(actual));
        g_assert_cmpmem(guard, sizeof(guard), actual, sizeof(actual));
    }
    fixture_stop(&t);
}

static void backend_progress(void)
{
    AudioFixture t = fixture_start("-audiodev none,id=host "
        "-global sgi-mace-audio-test.audiodev=host");

    g_assert_cmpuint(observe(&t, 0x350), ==, 3);
    codec_power(&t);
    codec_set(&t, 26, 0x155);
    codec_set(&t, 27, 0x100);
    qtest_writeq(t.qts, AUDIO + 0x40, 0x280);
    step(&t, 100000000);
    g_assert_cmpuint(msc(&t, 1), >, 4000);
    g_assert_cmphex(qtest_readq(t.qts, AUDIO + 0x48), ==, 0);
    g_assert_cmpuint(observe(&t, 0x358), <=, 2048);
    fixture_stop(&t);
}

/* A late main loop offers the backend what the queue cannot hold. */
static void host_queue_backlog(void)
{
    AudioFixture t = fixture_start(
        "-audiodev none,id=host,timer-period=10000000 "
        "-global sgi-mace-audio-test.audiodev=host "
        "-global sgi-mace-audio-test.x-codec-lazy=off");

    codec_init(&t);
    /* 2400 frames fall due before the backend's first callback. */
    step(&t, 50000000);
    /* The backend's 1114-frame default buffer took what overflowed. */
    g_assert_cmpuint(observe(&t, 0x358), ==, 2400 - 1114);
    fixture_stop(&t);
}

/* The host callbacks catch an idle codec up, so its own timer stays slow. */
static void backend_idle_wakes(void)
{
    AudioFixture t = fixture_start("-audiodev none,id=host "
        "-global sgi-mace-audio-test.audiodev=host");
    uint64_t wakes, frames;

    codec_power(&t);
    wakes = observe(&t, 0x3c0);
    frames = observe(&t, 0x3e0);
    /* Short of the slow tick: only a callback can run the codec. */
    for (unsigned i = 0; i < 5; i++) {
        step(&t, 10000000);
    }
    g_assert_cmpuint(observe(&t, 0x3e0) - frames, >, 500);
    g_assert_cmpuint(observe(&t, 0x3c0) - wakes, <=, 1);
    fixture_stop(&t);
}

/* A ring no sample can leave costs no wakes until the guest acts. */
static void stuck_playback_wakes(void)
{
    for (unsigned faulted = 0; faulted < 2; faulted++) {
        AudioFixture t = fixture_start("");
        uint64_t wakes;

        codec_power(&t);
        codec_set(&t, 26, 0x150);
        if (faulted) {
            qtest_writeq(t.qts, FIXTURE + 0x188, 0x7fff0000);
        }
        codec_set(&t, 27, faulted ? 0x100 : 0);
        qtest_writeq(t.qts, AUDIO + 0x40, 0);
        qtest_writeq(t.qts, AUDIO + 0x50, 0x400);
        qtest_writeq(t.qts, AUDIO + 0x40, 0x200);
        step(&t, 1000000);
        g_assert_cmphex(observe(&t, 0x168), ==, faulted ? 2 << 8 : 0);
        wakes = observe(&t, 0x3c0);
        for (unsigned i = 0; i < 1000; i++) {
            step(&t, 10000);
        }
        g_assert_cmpuint(observe(&t, 0x3c0) - wakes, <=, 1);
        if (!faulted) {
            /* Enabling the DAC starts the ring at the codec's next pass. */
            codec_set(&t, 27, 0x100);
            step(&t, 500000);
            g_assert_cmpuint(qtest_readq(t.qts, AUDIO + 0x48), >, 0);
        }
        fixture_stop(&t);
    }
}

/* A stream saved with no host audio plays where the target has one. */
static void migration_gains_backend(void)
{
    AudioFixture from = fixture_start("");
    AudioFixture to = fixture_start("-incoming defer -audiodev none,id=host "
        "-global sgi-mace-audio-test.audiodev=host");
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", from.dir);

    codec_power(&from);
    qtest_clock_set(to.qts, observe(&from, 0x180));
    qtest_qmp_assert_success(to.qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    /* The first sample is due at once. */
    g_assert_cmpuint(observe(&to, 0x358), <=, 1);
    step(&to, 1000000);
    /* 48 samples in a millisecond, less any the backend has taken. */
    g_assert_cmpuint(observe(&to, 0x358), >, 0);
    fixture_stop(&to);
    if (g_file_test(uri + 5, G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(unlink(uri + 5), ==, 0);
    }
    fixture_stop(&from);
}

static void mace_connection(void)
{
    QTestState *qts = qtest_init("-M none -cpu R10000 -nodefaults "
                                "-device sgi-mace,id=mace");

    qtest_sysbus_mmio_map(qts, "/machine/peripheral/mace", 0, 0x1f000000);
    qtest_irq_intercept_out_named(qts, "/machine/peripheral/mace", "crime");
    g_assert_cmphex(qtest_readq(qts, AUDIO), ==, 3);
    g_assert_cmphex(qtest_readq(qts, AUDIO + 0x20), ==, 0x400);
    qtest_writeq(qts, 0x1f310000, 0x40000000);
    /* The PROM leaves audio out of reset, then IRIX moves the base. */
    qtest_writeq(qts, AUDIO + 0x20, 0);
    qtest_writeq(qts, 0x1f310000, 0x40008000);
    g_assert_cmphex(qtest_readq(qts, 0x1f310000), ==, 0x40008010);
    qtest_writeq(qts, 0x1f310000, 0x40000001);
    g_assert_cmphex(qtest_readq(qts, 0x1f310000), ==, 0x40000011);
    qtest_clock_step(qts, 100);
    qtest_writeq(qts, AUDIO, 0);
    qtest_clock_step(qts, 700000);
    g_assert_cmphex(qtest_readq(qts, AUDIO), ==, 2);
    qtest_writeq(qts, AUDIO + 0x10, 1);
    qtest_writeq(qts, 0x1f310018, 1);
    g_assert_true(qtest_get_irq(qts, 6));
    g_assert_cmphex(qtest_readq(qts, 0x1f310010) & 255, ==, 1);
    qtest_writeq(qts, 0x1f310010, 255);
    g_assert_true(qtest_get_irq(qts, 6));
    qtest_writeq(qts, AUDIO + 0x10, 0);
    g_assert_false(qtest_get_irq(qts, 6));
    qtest_set_irq_in(qts, "/machine/peripheral/mace", "volume", 0, 1);
    qtest_writeq(qts, 0x1f310018, 2);
    g_assert_true(qtest_get_irq(qts, 6));
    g_assert_cmphex(qtest_readq(qts, AUDIO) & (1U << 23), ==, 1U << 23);
    qtest_writel(qts, AUDIO, 0);
    g_assert_true(qtest_get_irq(qts, 6));
    qtest_writel(qts, AUDIO + 4, 0);
    g_assert_false(qtest_get_irq(qts, 6));
    for (unsigned i = 0; i < 3; i++) {
        uint64_t value = 0x1234567887654321ULL + i;
        uint64_t pair = 0x1f340020 + 8 * i;

        qtest_writeq(qts, pair, value);
        g_assert_cmphex(qtest_readq(qts, pair), ==, value);
        g_assert_cmphex(qtest_readl(qts, pair), ==, value >> 32);
        g_assert_cmphex(qtest_readl(qts, pair + 4), ==, (uint32_t)value);
    }
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, AUDIO), ==, 3);
    g_assert_cmphex(qtest_readq(qts, 0x1f340020), ==, 0);
    qtest_quit(qts);
}

typedef struct Pick {
    unsigned reg;
    uint16_t value[8];
} Pick;

/* Codec values that reach idle, busy and rejected configurations. */
static const Pick picks[] = {
    { 28, { 0x4400, 0x0400, 0x4c00, 0x5c00, 0x7c00, 0xc400, 0x0c00, 0x4400 } },
    { 27, { 0, 0x93, 0x100, 0x183, 0x1393, 0x300, 0x80, 0x1000 } },
    { 26, { 0, 0x55, 0x155, 0x555, 0x115, 0x80, 0x40, 0x20 } },
    { 25, { 0, 0xa0, 0x4000, 0x8000, 0x1, 0, 0xa0, 0 } },
    { 15, { 0, 0x105, 0x205, 0x305, 0x1, 0x5, 0x100, 0 } },
    { 16, { 0, 0x800, 0x8000, 0xff, 0x1ff, 0, 0x400, 0x2ff } },
    { 17, { 48000, 44100, 24000, 8000, 0, 32000, 11025, 48000 } },
    { 19, { 0, 0x800, 0x8000, 0xff, 0, 0x400, 0xff, 0 } },
    { 20, { 44100, 48000, 22050, 8000, 0, 16000, 11025, 48000 } },
    { 8, { 0x8803, 0x8868, 0, 0x8000, 0x0808, 0x8888, 0x80, 0x8863 } },
    { 3, { 0x0808, 0, 0x8080, 0x1f1f, 0x0808, 0, 0x8888, 0x0a0a } },
    { 9, { 0x0808, 0, 0x8080, 0x3f3f, 0x0808, 0x2020, 0x8888, 0x0a0a } },
    { 10, { 0x0808, 0, 0x8080, 0x3f3f, 0x0808, 0x2020, 0x8888, 0x0a0a } },
    { 13, { 0, 0x8080, 0x0808, 0x3f3f, 0x8888, 0, 0x2020, 0x0808 } },
    { 2, { 0, 0x0101, 0x2020, 0x4141, 0x6060, 0xa0a0, 0xc0c0, 0xe0e0 } },
    { 4, { 0x8888, 0, 0x0808, 0x1f1f, 0x8888, 0x0a0a, 0x8080, 0 } },
    { 18, { 0, 0x1ff, 0x10, 0x100, 0x5, 0xff, 0x101, 0x80 } },
    { 21, { 0, 0x1ff, 0x10, 0x100, 0x5, 0xff, 0x101, 0x80 } },
    { 1, { 0, 0xf, 0x300, 0x30f, 0, 0, 0, 0 } },
};

static const uint64_t gaps[] = {
    1, 17, 20833, 62500, 124999, 125000, 125001, 1000000, 7000000, 33000000,
    100000000, 150000000, 474000000,
};

static const uint64_t channel_words[] = {
    0, 1, 0x80, 0x100, 0x200, 0x280, 0x2a0, 0x2e0, 0x400,
};

static unsigned snapshot(AudioFixture *t, uint64_t *out)
{
    unsigned n = 0;

    for (unsigned off = 0; off < 0x80; off += 8) {
        out[n++] = qtest_readq(t->qts, AUDIO + off);
    }
    for (unsigned off = 0x100; off < 0x1a0; off += 8) {
        out[n++] = observe(t, off);
    }
    for (unsigned off = 0x200; off < 0x300; off += 8) {
        out[n++] = observe(t, off);
    }
    for (unsigned off = 0x300; off < 0x3a0; off += 8) {
        /* The timer's due time is the one thing allowed to differ. */
        if (off != 0x390) {
            out[n++] = observe(t, off);
        }
    }
    for (unsigned off = 0x400; off < 0x418; off += 8) {
        out[n++] = observe(t, off);
    }
    for (unsigned clock = 0; clock < 4; clock++) {
        for (unsigned off = 0; off < 40; off += 8) {
            out[n++] = observe(t, 0x500 + clock * 0x40 + off);
        }
    }
    for (unsigned conv = 0; conv < 4; conv++) {
        out[n++] = observe(t, 0x600 + conv * 0x20);
        out[n++] = observe(t, 0x608 + conv * 0x20);
    }
    out[n++] = qtest_get_irq(t->qts, 0);
    return n;
}

static void same_state(AudioFixture *lazy, AudioFixture *ticked, unsigned seed,
                       unsigned step_no, const char *what)
{
    uint64_t a[256], b[256];
    unsigned n = snapshot(lazy, a);

    g_assert_cmpuint(n, ==, snapshot(ticked, b));
    for (unsigned i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            g_test_message("seed %u step %u after %s: item %u lazy %" PRIx64
                           " ticked %" PRIx64, seed, step_no, what, i, a[i],
                           b[i]);
        }
        g_assert_cmphex(a[i], ==, b[i]);
    }
}

static void both_write(AudioFixture *x, AudioFixture *y, uint64_t addr,
                       uint64_t value)
{
    qtest_writeq(x->qts, addr, value);
    qtest_writeq(y->qts, addr, value);
}

/* Lands on the end of a skipped span, where a stale or missing update shows. */
static uint64_t boundary_gap(AudioFixture *t, GRand *rnd)
{
    static const uint64_t past[] = { 0, 1, 20833, 499999 };
    uint64_t now = observe(t, 0x180);
    uint64_t begin = observe(t, 0x178);
    uint64_t span = 500000 * g_rand_int_range(rnd, 2, 7) - 1 +
                    past[g_rand_int_range(rnd, 0, ARRAY_SIZE(past))];

    for (unsigned clock = 0; clock < 4; clock++) {
        begin = MIN(begin, observe(t, 0x500 + clock * 0x40));
    }
    return begin < now + span && begin + span > now ? begin + span - now : 1;
}

static void lazy_ops(AudioFixture *lazy, AudioFixture *ticked, GRand *rnd,
                     unsigned seed, unsigned steps)
{
    for (unsigned n = 1; n <= steps; n++) {
        const char *what = "step";
        unsigned op = g_rand_int_range(rnd, 0, 20);
        unsigned ch = g_rand_int_range(rnd, 0, 3);
        uint64_t base = AUDIO + 0x20 + ch * 0x20;

        if (op < 5) {
            uint64_t gap = gaps[g_rand_int_range(rnd, 0, ARRAY_SIZE(gaps))];

            step(lazy, gap);
            step(ticked, gap);
        } else if (op == 5) {
            uint64_t gap = g_rand_int_range(rnd, 1000, 120000000);

            step(lazy, gap);
            step(ticked, gap);
        } else if (op == 6) {
            uint64_t gap = boundary_gap(lazy, rnd);

            what = "boundary step";
            step(lazy, gap);
            step(ticked, gap);
        } else if (op < 11) {
            const Pick *p = &picks[g_rand_int_range(rnd, 0,
                                                    ARRAY_SIZE(picks))];
            uint16_t value = g_rand_int_range(rnd, 0, 8) == 7 ?
                             g_rand_int(rnd) : p->value[g_rand_int_range(rnd,
                                                                         0, 8)];
            uint64_t dir = g_rand_boolean(rnd) ? 0 : 0x10000;

            what = "codec command";
            both_write(lazy, ticked, AUDIO + 8,
                       ((uint64_t)p->reg << 17) | (dir ? dir : value));
        } else if (op == 11) {
            uint64_t word = channel_words[g_rand_int_range(rnd, 0,
                                          ARRAY_SIZE(channel_words))];

            what = "channel";
            both_write(lazy, ticked, base + 8 * g_rand_int_range(rnd, 0, 3),
                       g_rand_boolean(rnd) ? word : word << 4);
        } else if (op == 12) {
            what = "playback ring";
            both_write(lazy, ticked, base, 0);
            both_write(lazy, ticked, base + 0x10, 0xfe0);
            both_write(lazy, ticked, base, ch ? 0x280 : 0x200);
        } else if (op == 13) {
            what = "channel off";
            both_write(lazy, ticked, base, 0);
        } else if (op == 14) {
            what = "mask";
            both_write(lazy, ticked, AUDIO + 0x10,
                       g_rand_boolean(rnd) ? 0 : 1);
        } else if (op == 15) {
            what = "input";
            both_write(lazy, ticked, FIXTURE + 8 * g_rand_int_range(rnd, 0,
                       16), (int32_t)g_rand_int_range(rnd, -3000, 3000));
        } else if (op == 16) {
            what = "pin";
            both_write(lazy, ticked, FIXTURE + 0x138 +
                       8 * g_rand_int_range(rnd, 0, 2), g_rand_int(rnd) & 1);
        } else if (op == 17) {
            what = "timestamp";
            both_write(lazy, ticked, FIXTURE + 0x400 +
                       8 * g_rand_int_range(rnd, 0, 3), g_rand_int(rnd));
        } else if (op == 18) {
            what = "codec reset pulse";
            both_write(lazy, ticked, AUDIO, 1);
            step(lazy, 200);
            step(ticked, 200);
            both_write(lazy, ticked, AUDIO, 0);
        } else {
            what = "ttl wired";
            both_write(lazy, ticked, FIXTURE + 0x388, g_rand_boolean(rnd));
        }
        same_state(lazy, ticked, seed, n, what);
        if (op >= 7 && g_rand_boolean(rnd)) {
            /* Leave the new configuration idle long enough to skip over. */
            uint64_t gap = g_rand_int_range(rnd, 1000, 60000000);

            step(lazy, gap);
            step(ticked, gap);
            same_state(lazy, ticked, seed, n, "settling");
        }
    }
}

static gsize find_audio_section(const char *stream, gsize len)
{
    const char name[] = "sgi-mace-audio-test";

    for (gsize i = 0; i + sizeof(name) <= len; i++) {
        if (!memcmp(stream + i, name, sizeof(name) - 1)) {
            return i;
        }
    }
    g_assert_not_reached();
}

/* The saved stream is the migrated state: it must not tell them apart. */
static void same_stream(AudioFixture *lazy, AudioFixture *ticked)
{
    g_autofree char *uri_a = g_strdup_printf("file:%s/stream", lazy->dir);
    g_autofree char *uri_b = g_strdup_printf("file:%s/stream", ticked->dir);
    g_autofree gchar *stream_a = NULL;
    g_autofree gchar *stream_b = NULL;
    gsize len_a, len_b;

    sgi_migrate_stopped(lazy->qts, uri_a);
    sgi_migrate_stopped(ticked->qts, uri_b);
    g_assert_true(g_file_get_contents(uri_a + 5, &stream_a, &len_a, NULL));
    g_assert_true(g_file_get_contents(uri_b + 5, &stream_b, &len_b, NULL));
    /* Compare from the audio device's section: earlier ones differ by run. */
    gsize at_a = find_audio_section(stream_a, len_a);
    gsize at_b = find_audio_section(stream_b, len_b);

    g_assert_cmpuint(len_a - at_a, ==, len_b - at_b);
    g_assert_cmpmem(stream_a + at_a, len_a - at_a, stream_b + at_b,
                    len_b - at_b);
    unlink(uri_a + 5);
    unlink(uri_b + 5);
}

static void lazy_run(unsigned seed, unsigned steps)
{
    AudioFixture lazy = fixture_start("");
    AudioFixture ticked = fixture_start("-global sgi-mace-audio-test."
                                         "x-codec-lazy=off");
    GRand *rnd = g_rand_new_with_seed(seed);

    for (unsigned i = 0; i < 2; i++) {
        AudioFixture *t = i ? &ticked : &lazy;

        codec_power(t);
        codec_set(t, 26, 0x555);
        codec_set(t, 8, 0x8803);
        codec_set(t, 27, 0x1393);
        codec_set(t, 3, 0x0808);
        codec_set(t, 9, 0x0808);
    }
    same_state(&lazy, &ticked, seed, 0, "setup");
    lazy_ops(&lazy, &ticked, rnd, seed, steps);
    /* Idle again, so no timer catches up; saving must, the reference reads. */
    both_write(&lazy, &ticked, AUDIO + 0x10, 0);
    both_write(&lazy, &ticked, FIXTURE + 0x388, 0);
    for (unsigned ch = 0; ch < 3; ch++) {
        both_write(&lazy, &ticked, AUDIO + 0x20 + ch * 0x20, 0);
    }
    step(&lazy, 7300000);
    step(&ticked, 7300000);
    observe(&ticked, 0x150);
    same_stream(&lazy, &ticked);
    g_rand_free(rnd);
    fixture_stop(&lazy);
    fixture_stop(&ticked);
}

/* Settling states a probe lap must refuse: gain ramps, power and start-up. */
static void lazy_transients(void)
{
    static const struct {
        unsigned reg;
        uint16_t value;
        uint64_t gap;
    } script[] = {
        { 8, 0x8868, 2000000 }, { 9, 0x2020, 20000000 },
        { 10, 0x1010, 3000000 }, { 27, 0, 3000000 }, { 27, 0x1393, 3000000 },
        { 27, 0x1393, 20000000 }, { 28, 0xc400, 20000000 },
        { 28, 0x4400, 30000000 }, { 28, 0x4400, 600000000 },
        { 28, 0x4400, 300000000 }, { 27, 0x1393, 5000000 },
        { 26, 0x115, 40000000 },
        { 26, 0x555, 40000000 }, { 15, 0x105, 40000000 },
    };
    AudioFixture lazy = fixture_start("");
    AudioFixture ticked = fixture_start("-global sgi-mace-audio-test."
                                         "x-codec-lazy=off");

    for (unsigned i = 0; i < 2; i++) {
        AudioFixture *t = i ? &ticked : &lazy;

        codec_power(t);
        codec_set(t, 26, 0x555);
        codec_set(t, 8, 0x8803);
        codec_set(t, 27, 0x1393);
        codec_set(t, 3, 0x0808);
        codec_set(t, 9, 0x0808);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(script); i++) {
        both_write(&lazy, &ticked, AUDIO + 8,
                   ((uint64_t)script[i].reg << 17) | script[i].value);
        step(&lazy, script[i].gap);
        step(&ticked, script[i].gap);
        same_state(&lazy, &ticked, 0, i, "script");
    }
    /* Stamps run on every channel out of reset, then power drops mid-skip. */
    for (unsigned ch = 0; ch < 3; ch++) {
        both_write(&lazy, &ticked, AUDIO + 0x20 + ch * 0x20, 0);
    }
    step(&lazy, 600000000);
    step(&ticked, 600000000);
    for (int level = 1; level >= 0; level--) {
        both_write(&lazy, &ticked, FIXTURE + 0x140, level);
        step(&lazy, 20000000);
        step(&ticked, 20000000);
        same_state(&lazy, &ticked, 0, 50 + level, "power pin");
    }
    both_write(&lazy, &ticked, AUDIO, 1);
    step(&lazy, 200);
    step(&ticked, 200);
    both_write(&lazy, &ticked, AUDIO, 0);
    for (unsigned i = 0; i < 4; i++) {
        step(&lazy, 1000000 + i * 40000000);
        step(&ticked, 1000000 + i * 40000000);
        same_state(&lazy, &ticked, 0, 100 + i, "reset");
    }
    same_stream(&lazy, &ticked);
    fixture_stop(&lazy);
    fixture_stop(&ticked);
}

/* Host input left in a stream, loaded where no backend renews it. */
static void lazy_after_load(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=host,path=%s,input-path=%s "
        "-global sgi-mace-audio-test.audiodev=host", out, in);
    AudioFixture from, lazy, ticked;
    g_autofree char *uri = NULL;
    GRand *rnd = g_rand_new_with_seed(77);

    write_wav_input(in, 40000, true);
    from = fixture_start(args);
    lazy = fixture_start("-incoming defer");
    ticked = fixture_start("-incoming defer -global sgi-mace-audio-test."
                            "x-codec-lazy=off");
    uri = g_strdup_printf("file:%s/stream", from.dir);
    codec_power(&from);
    codec_set(&from, 26, 0x555);
    codec_set(&from, 27, 0x93);
    step(&from, 5000000);
    g_assert_cmpint(node(&from, 0x138), !=, 0);
    sgi_migrate_stopped(from.qts, uri);
    for (unsigned i = 0; i < 2; i++) {
        AudioFixture *t = i ? &ticked : &lazy;

        qtest_clock_set(t->qts, observe(&from, 0x180));
        qtest_qmp_assert_success(t->qts, "{'execute':'migrate-incoming',"
                                 "'arguments':{'uri':%s}}", uri);
        sgi_wait_migration(t->qts, "completed");
    }
    same_state(&lazy, &ticked, 77, 0, "load");
    lazy_ops(&lazy, &ticked, rnd, 77, 40);
    g_rand_free(rnd);
    fixture_stop(&lazy);
    fixture_stop(&ticked);
    unlink(uri + 5);
    fixture_stop(&from);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* Live input in a stream is silence where no voice renews it. */
static void migration_drops_input(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=host,path=%s,input-path=%s "
        "-global sgi-mace-audio-test.audiodev=host", out, in);
    g_autofree char *uri = NULL;
    AudioFixture from, to;

    write_wav_input(in, 40000, true);
    from = fixture_start(args);
    to = fixture_start("-incoming defer");
    uri = g_strdup_printf("file:%s/stream", from.dir);
    codec_power(&from);
    codec_set(&from, 26, 0x555);
    codec_set(&from, 27, 0x93);
    step(&from, 5000000);
    g_assert_cmpint(node(&from, 0x138), !=, node(&from, 0x368));
    sgi_migrate_stopped(from.qts, uri);
    qtest_clock_set(to.qts, observe(&from, 0x180));
    qtest_qmp_assert_success(to.qts, "{'execute':'migrate-incoming',"
                             "'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(to.qts, "completed");
    for (unsigned offset = 0; offset < 0x10; offset += 8) {
        g_assert_cmpint(node(&to, 0x138 + offset), ==, 0);
        g_assert_cmpint(node(&to, 0x368 + offset), ==, 0);
    }
    step(&to, 300000000);
    g_assert_cmpuint(observe(&to, 0x3a8), >, 0);
    fixture_stop(&to);
    unlink(uri + 5);
    fixture_stop(&from);
    g_assert_cmpint(unlink(in), ==, 0);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void lazy_setup(AudioFixture *lazy, AudioFixture *ticked)
{
    for (unsigned i = 0; i < 2; i++) {
        AudioFixture *t = i ? ticked : lazy;

        codec_power(t);
        codec_set(t, 26, 0x555);
        codec_set(t, 8, 0x8803);
        codec_set(t, 27, 0x1393);
        codec_set(t, 3, 0x0808);
        codec_set(t, 9, 0x0808);
    }
}

/* An idle codec skips laps, and per-event replay never does. */
static void lazy_skips_idle_laps(void)
{
    AudioFixture lazy = fixture_start("");
    AudioFixture ticked = fixture_start("-global sgi-mace-audio-test."
                                         "x-codec-lazy=off");

    lazy_setup(&lazy, &ticked);
    step(&lazy, 300000000);
    step(&ticked, 300000000);
    same_state(&lazy, &ticked, 0, 0, "idle");
    g_assert_cmpuint(observe(&lazy, 0x3a8), >, 0);
    g_assert_cmpuint(observe(&ticked, 0x3a8), ==, 0);
    fixture_stop(&lazy);
    fixture_stop(&ticked);
}

/* fast: serial clock 16.384 MHz and a 54 kHz DAC, a slot per 18519 ns. */
static void playback_start(AudioFixture *t, unsigned blocks, uint64_t control,
                           bool fast)
{
    codec_power(t);
    codec_set(t, 27, 0);
    qtest_writeq(t->qts, AUDIO + 0x20, 0x400);
    qtest_writeq(t->qts, AUDIO + 0x40, 0x400);
    codec_set(t, 25, 0xa0);
    if (fast) {
        codec_set(t, 28, 0x4c00);
        codec_set(t, 17, 54000);
        codec_set(t, 15, 0x100);
        step(t, 2000000);
    }
    codec_set(t, 26, fast ? 0x1d0 : 0x150);
    qtest_writeq(t->qts, AUDIO + 0x40, 0);
    qtest_writeq(t->qts, AUDIO + 0x50, blocks * 32);
    qtest_writeq(t->qts, AUDIO + 0x40, control);
    codec_set(t, 27, fast ? 0x8103 : 0x103);
}

/*
 * A playing DAC shows a guest only ring fetches: wake a few times per fetch,
 * raise the interrupt on the same nanosecond; a mask wakes at all.
 */
static void lazy_playback_wakes(void)
{
    static const struct {
        unsigned blocks;
        uint64_t control;
        uint64_t mask;
        uint64_t capture;
        bool fast;
    } cases[] = {
        { 33, 0x220, 0, 0, false }, { 34, 0x220, 0, 0, false },
        { 36, 0x220, 0, 0, false }, { 3, 0x280, 0, 0, false },
        { 33, 0x220, 1, 0, false }, { 33, 0x220, 0, 0x200, false },
        { 33, 0x220, 0, 0, true }, { 3, 0x280, 0, 0, true },
    };

    for (unsigned n = 0; n < ARRAY_SIZE(cases); n++) {
        AudioFixture lazy = fixture_start("");
        AudioFixture ticked = fixture_start("-global sgi-mace-audio-test."
                                             "x-codec-lazy=off");
        uint64_t wakes[2];
        bool raised = false;

        for (unsigned i = 0; i < 2; i++) {
            AudioFixture *t = i ? &ticked : &lazy;

            qtest_writeq(t->qts, FIXTURE + 0x198, 0xff);
            playback_start(t, cases[n].blocks, cases[n].control, cases[n].fast);
            qtest_writeq(t->qts, AUDIO + 0x10, cases[n].mask);
            qtest_writeq(t->qts, AUDIO + 0x20, cases[n].capture);
            wakes[i] = observe(t, 0x3c0);
        }
        same_state(&lazy, &ticked, n, 0, "playback start");
        for (unsigned i = 0; i < 500; i++) {
            step(&lazy, 1000);
            step(&ticked, 1000);
            g_assert_cmpint(qtest_get_irq(lazy.qts, 0), ==,
                            qtest_get_irq(ticked.qts, 0));
            raised |= qtest_get_irq(ticked.qts, 0);
        }
        same_state(&lazy, &ticked, n, 1, "playback");
        g_assert_true(raised);
        wakes[0] = observe(&lazy, 0x3c0) - wakes[0];
        wakes[1] = observe(&ticked, 0x3c0) - wakes[1];
        if (cases[n].mask) {
            g_assert_cmpuint(wakes[0], ==, wakes[1]);
        } else {
            g_assert_cmpuint(wakes[0] * 3, <, wakes[1]);
        }
        fixture_stop(&lazy);
        fixture_stop(&ticked);
    }
}

/* Capture blocks reach RAM on the ticked nanosecond, on far fewer wakes. */
static void lazy_capture_wakes(void)
{
    for (unsigned n = 0; n < 2; n++) {
        AudioFixture lazy = fixture_start("");
        AudioFixture ticked = fixture_start("-global sgi-mace-audio-test."
                                             "x-codec-lazy=off");
        uint8_t ring[2][0x1000];
        uint64_t wakes[2];

        for (unsigned i = 0; i < 2; i++) {
            AudioFixture *t = i ? &ticked : &lazy;

            codec_power(t);
            if (n) {
                codec_set(t, 28, 0x4c00);
                codec_set(t, 17, 44100);
                codec_set(t, 15, 0x0505);
                step(t, 2000000);
            }
            codec_set(t, 26, 0x55);
            codec_set(t, 27, 3);
            qtest_writeq(t->qts, FIXTURE, 1234);
            qtest_writeq(t->qts, FIXTURE + 8, -2345);
            qtest_writeq(t->qts, AUDIO + 0x20, 0);
            qtest_writeq(t->qts, AUDIO + 0x20, 0x200 | (5 << 5));
            wakes[i] = observe(t, 0x3c0);
        }
        for (unsigned step_no = 0; step_no < 2000; step_no++) {
            step(&lazy, 1000);
            step(&ticked, 1000);
            g_assert_cmpint(pread(lazy.fd, ring[0], 0x1000, 0), ==, 0x1000);
            g_assert_cmpint(pread(ticked.fd, ring[1], 0x1000, 0), ==, 0x1000);
            g_assert_cmpmem(ring[0], 0x1000, ring[1], 0x1000);
            g_assert_cmpint(qtest_get_irq(lazy.qts, 0), ==,
                            qtest_get_irq(ticked.qts, 0));
        }
        wakes[0] = observe(&lazy, 0x3c0) - wakes[0];
        wakes[1] = observe(&ticked, 0x3c0) - wakes[1];
        same_state(&lazy, &ticked, n, 0, "capture");
        g_assert_cmphex(qtest_readq(lazy.qts, AUDIO + 0x30), >, 0x200);
        g_test_message("wakes lazy %" PRIu64 " ticked %" PRIu64,
                       wakes[0], wakes[1]);
        g_assert_cmpuint(wakes[0] * 3, <, wakes[1]);
        fixture_stop(&lazy);
        fixture_stop(&ticked);
    }
}

/* A span ending before, at or after a power deadline matches replay. */
static void lazy_crosses_deadlines(void)
{
    static const int64_t past[] = { -1, 0, 1, 700000 };

    for (unsigned n = 0; n < ARRAY_SIZE(past); n++) {
        AudioFixture lazy = fixture_start("");
        AudioFixture ticked = fixture_start("-global sgi-mace-audio-test."
                                             "x-codec-lazy=off");

        lazy_setup(&lazy, &ticked);
        for (unsigned up = 0; up < 2; up++) {
            int64_t wait;

            codec_set(&lazy, 28, up ? 0x4400 : 0xc400);
            codec_set(&ticked, 28, up ? 0x4400 : 0xc400);
            wait = observe(&lazy, 0x3b8) - observe(&lazy, 0x180);
            g_assert_cmpint(observe(&lazy, 0x3b8), !=, INT64_MAX);
            step(&lazy, wait + past[n]);
            step(&ticked, wait + past[n]);
            same_state(&lazy, &ticked, n, up, "deadline");
            step(&lazy, 50000000);
            step(&ticked, 50000000);
            same_state(&lazy, &ticked, n, up, "after deadline");
        }
        same_stream(&lazy, &ticked);
        fixture_stop(&lazy);
        fixture_stop(&ticked);
    }
}

/* Laps with constant host input skip, and record what replay records. */
static void lazy_host_stream(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out_a = g_build_filename(dir, "lazy.wav", NULL);
    g_autofree char *out_b = g_build_filename(dir, "ticked.wav", NULL);
    g_autofree char *args_a = g_strdup_printf(
        "-audiodev wav,id=host,path=%s,input-path=%s,input-loop=on "
        "-global sgi-mace-audio-test.audiodev=host", out_a, in);
    g_autofree char *args_b = g_strdup_printf(
        "-audiodev wav,id=host,path=%s,input-path=%s,input-loop=on "
        "-global sgi-mace-audio-test.audiodev=host "
        "-global sgi-mace-audio-test.x-codec-lazy=off", out_b, in);
    static const uint64_t gaps[] = { 5000000, 60000000, 200000000, 1000000000 };
    AudioFixture lazy, ticked;
    g_autofree gchar *wav_a = NULL;
    g_autofree gchar *wav_b = NULL;
    gsize len_a, len_b;

    write_wav_input(in, 4800, false);
    lazy = fixture_start(args_a);
    ticked = fixture_start(args_b);
    codec_power(&lazy);
    codec_power(&ticked);
    for (unsigned i = 0; i < 2; i++) {
        codec_set(i ? &ticked : &lazy, 26, 0x555);
        codec_set(i ? &ticked : &lazy, 27, 0x93);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(gaps); i++) {
        step(&lazy, gaps[i]);
        step(&ticked, gaps[i]);
        same_state(&lazy, &ticked, 0, i, "host stream");
    }
    g_assert_cmpint(node(&lazy, 0x138), ==, 1000);
    g_assert_cmpuint(observe(&lazy, 0x3a8), >, 0);
    fixture_stop(&lazy);
    fixture_stop(&ticked);
    g_assert_true(g_file_get_contents(out_a, &wav_a, &len_a, NULL));
    g_assert_true(g_file_get_contents(out_b, &wav_b, &len_b, NULL));
    g_assert_cmpmem(wav_a, len_a, wav_b, len_b);
    unlink(in);
    unlink(out_a);
    unlink(out_b);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * A monitored constant input makes idle output non-zero. Skipped and replayed
 * codecs must record the same bytes across what follows the idle stretch.
 */
static void lazy_host_output(bool playback, bool input)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out_a = g_build_filename(dir, "lazy.wav", NULL);
    g_autofree char *out_b = g_build_filename(dir, "ticked.wav", NULL);
    g_autofree char *source = input ?
        g_strdup_printf(",input-path=%s,input-loop=on", in) : g_strdup("");
    g_autofree gchar *wav_a = NULL;
    g_autofree gchar *wav_b = NULL;
    const char *out[2] = { out_a, out_b };
    gsize len_a, len_b;
    AudioFixture t[2];

    write_wav_input(in, 4800, false);
    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *args = g_strdup_printf(
            "-audiodev wav,id=host,path=%s%s "
            "-global sgi-mace-audio-test.audiodev=host%s", out[i], source,
            i ? " -global sgi-mace-audio-test.x-codec-lazy=off" : "");

        t[i] = fixture_start(args);
    }
    lazy_setup(&t[0], &t[1]);
    for (unsigned i = 0; i < 2; i++) {
        codec_set(&t[i], 4, 0x0808);
        /* Ends away from any host callback or lap boundary. */
        step(&t[i], 303456789);
    }
    g_assert_cmpuint(observe(&t[0], 0x3a8), >, 0);
    for (unsigned i = 0; i < 2; i++) {
        if (playback) {
            for (unsigned frame = 0; frame < 384; frame++) {
                memory_pair(&t[i], 0x1000 + frame * 8, (frame * 64) << 8,
                            -(frame * 64) << 8);
            }
            qtest_writeq(t[i].qts, AUDIO + 0x40, 0);
            qtest_writeq(t[i].qts, AUDIO + 0x50, 96 * 32);
            qtest_writeq(t[i].qts, AUDIO + 0x40, 0x200);
        } else {
            qtest_writeq(t[i].qts, AUDIO + 8, 4 << 17);
        }
        step(&t[i], 54321098);
    }
    same_state(&t[0], &t[1], 0, 0, playback ? "playback" : "gain write");
    if (playback) {
        g_assert_cmphex(qtest_readq(t[0].qts, AUDIO + 0x48), ==, 96 * 32);
    }
    for (unsigned i = 0; i < 2; i++) {
        fixture_stop(&t[i]);
    }
    g_assert_true(g_file_get_contents(out_a, &wav_a, &len_a, NULL));
    g_assert_true(g_file_get_contents(out_b, &wav_b, &len_b, NULL));
    g_assert_cmpmem(wav_a, len_a, wav_b, len_b);
    unlink(out_a);
    unlink(out_b);
    unlink(in);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A skip that overran would leave idle frames where the ring's belong. */
static void lazy_host_playback(void)
{
    lazy_host_output(true, true);
}

/* With no input callback, only the output callback fills the ring in time. */
static void lazy_host_playback_only(void)
{
    lazy_host_output(true, false);
}

/* A skip that overran the write would change the recorded level late. */
static void lazy_host_write(void)
{
    lazy_host_output(false, true);
}

/*
 * Monitored input pulses for five frames, less than a lap, then steps: a skip
 * may consume only queued frames that hold the current level.
 */
static void lazy_host_input_steps(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out_a = g_build_filename(dir, "lazy.wav", NULL);
    g_autofree char *out_b = g_build_filename(dir, "ticked.wav", NULL);
    g_autofree gchar *source = NULL;
    g_autofree gchar *wav_a = NULL;
    g_autofree gchar *wav_b = NULL;
    const char *out[2] = { out_a, out_b };
    gsize len, len_a, len_b;
    AudioFixture t[2];

    /* Powering the codec up takes about the first 475 ms of the source. */
    write_wav_input(in, 48000, false);
    g_assert_true(g_file_get_contents(in, &source, &len, NULL));
    for (unsigned frame = 33600; frame < 48000; frame++) {
        if (frame < 33605 || frame >= 38400) {
            stw_le_p(source + 44 + frame * 4, 3000);
            stw_le_p(source + 46 + frame * 4, (uint16_t)-4000);
        }
    }
    g_assert_true(g_file_set_contents(in, source, len, NULL));
    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *args = g_strdup_printf(
            "-audiodev wav,id=host,path=%s,input-path=%s "
            "-global sgi-mace-audio-test.audiodev=host%s", out[i], in,
            i ? " -global sgi-mace-audio-test.x-codec-lazy=off" : "");

        t[i] = fixture_start(args);
    }
    lazy_setup(&t[0], &t[1]);
    for (unsigned i = 0; i < 2; i++) {
        codec_set(&t[i], 4, 0x0808);
        step(&t[i], 450000000);
    }
    g_assert_cmpint(node(&t[0], 0x138), ==, 3000);
    g_assert_cmpuint(observe(&t[0], 0x3a8), >, 0);
    same_state(&t[0], &t[1], 0, 0, "input steps");
    for (unsigned i = 0; i < 2; i++) {
        fixture_stop(&t[i]);
    }
    g_assert_true(g_file_get_contents(out_a, &wav_a, &len_a, NULL));
    g_assert_true(g_file_get_contents(out_b, &wav_b, &len_b, NULL));
    g_assert_cmpmem(wav_a, len_a, wav_b, len_b);
    unlink(out_a);
    unlink(out_b);
    unlink(in);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * A 44.1 kHz generator that nothing selects must not stretch the lap past what
 * callbacks span, and must still be where replay has it when selected.
 */
static void lazy_host_unused_clock(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *out_a = g_build_filename(dir, "lazy.wav", NULL);
    g_autofree char *out_b = g_build_filename(dir, "ticked.wav", NULL);
    g_autofree gchar *wav_a = NULL;
    g_autofree gchar *wav_b = NULL;
    const char *out[2] = { out_a, out_b };
    gsize len_a, len_b;
    uint64_t skipped;
    AudioFixture t[2];

    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *args = g_strdup_printf(
            "-audiodev wav,id=host,path=%s "
            "-global sgi-mace-audio-test.audiodev=host%s", out[i],
            i ? " -global sgi-mace-audio-test.x-codec-lazy=off" : "");

        t[i] = fixture_start(args);
    }
    lazy_setup(&t[0], &t[1]);
    for (unsigned i = 0; i < 2; i++) {
        codec_set(&t[i], 28, 0x4c00);
        codec_set(&t[i], 17, 44100);
        step(&t[i], 50000000);
    }
    skipped = observe(&t[0], 0x3a8);
    for (unsigned i = 0; i < 2; i++) {
        step(&t[i], 200000000);
    }
    g_assert_cmpuint(observe(&t[0], 0x3a8), >, skipped);
    same_state(&t[0], &t[1], 0, 0, "unused generator");
    for (unsigned i = 0; i < 2; i++) {
        codec_set(&t[i], 15, 0x100);
        step(&t[i], 50000000);
    }
    same_state(&t[0], &t[1], 0, 1, "generator selected");
    same_stream(&t[0], &t[1]);
    for (unsigned i = 0; i < 2; i++) {
        fixture_stop(&t[i]);
    }
    g_assert_true(g_file_get_contents(out_a, &wav_a, &len_a, NULL));
    g_assert_true(g_file_get_contents(out_b, &wav_b, &len_b, NULL));
    g_assert_cmpmem(wav_a, len_a, wav_b, len_b);
    unlink(out_a);
    unlink(out_b);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* Input that changes every frame leaves no lap to skip. */
static void lazy_changing_input(void)
{
    g_autofree char *dir = g_dir_make_tmp("mace-audio-wav-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *args = g_strdup_printf(
        "-audiodev wav,id=host,path=%s,input-path=%s,input-loop=on "
        "-global sgi-mace-audio-test.audiodev=host", out, in);
    uint64_t skipped;
    AudioFixture t;

    write_wav_input(in, 4800, true);
    t = fixture_start(args);
    codec_power(&t);
    codec_set(&t, 26, 0x555);
    codec_set(&t, 27, 0x93);
    step(&t, 50000000);
    skipped = observe(&t, 0x3a8);
    step(&t, 200000000);
    g_assert_cmpuint(observe(&t, 0x3a8), ==, skipped);
    fixture_stop(&t);
    unlink(in);
    unlink(out);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void lazy_matches_ticked(void)
{
    const char *steps = getenv("MACE_AUDIO_DIFF_STEPS");

    for (unsigned seed = 1; seed <= 8; seed++) {
        lazy_run(seed, steps ? atoi(steps) : 150);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/mace-audio/mace-connection", mace_connection);
    qtest_add_func("/mace-audio/backend-progress", backend_progress);
    qtest_add_func("/mace-audio/crime-dma-holes", crime_dma_holes);
    qtest_add_func("/mace-audio/host-queue-backlog", host_queue_backlog);
    qtest_add_func("/mace-audio/capture-partial-ram", capture_partial_ram);
    qtest_add_func("/mace-audio/controller-registers", controller_registers);
    qtest_add_func("/mace-audio/idle-events-deferred", idle_events_deferred);
    qtest_add_func("/mace-audio/idle-matches-timed", idle_matches_timed);
    qtest_add_func("/mace-audio/lazy-matches-ticked", lazy_matches_ticked);
    qtest_add_func("/mace-audio/lazy-transients", lazy_transients);
    qtest_add_func("/mace-audio/lazy-skips-idle-laps", lazy_skips_idle_laps);
    qtest_add_func("/mace-audio/lazy-playback-wakes", lazy_playback_wakes);
    qtest_add_func("/mace-audio/lazy-capture-wakes", lazy_capture_wakes);
    qtest_add_func("/mace-audio/backend-idle-wakes", backend_idle_wakes);
    qtest_add_func("/mace-audio/stuck-playback-wakes", stuck_playback_wakes);
    qtest_add_func("/mace-audio/migration-gains-backend",
                   migration_gains_backend);
    qtest_add_func("/mace-audio/lazy-crosses-deadlines",
                   lazy_crosses_deadlines);
    qtest_add_func("/mace-audio/lazy-host-stream", lazy_host_stream);
    qtest_add_func("/mace-audio/lazy-host-playback", lazy_host_playback);
    qtest_add_func("/mace-audio/lazy-host-write", lazy_host_write);
    qtest_add_func("/mace-audio/lazy-host-playback-only",
                   lazy_host_playback_only);
    qtest_add_func("/mace-audio/lazy-host-input-steps", lazy_host_input_steps);
    qtest_add_func("/mace-audio/lazy-changing-input", lazy_changing_input);
    qtest_add_func("/mace-audio/lazy-host-unused-clock",
                   lazy_host_unused_clock);
    qtest_add_func("/mace-audio/lazy-after-load", lazy_after_load);
    qtest_add_func("/mace-audio/codec-registers", codec_registers);
    qtest_add_func("/mace-audio/power-timing", power_timing);
    qtest_add_func("/mace-audio/response-pipeline", response_pipeline);
    qtest_add_func("/mace-audio/thresholds", thresholds);
    qtest_add_func("/mace-audio/rates-and-domains", rates_and_domains);
    qtest_add_func("/mace-audio/serial-start-status", serial_start_and_status);
    qtest_add_func("/mace-audio/dma-formats", dma_formats);
    qtest_add_func("/mace-audio/power-on-presence", power_on_presence);
    qtest_add_func("/mace-audio/init-write-window", init_write_window);
    qtest_add_func("/mace-audio/ring-low-offsets", ring_low_offsets);
    qtest_add_func("/mace-audio/g711-encoding", g711_encoding);
    qtest_add_func("/mace-audio/capture-nodes", capture_nodes);
    qtest_add_func("/mace-audio/analog-routing", analog_routing);
    qtest_add_func("/mace-audio/host-input-on-jacks", host_input_on_jacks);
    qtest_add_func("/mace-audio/host-input-every-frame",
                    host_input_every_frame);
    qtest_add_func("/mace-audio/host-input-eof-is-silence",
                    host_input_eof_is_silence);
    qtest_add_func("/mace-audio/host-input-prime-and-refill",
                    host_input_prime_and_refill);
    qtest_add_func("/mace-audio/host-input-queue-full", host_input_queue_full);
    qtest_add_func("/mace-audio/host-input-underrun-and-reprime",
                    host_input_underrun_and_reprime);
    qtest_add_func("/mace-audio/host-output-both-dacs",
                    host_output_both_dacs);
    qtest_add_func("/mace-audio/host-output-speaker-mutes",
                    host_output_speaker_mutes);
    qtest_add_func("/mace-audio/host-output-dac2-idle",
                    host_output_dac2_idle);
    qtest_add_func("/mace-audio/host-output-dac2-muted",
                    host_output_dac2_muted);
    qtest_add_func("/mace-audio/host-output-dac-rates",
                    host_output_dac_rates);
    qtest_add_func("/mace-audio/host-output-dac-mix", host_output_dac_mix);
    qtest_add_func("/mace-audio/sync-clock-logs", sync_clock_logs);
    qtest_add_func("/mace-audio/migration-capture-due",
                    migration_capture_due);
    qtest_add_func("/mace-audio/o2-none-voices", o2_none_voices);
    qtest_add_func("/mace-audio/irix-line-in-record", irix_line_in_record);
    qtest_add_func("/mace-audio/o2-host-record", o2_host_record);
    qtest_add_func("/mace-audio/dac-graph-gains", dac_graph_and_gains);
    qtest_add_func("/mace-audio/dac-gain-codes", dac_gain_codes);
    qtest_add_func("/mace-audio/adc-gain-codes", adc_gain_codes);
    if (g_test_perf()) {
        qtest_add_func("/mace-audio/codec-perf", codec_perf);
    }
    qtest_add_func("/mace-audio/digital-mix-constraints",
                    digital_mix_constraints);
    qtest_add_func("/mace-audio/dma-faults-wrap", dma_faults_and_wrap);
    qtest_add_func("/mace-audio/timestamps", timestamps);
    qtest_add_func("/mace-audio/phase-latches", phase_latches);
    qtest_add_func("/mace-audio/dma-raw-mono", dma_raw_and_mono);
    qtest_add_func("/mace-audio/fifo-requests", fifo_requests);
    qtest_add_func("/mace-audio/partial-capture", partial_capture);
    qtest_add_func("/mace-audio/dma-full-ring", dma_full_ring);
    qtest_add_func("/mace-audio/capture-full-ring", capture_full_ring);
    qtest_add_func("/mace-audio/capture-staged-resume", capture_staged_resume);
    qtest_add_func("/mace-audio/digital-attenuation", digital_attenuation);
    qtest_add_func("/mace-audio/actual-phase", actual_phase);
    qtest_add_func("/mace-audio/bit-conv-frequencies",
                    bit_conversion_frequencies);
    qtest_add_func("/mace-audio/phase-crossings", phase_crossings);
    qtest_add_func("/mace-audio/dac-mix-branches", dac_mix_branches);
    qtest_add_func("/mace-audio/underrun-mix", underrun_mix);
    qtest_add_func("/mace-audio/clock-continuity-reentry",
                    clock_continuity_and_reentry);
    qtest_add_data_func("/mace-audio/migration-active", NULL, migration_active);
    qtest_add_data_func("/mace-audio/migration-backend",
                         GUINT_TO_POINTER(1), migration_active);
    qtest_add_func("/mace-audio/migration-host-input", migration_host_input);
    qtest_add_func("/mace-audio/migration-drops-input", migration_drops_input);
    qtest_add_func("/mace-audio/migration-calibration", migration_calibration);
    return g_test_run();
}
