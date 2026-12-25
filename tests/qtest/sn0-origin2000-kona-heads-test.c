/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for the scan-out heads: one per channel of the display
 * board.
 */

#include "sn0-origin2000-kona-video.h"

#define REQ_DISABLE_CHANNEL 0x18
#define REQ_SETUP_FRAME_BUFFER 0x08

/*
 * Channel 1 is a head of its own: 640x480 at 50 Hz beside channel 0's
 * 1280x1024 at 60 Hz.
 */
static void test_channels_are_heads(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2", ""));

    load_format(s, 0, 1280, 1024, 60, 1);
    load_format(s, 1, 640, 480, 50, 1);
    resize(s, 1, 16, 499, 640, 480);
    assert_head(s, 0, 1280, 1024);
    assert_head(s, 1, 640, 480);
    qtest_irq_intercept_out_named(s, KONA_QOM_PATH, "sgi-vsync-1");
    qtest_clock_step(s, 100 * 1000 * 1000);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 5);
    qtest_quit(s);
}

/* Head 0 retraces per frame for a field-sequential format, per field if not. */
static void test_head_0_retrace_rate(void)
{
    static const struct {
        uint32_t lines;     /* total lines, in two fields */
        const char *pin;
        unsigned raised;    /* in 200 ms at 30 frames a second */
    } cases[] = {
        { 2130, "sgi-vsync", 6 }, { 2130, "sgi-vsync-1", 12 },
        { 525, "sgi-vsync", 12 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        QTestState *s = qtest_init(PIPE_ARGS("dg5-2", ""));
        uint32_t format[383] = { 0, 1 };

        format[19] = 30 << 16;
        format[20] = 2;
        format[21] = cases[i].lines;
        format[22] = 1344;
        format[23] = 1024;
        format[24] = 1280;
        /* Start lines: NTSC's are 1 and 0, field-sequential's both 0. */
        format[319] = cases[i].lines == 525;
        video_send(s, REQ_LOAD_FORMAT, format, ARRAY_SIZE(format));
        format[0] = 1;
        video_send(s, REQ_LOAD_FORMAT, format, ARRAY_SIZE(format));
        /* The worker applies the loads after they return; settle it first. */
        kona_fence_at(s, KONA_QOM_PATH);
        qtest_irq_intercept_out_named(s, KONA_QOM_PATH, cases[i].pin);
        qtest_clock_step(s, 200 * 1000 * 1000);
        g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, cases[i].raised);
        qtest_quit(s);
    }
}

/*
 * One head for each channel (2 on a DG5-2, 8 on a DG5-8), made at realize; a
 * stopped one is blank.
 */
static void test_head_follows_channel(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2", ""));

    g_assert_cmpuint(head_count(s), ==, 2);
    assert_head(s, 0, 1280, 1024);
    assert_head(s, 1, 640, 480);
    load_format(s, 1, 800, 600, 50, 1);
    resize(s, 1, 0, 599, 800, 600);
    assert_head(s, 1, 800, 600);
    video_send(s, REQ_DISABLE_CHANNEL, (uint32_t[]){ 1 }, 1);
    qtest_clock_step(s, 10 * 1000 * 1000);
    assert_head(s, 1, 640, 480);
    assert_head(s, 0, 1280, 1024);
    qtest_quit(s);

    s = qtest_init(PIPE_ARGS("dg5-8", ""));
    g_assert_cmpuint(head_count(s), ==, 8);
    qtest_quit(s);
}

/*
 * A store of 1920x1200 takes that managed area from the frame-buffer
 * set-up, and the heads follow the larger size: channel 0 shows it all, and
 * channel 1 can take a window of the whole area.
 */
static void test_head_follows_larger_area(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2", ",\"rm-count\":2,"
                                         "\"managed-width\":1920,"
                                         "\"managed-height\":1200"));

    assert_head(s, 0, 1280, 1024);
    video_send(s, REQ_SETUP_FRAME_BUFFER, (uint32_t[]){ 1920, 1200,
                                                         UINT32_MAX }, 3);
    assert_head(s, 0, 1920, 1200);
    load_format(s, 1, 1920, 1200, 60, 1);
    resize(s, 1, 0, 1199, 1920, 1200);
    assert_head(s, 1, 1920, 1200);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn0/origin2000/kona-heads/channels-are-heads",
                   test_channels_are_heads);
    qtest_add_func("sn0/origin2000/kona-heads/head-0-retrace-rate",
                   test_head_0_retrace_rate);
    qtest_add_func("sn0/origin2000/kona-heads/head-follows-channel",
                   test_head_follows_channel);
    qtest_add_func("sn0/origin2000/kona-heads/head-follows-larger-area",
                   test_head_follows_larger_area);
    return g_test_run();
}
