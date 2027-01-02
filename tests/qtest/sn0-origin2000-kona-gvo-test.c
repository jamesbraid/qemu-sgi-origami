/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for the DG5-2's GVO option board: what the X server sends
 * it and its video out.
 */

#include "sn0-origin2000-kona-video.h"
#include "sgi-kona-fence.h"
#include "qemu/bswap.h"
#include "qobject/qjson.h"
#include "sgi-migrate.h"
#include "sgi-wait.h"
#include "display-shm-viewer.h"

#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)
#define REG_TEXTPORT        KONA_REG(0xc10000)
#define RETURN_PAGE         UINT64_C(0x320000)

/* More display request numbers. */
#define REQ_WRITE_BUS_WORD  0x01
#define REQ_READ_BUS_WORD   0x02
#define REQ_BOARD_CONFIG    0x12
#define REQ_VIDEO_INIT      0x53
#define REQ_LOAD_LOGIC      0x52

#define GVO_ID              0xc6
#define OPTION_MASK_GVO     0x10

#define GVO_QOM_PATH  KONA_QOM_PATH "/gvo"
#define SINK_QOM_PATH "/machine/peripheral/rec"

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

static void guest_fill(QTestState *s, uint64_t addr, uint8_t byte, size_t len)
{
    g_autofree uint8_t *bytes = g_malloc(len);

    kona_fence(s);
    memset(bytes, byte, len);
    qtest_memwrite(s, addr, bytes, len);
}

/* The X server context's 0x1f2 for a host physical return page. */
static void register_return_page(QTestState *s, uint64_t page)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1f2);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, 0x10000000 | (uint32_t)(page >> 12));
    qtest_writel(s, REG_COMMAND, 0x9000 | (uint32_t)(page & 0xfff));
    qtest_writel(s, REG_COMMAND, 0x4000);
    qtest_writel(s, REG_KICK, 0);
}

/* The reply page after a request: the reply's id, then its first word. */
static void reply_prepare(QTestState *s)
{
    static const uint8_t zero[4];

    guest_fill(s, RETURN_PAGE, 0x5a, 0x80);
    qtest_memwrite(s, RETURN_PAGE, zero, sizeof(zero));
}

static uint32_t reply_id(QTestState *s)
{
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    return guest_word(s, RETURN_PAGE + 8);
}

static uint32_t reply_word(QTestState *s, unsigned i)
{
    return guest_word(s, RETURN_PAGE + 12 + 4 * i);
}

/* Display-bus word addr, as the diagnostic's read request answers it. */
static uint32_t bus_read(QTestState *s, uint32_t addr)
{
    reply_prepare(s);
    video_send(s, REQ_READ_BUS_WORD, &addr, 1);
    g_assert_cmpuint(reply_id(s), ==, 1);
    return reply_word(s, 0);
}

static void bus_write(QTestState *s, uint32_t addr, uint32_t value)
{
    video_send(s, REQ_WRITE_BUS_WORD, (uint32_t[]){ addr, value }, 2);
}

/*
 * A box of red level red over the managed area; its fill rule leaves the
 * left column and top line black.
 */
static void draw_box(QTestState *s, uint32_t red)
{
    const struct {
        uint32_t selector;
        uint32_t args[4];
        unsigned argc;
    } steps[] = {
        { 0x3, { 6, red << 2, 0, 0 }, 4 },
        { 0x2, { 6 }, 1 },
        { 0x5, { 0, 0, 1279, 1022 }, 4 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(steps); i++) {
        qtest_writel(s, REG_TEXTPORT, 1);
        qtest_writel(s, REG_TEXTPORT, steps[i].selector);
        for (unsigned a = 0; a < steps[i].argc; a++) {
            qtest_writel(s, REG_TEXTPORT, steps[i].args[a]);
        }
    }
}

/* The GVO's channel is a head after the display board's two. */
static void test_head_count(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));

    g_assert_cmpuint(head_count(s), ==, 3);
    qtest_quit(s);
}

/*
 * Option mask 0x10 with the GVO, none without; request 83's probe reads id +
 * 0x3e8 back.
 */
static void test_probe(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));

    register_return_page(s, RETURN_PAGE);
    reply_prepare(s);
    video_send(s, REQ_BOARD_CONFIG, (uint32_t[]){ 0 }, 1);
    g_assert_cmpuint(reply_id(s), ==, 6);
    g_assert_cmphex(reply_word(s, 1), ==, 3);
    g_assert_cmphex(reply_word(s, 3), ==, OPTION_MASK_GVO);

    g_assert_cmphex(bus_read(s, 0xc831), ==, 0);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(bus_read(s, 0xc831), ==, GVO_ID + 0x3e8);
    g_assert_cmphex(bus_read(s, 0xc931), ==, GVO_ID + 1 + 0x3e8);
    g_assert_cmphex(bus_read(s, 0xc000), ==, 0);

    /* A system reset forgets the probe and the registers. */
    qtest_system_reset(s);
    register_return_page(s, RETURN_PAGE);
    g_assert_cmphex(bus_read(s, 0xc831), ==, 0);
    qtest_quit(s);

    s = qtest_init(PIPE_ARGS("dg5-2", ""));
    register_return_page(s, RETURN_PAGE);
    reply_prepare(s);
    video_send(s, REQ_BOARD_CONFIG, (uint32_t[]){ 0 }, 1);
    g_assert_cmpuint(reply_id(s), ==, 6);
    g_assert_cmphex(reply_word(s, 3), ==, 0);
    qtest_quit(s);
}

/*
 * Logic download: 0x8900 clear, bytes to 0x8a02 (bit 7 set once taken),
 * reply 27 status 1.
 */
static void test_logic_download(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));
    QDict *r;

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    reply_prepare(s);
    video_send(s, REQ_LOAD_LOGIC, (uint32_t[]){ 0, UINT32_MAX, 0, 0, 0, 0 }, 6);
    g_assert_cmpuint(reply_id(s), ==, 27);
    g_assert_cmpuint(reply_word(s, 0), ==, 1);
    g_assert_cmphex(bus_read(s, 0x8900), ==, 1);
    g_assert_cmphex(bus_read(s, 0x8a02) & 0x80, ==, 0);

    reply_prepare(s);
    video_send(s, REQ_LOAD_LOGIC,
               (uint32_t[]){ 0, 5, 0x01020304, 0x05000000, 0, 0 }, 6);
    g_assert_cmpuint(reply_id(s), ==, 27);
    g_assert_cmpuint(reply_word(s, 0), ==, 1);
    g_assert_cmphex(bus_read(s, 0x8a02) & 0x80, ==, 0x80);
    r = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                  "{'path': %s, 'property': 'logic-bytes'}}", GVO_QOM_PATH);
    g_assert_cmpint(qdict_get_int(r, "return"), ==, 5);
    qobject_unref(r);
    r = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                  "{'path': %s, 'property': 'logic-sum'}}", GVO_QOM_PATH);
    g_assert_cmpint(qdict_get_int(r, "return"), ==, 15);
    qobject_unref(r);

    /* A request of more than 16 bytes is refused with status 0. */
    reply_prepare(s);
    video_send(s, REQ_LOAD_LOGIC, (uint32_t[]){ 0, 17, 0, 0, 0, 0 }, 6);
    g_assert_cmpuint(reply_id(s), ==, 27);
    g_assert_cmpuint(reply_word(s, 0), ==, 0);
    qtest_quit(s);
}

/*
 * Registers hold what is written; 0xcf00 is read-only; 0xe8xx writes both
 * chips.
 */
static void test_registers(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    bus_write(s, 0xc006, 0x484);
    g_assert_cmphex(bus_read(s, 0xc006), ==, 0x484);
    bus_write(s, 0xc216, 0x7);
    g_assert_cmphex(bus_read(s, 0xc216), ==, 0x7);
    bus_write(s, 0xf3ff, 0x2aaaaaaa);
    g_assert_cmphex(bus_read(s, 0xf3ff), ==, 0x2aaaaaaa);
    /* Both video output chips take a write to the alias. */
    bus_write(s, 0xe832, 0x12345678);
    g_assert_cmphex(bus_read(s, 0xc832), ==, 0x12345678);
    g_assert_cmphex(bus_read(s, 0xc932), ==, 0x12345678);
    g_assert_cmphex(bus_read(s, 0xcf00), ==, 0x0c);
    bus_write(s, 0xcf00, 0xff);
    g_assert_cmphex(bus_read(s, 0xcf00), ==, 0x0c);
    /* A word no device answers reads back what was written. */
    bus_write(s, 0xc2ff, 0x55);
    g_assert_cmphex(bus_read(s, 0xc2ff), ==, 0x55);
    qtest_quit(s);
}

/*
 * The GVO format takes the channel after the display's; its head is the
 * 720x486 window.
 */
static void test_gvo_channel_and_head(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    load_format(s, 0, 1280, 1024, 60, 1);
    load_format(s, GVO_ID, 720, 486, 30, 2);
    resize(s, GVO_ID, 0, 1023, 720, 486);
    assert_head(s, 0, 1280, 1024);
    assert_head(s, 1, 720, 486);
    /* Channel 1 does not run, so the third head is idle. */
    assert_head(s, 2, 640, 480);
    qtest_quit(s);
}

/*
 * Without a probe the board has no channel: the format loaded for its id
 * names nothing, and channel 0 keeps what it had.
 */
static void test_no_channel_without_probe(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));

    load_format(s, 0, 1280, 1024, 60, 1);
    load_format(s, GVO_ID, 720, 486, 30, 2);
    resize(s, GVO_ID, 0, 1023, 720, 486);
    assert_head(s, 0, 1280, 1024);
    assert_head(s, 1, 640, 480);
    assert_head(s, 2, 640, 480);
    qtest_quit(s);
}

static uint16_t sample(const uint8_t *p)
{
    return lduw_le_p(p);
}

static int64_t qom_int(QTestState *s, const char *path, const char *prop)
{
    QDict *r = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                         "{'path': %s, 'property': %s}}", path, prop);
    int64_t v = qdict_get_int(r, "return");

    qobject_unref(r);
    return v;
}

/*
 * The sink gets 10-bit 4:2:2 at 30 Hz. The GVO head carries ten bits and
 * its red is 0x3fc (0xff, low two bits zero), so red is BT.601 Y 325, Cb
 * 361, Cr 959; black is 64, 512, 512.
 */
static void test_video_out(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "gvo.y4m", NULL);
    g_autofree char *args = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s " PIPE_ARGS(
            "dg5-2-gvo", ",\"video-sink\":\"rec\""), path);
    QTestState *s = qtest_init(args);
    g_autofree char *data = NULL;
    const char *frame;
    gsize len;
    size_t body, frame_bytes;
    int64_t sent, written;

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    load_format(s, 0, 1280, 1024, 60, 1);
    load_format(s, GVO_ID, 720, 486, 30, 2);
    resize(s, GVO_ID, 0, 1023, 720, 486);
    draw_box(s, 0xff);
    /*
     * The worker runs the stores after they return; step before it is done
     * and the head has no timing yet or its picture is still black.
     */
    kona_fence_at(s, KONA_QOM_PATH);
    qtest_clock_step(s, 200 * 1000 * 1000);
    /* Frames go out as their composes land, then the writer is real time. */
    SgiWait w;

    sgi_wait_start(&w, "gvo frames >= 5");
    while (qom_int(s, GVO_QOM_PATH, "frames") < 5) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    sent = qom_int(s, GVO_QOM_PATH, "frames");
    sgi_wait_start(&w, "sink catch up to %" PRId64, sent);
    while (qom_int(s, SINK_QOM_PATH, "written") +
           qom_int(s, SINK_QOM_PATH, "dropped") < sent) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    written = qom_int(s, SINK_QOM_PATH, "written");
    qtest_quit(s);

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    frame = strstr(data, "FRAME\n");
    g_assert_nonnull(frame);
    g_assert_true(g_str_has_prefix(
        data, "YUV4MPEG2 W720 H486 F30:1 It A0:0 C422p10\n"));
    /* 30 frames a second for 200 ms. */
    g_assert_cmpint(sent, >=, 5);
    g_assert_cmpint(sent, <=, 6);
    g_assert_cmpint(written, >=, 1);
    body = 720 * 486 * 2 * 2;
    frame_bytes = 6 + body;
    g_assert_cmpuint((len - (frame - data)) / frame_bytes, >=, written);
    frame += 6;
    /* The planes are Y, Cb, Cr, each sample 16 bits; line 1 is red from x 1. */
    g_assert_cmpuint(sample((const uint8_t *)frame), ==, 64);
    g_assert_cmpuint(sample((const uint8_t *)frame + 720 * 486 * 2), ==, 512);
    g_assert_cmpuint(sample((const uint8_t *)frame + (720 + 2) * 2), ==, 325);
    g_assert_cmpuint(sample((const uint8_t *)frame + (720 + 719) * 2), ==, 325);
    g_assert_cmpuint(sample((const uint8_t *)frame + 720 * 486 * 2 +
                            (360 + 1) * 2), ==, 361);
    g_assert_cmpuint(sample((const uint8_t *)frame + 720 * 486 * 2 +
                            360 * 486 * 2 + (360 + 1) * 2), ==, 959);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void set_delay(QTestState *s, unsigned ms)
{
    qtest_qmp_assert_success(s, "{'execute': 'qom-set', 'arguments': "
                             "{'path': %s, 'property': "
                             "'x-test-compose-delay-ms', 'value': %u}}",
                             KONA_QOM_PATH, ms);
}

static void wait_frames(QTestState *s, int64_t n)
{
    SgiWait w;

    sgi_wait_start(&w, "gvo frames >= %" PRId64, n);
    while (qom_int(s, GVO_QOM_PATH, "frames") < n) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

static void wait_sink(QTestState *s, int64_t n)
{
    SgiWait w;

    sgi_wait_start(&w, "sink frames >= %" PRId64, n);
    while (qom_int(s, SINK_QOM_PATH, "written") +
           qom_int(s, SINK_QOM_PATH, "dropped") < n) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

static QTestState *start_gvo_with(const char *path, const char *extra)
{
    g_autofree char *args = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s %s " PIPE_ARGS(
            "dg5-2-gvo", ",\"video-sink\":\"rec\""), path, extra);
    QTestState *s = qtest_init(args);

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    load_format(s, 0, 1280, 1024, 60, 1);
    load_format(s, GVO_ID, 720, 486, 30, 2);
    resize(s, GVO_ID, 0, 1023, 720, 486);
    draw_box(s, 0xff);
    qtest_clock_step(s, 100 * 1000 * 1000);
    return s;
}

/* Step a millisecond at a time to a GVO frame start. */
static void align_to_frame(QTestState *s)
{
    int64_t sent = qom_int(s, GVO_QOM_PATH, "frames");

    for (int i = 0; i < 40; i++) {
        qtest_clock_step(s, 1000 * 1000);
        for (int j = 0; j < 10; j++) {
            if (qom_int(s, GVO_QOM_PATH, "frames") > sent) {
                return;
            }
            g_usleep(1000);
        }
    }
    g_assert_not_reached();
}

/* Wait until a compose has read the store since `before` reads. */
static void wait_compose_read(QTestState *s, int64_t before)
{
    for (int i = 0; i < 3000 &&
         qom_int(s, KONA_QOM_PATH, "x-test-compose-reads") <= before; i++) {
        g_usleep(1000);
    }
    g_assert_cmpint(qom_int(s, KONA_QOM_PATH, "x-test-compose-reads"), >,
                    before);
}

/* The GVO head's red level at the box's centre, from a screendump. */
static unsigned gvo_head_red(QTestState *s, const char *dump)
{
    g_autofree char *data = NULL;
    size_t hdr = strlen("P6\n720 486\n255\n");
    gsize len;

    kona_fence_at(s, KONA_QOM_PATH);
    qtest_qmp_assert_success(s, "{'execute': 'screendump', 'arguments': "
                             "{'filename': %s, 'device': 'kona0', 'head': 1}}",
                             dump);
    g_assert_true(g_file_get_contents(dump, &data, &len, NULL));
    g_assert_cmpuint(len, ==, hdr + 720 * 486 * 3);
    g_unlink(dump);
    return (uint8_t)data[hdr + (243 * 720 + 360) * 3];
}

/*
 * The tap's compose, made slow, runs off the main loop: a clock step over
 * one frame returns while it is out, and the frame reaches the sink after.
 */
static void test_slow_compose_holds_no_retrace(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "gvo.y4m", NULL);
    QTestState *s = start_gvo_with(path, "");
    int64_t sent, t0;

    align_to_frame(s);
    sent = qom_int(s, GVO_QOM_PATH, "frames");
    set_delay(s, 100);
    draw_box(s, 0x80);
    t0 = g_get_monotonic_time();
    qtest_clock_step(s, 34 * 1000 * 1000);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 40000);
    wait_frames(s, sent + 1);
    g_assert_cmpint(qom_int(s, GVO_QOM_PATH, "frames"), ==, sent + 1);
    qtest_quit(s);
    g_unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * Rows drawn behind a slow viewer compose of the GVO head, with a tap frame
 * due behind it that starts as the compose lands, are composed again.
 */
static void test_draw_behind_compose_reaches_gvo_head(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "gvo.y4m", NULL);
    g_autofree char *dump = g_build_filename(dir, "head1.ppm", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *dshm = g_strdup_printf(
        "-device display-shm,path=%s,x-test=on", sock);
    QTestState *s = start_gvo_with(path, dshm);
    Viewer *v = v_open(sock, (VOpts) { .credit = 1, .test = true });
    int64_t reads, sent;

    align_to_frame(s);
    draw_box(s, 0x40);
    kona_fence_at(s, KONA_QOM_PATH);
    set_delay(s, 150);
    reads = qom_int(s, KONA_QOM_PATH, "x-test-compose-reads");
    v_request(v, 2, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    wait_compose_read(s, reads);
    draw_box(s, 0x80);
    kona_fence_at(s, KONA_QOM_PATH);
    sent = qom_int(s, GVO_QOM_PATH, "frames");
    /* A GVO frame start, and head 0 retraces that take the draw's marks. */
    qtest_clock_step(s, 34 * 1000 * 1000);
    wait_frames(s, sent + 1);
    set_delay(s, 0);
    g_assert_cmphex(gvo_head_red(s, dump), ==, 0x80);
    v_close(v);
    qtest_quit(s);
    g_unlink(path);
    g_unlink(sock);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * The GVO tap's 10-bit frame is composed off the main loop too: with the
 * wide compose made slow, no QMP round trip waits for it.
 */
static void test_wide_compose_holds_no_retrace(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "gvo.y4m", NULL);
    QTestState *s = start_gvo_with(path, "");
    int64_t sent, longest = 0;

    align_to_frame(s);
    sent = qom_int(s, GVO_QOM_PATH, "frames");
    set_delay(s, 150);
    draw_box(s, 0x80);
    kona_fence_at(s, KONA_QOM_PATH);
    qtest_clock_step(s, 34 * 1000 * 1000);
    SgiWait w;

    sgi_wait_start(&w, "wide frame >= %" PRId64, sent + 1);
    for (;;) {
        int64_t t0 = g_get_monotonic_time();
        bool out = qom_int(s, GVO_QOM_PATH, "frames") > sent;

        longest = MAX(longest, g_get_monotonic_time() - t0);
        if (out) {
            break;
        }
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
    g_assert_cmpint(qom_int(s, GVO_QOM_PATH, "frames"), ==, sent + 1);
    g_assert_cmpint(longest, <, 40000);
    set_delay(s, 0);
    qtest_quit(s);
    g_unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A console compose of the GVO head makes no 10-bit frame; a tap frame does. */
static void test_wide_frame_only_for_the_tap(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "gvo.y4m", NULL);
    g_autofree char *dump = g_build_filename(dir, "head1.ppm", NULL);
    QTestState *s = start_gvo_with(path, "");
    int64_t wide, sent;

    align_to_frame(s);
    wide = qom_int(s, KONA_QOM_PATH, "x-test-wide-frames");
    draw_box(s, 0x80);
    g_assert_cmphex(gvo_head_red(s, dump), ==, 0x80);
    g_assert_cmpint(qom_int(s, KONA_QOM_PATH, "x-test-wide-frames"), ==, wide);
    sent = qom_int(s, GVO_QOM_PATH, "frames");
    qtest_clock_step(s, 34 * 1000 * 1000);
    wait_frames(s, sent + 1);
    g_assert_cmpint(qom_int(s, KONA_QOM_PATH, "x-test-wide-frames"), ==,
                    wide + 1);
    qtest_quit(s);
    g_unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * Two GVO frames due behind one slow compose both reach the sink, and the
 * second frame start repeats the last picture rather than wait for it.
 */
static void test_two_frames_behind_one_compose(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "gvo.y4m", NULL);
    QTestState *s = start_gvo_with(path, "");
    int64_t sent, t0;

    kona_fence_at(s, KONA_QOM_PATH);
    align_to_frame(s);
    sent = qom_int(s, GVO_QOM_PATH, "frames");
    set_delay(s, 500);
    draw_box(s, 0x80);
    kona_fence_at(s, KONA_QOM_PATH);
    /* Two frame periods at 30 Hz: exactly two frame starts. */
    t0 = g_get_monotonic_time();
    qtest_clock_step(s, 66666667);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 400000);
    wait_frames(s, sent + 2);
    wait_sink(s, sent + 2);
    set_delay(s, 0);
    kona_fence_at(s, KONA_QOM_PATH);
    g_assert_cmpint(qom_int(s, GVO_QOM_PATH, "frames"), ==, sent + 2);
    qtest_quit(s);
    g_unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * A sink that does not exist is not found, and no tap composes frames for
 * it.
 */
static void test_missing_sink(void)
{
    QTestState *s = qtest_init(PIPE_ARGS("dg5-2-gvo",
                                         ",\"video-sink\":\"nosuch\""));

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    load_format(s, GVO_ID, 720, 486, 30, 2);
    resize(s, GVO_ID, 0, 1023, 720, 486);
    qtest_clock_step(s, 200 * 1000 * 1000);
    g_assert_cmpint(qom_int(s, GVO_QOM_PATH, "frames"), ==, 0);
    g_assert_cmpint(qom_int(s, KONA_QOM_PATH, "x-test-wide-frames"), ==, 0);
    assert_head(s, 1, 720, 486);
    qtest_quit(s);
}

/* A video-sink on a pipe without the GVO is refused at realize. */
static void test_sink_needs_the_gvo(void)
{
    if (g_test_subprocess()) {
        qtest_quit(qtest_init(PIPE_ARGS("dg5-2", ",\"video-sink\":\"rec\"")));
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*only display=dg5-2-gvo has a video out*");
}

/*
 * A migrated pipe keeps what the board holds: the probe (so the channel and
 * its head), the registers and the logic download count.
 */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-gvo-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    g_autofree char *dest_args = g_strdup_printf(
        "%s -incoming %s", PIPE_ARGS("dg5-2-gvo", ""), uri);
    QTestState *from = qtest_init(PIPE_ARGS("dg5-2-gvo", ""));
    QTestState *to;
    QDict *r;

    register_return_page(from, RETURN_PAGE);
    video_send(from, REQ_VIDEO_INIT, (uint32_t[]){ 0 }, 1);
    load_format(from, GVO_ID, 720, 486, 30, 2);
    resize(from, GVO_ID, 0, 1023, 720, 486);
    video_send(from, REQ_LOAD_LOGIC, (uint32_t[]){ 0, 3, 0x0a0b0c00, 0, 0, 0 },
               6);
    bus_write(from, 0xc006, 0x484);
    bus_write(from, 0xf010, 0x3ff);
    assert_head(from, 1, 720, 486);

    to = qtest_init(dest_args);
    sgi_migrate_stopped(from, uri);
    register_return_page(to, RETURN_PAGE);
    g_assert_cmphex(bus_read(to, 0xc831), ==, GVO_ID + 0x3e8);
    g_assert_cmphex(bus_read(to, 0xc006), ==, 0x484);
    g_assert_cmphex(bus_read(to, 0xf010), ==, 0x3ff);
    r = qtest_qmp(to, "{'execute': 'qom-get', 'arguments': "
                  "{'path': %s, 'property': 'logic-bytes'}}", GVO_QOM_PATH);
    g_assert_cmpint(qdict_get_int(r, "return"), ==, 3);
    qobject_unref(r);
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn0/origin2000/kona-gvo/head-count", test_head_count);
    qtest_add_func("sn0/origin2000/kona-gvo/probe", test_probe);
    qtest_add_func("sn0/origin2000/kona-gvo/logic-download",
                   test_logic_download);
    qtest_add_func("sn0/origin2000/kona-gvo/registers", test_registers);
    qtest_add_func("sn0/origin2000/kona-gvo/channel-and-head",
                   test_gvo_channel_and_head);
    qtest_add_func("sn0/origin2000/kona-gvo/no-channel-without-probe",
                   test_no_channel_without_probe);
    qtest_add_func("sn0/origin2000/kona-gvo/video-out", test_video_out);
    qtest_add_func("sn0/origin2000/kona-gvo/missing-sink", test_missing_sink);
    qtest_add_func("sn0/origin2000/kona-gvo/draw-behind-compose",
                   test_draw_behind_compose_reaches_gvo_head);
    qtest_add_func("sn0/origin2000/kona-gvo/wide-compose-holds-no-retrace",
                   test_wide_compose_holds_no_retrace);
    qtest_add_func("sn0/origin2000/kona-gvo/wide-frame-only-for-the-tap",
                   test_wide_frame_only_for_the_tap);
    qtest_add_func("sn0/origin2000/kona-gvo/two-frames-behind-one-compose",
                   test_two_frames_behind_one_compose);
    qtest_add_func("sn0/origin2000/kona-gvo/slow-compose-holds-no-retrace",
                   test_slow_compose_holds_no_retrace);
    qtest_add_func("sn0/origin2000/kona-gvo/sink-needs-the-gvo",
                   test_sink_needs_the_gvo);
    qtest_add_func("sn0/origin2000/kona-gvo/migration", test_migration);
    return g_test_run();
}
