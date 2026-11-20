/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for the scan-out heads: one per channel of the display
 * board.
 */

#include "sn0-origin2000-kona-video.h"

#define REQ_DISABLE_CHANNEL 0x18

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

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn0/origin2000/kona-heads/channels-are-heads",
                   test_channels_are_heads);
    qtest_add_func("sn0/origin2000/kona-heads/head-follows-channel",
                   test_head_follows_channel);
    return g_test_run();
}
