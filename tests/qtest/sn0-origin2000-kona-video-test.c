/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for what the X server sends after its hardware
 * initialisation: the video command, token 0x1a6, with its command number,
 * data words and checksum, and the replies its display generator probe
 * waits for on the return page; the gamma load, 0x12f, the probe makes
 * between them; and the X tokens after the probe, up to the root-window
 * fill. Each case is a discriminating test for the behaviour its comment
 * names.
 *
 * The fixture is sn0-origin2000-kona-bringup-test.c's: KONA as a -device
 * at the empty slot IO4, crossbow0's widget 11, with fabric-hub-widget=9
 * so the board's own fabric writes reach node 0's Hub and its memory.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAILBOX         KONA_REG(0x800240)
#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)
#define REG_COMMAND_DATA    KONA_REG(0xc1000c)
#define REG_MAPRAM(i)       KONA_REG(0x100000 + 4 * (uint64_t)(i))
/* The slot store that opens token t: offset 0xc + 0x20 * t. */
#define REG_COMMAND_SLOT(t) KONA_REG(0xc1000c + 0x20 * (uint64_t)(t))

#define INT_CAUSE_MAILBOX   0x10

#define TOKEN_VIDEO         0x1a6

/* Video command numbers, from the X server's video command table. */
#define GET_BOARD_CONFIG    0x12
#define GET_CHANNEL_CONFIG  0x13
#define X_SERVER_VIDEO_INIT 0x53

/* A node 0 guest RAM page for the X server context's return page. */
#define RETURN_PAGE         UINT64_C(0x320000)

/* The gamma table: three components of 0x1000 entries, c at c * 0x1000. */
#define GAMMA_COMPONENT     0x1000
#define GAMMA_ENTRIES       (3 * GAMMA_COMPONENT)

#define KONA_QOM_PATH "/machine/module0/kona0"

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4," \
    "fabric-hub-widget=9"

/* The one-node machine is small enough to migrate quickly as it is. */
#define MIGRATION_ARGS MACHINE_ARGS

/*
 * The instance the cases that need no trace of their own share; each
 * resets it first.
 */
static QTestState *qts;

static void kona_reset(void)
{
    qtest_system_reset(qts);
}

/*
 * A fresh instance tracing every sgi_kona event and logging the -d
 * categories in `debug` to its own file. The caller quits it and reads
 * the log with kona_log_read(), which also removes the file.
 */
static QTestState *kona_init_logged(const char *base_args, const char *debug,
                                    char **log)
{
    int fd;

    *log = g_strdup_printf("%s/sn0-kona-video-XXXXXX.log", g_get_tmp_dir());
    fd = g_mkstemp(*log);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    return qtest_initf("%s -trace enable=sgi_kona_* -d %s -D %s", base_args,
                       debug, *log);
}

static char *kona_log_read(const char *log)
{
    char *found = NULL;

    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_cmpint(g_unlink(log), ==, 0);
    return found;
}

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

static void guest_fill_word(QTestState *s, uint64_t addr, uint32_t value)
{
    uint8_t bytes[4];

    kona_fence(s);
    stl_be_p(bytes, value);
    qtest_memwrite(s, addr, bytes, sizeof(bytes));
}

static void guest_fill(QTestState *s, uint64_t addr, uint8_t byte, size_t len)
{
    g_autofree uint8_t *bytes = g_malloc(len);

    kona_fence(s);
    memset(bytes, byte, len);
    qtest_memwrite(s, addr, bytes, len);
}

/* The X server context's 0x1f2 for a host physical return page. */
static void kona_register_return_page(QTestState *s, uint64_t page)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1f2);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, 0x10000000 | (uint32_t)(page >> 12));
    qtest_writel(s, REG_COMMAND, 0x9000 | (uint32_t)(page & 0xfff));
    qtest_writel(s, REG_COMMAND, 0x4000);
    qtest_writel(s, REG_KICK, 0);
}

/* One command on the +0xc10000 port, as plain words, token first. */
static void kona_command(QTestState *s, uint32_t token, const uint32_t *args,
                         unsigned argc)
{
    qtest_writel(s, REG_COMMAND, token);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(s, REG_COMMAND, args[i]);
    }
}

/*
 * One video command as the KONA X driver module's sender stores it: the number
 * at the token's slot, then each data word and the checksum at the data slot.
 */
static void video_command(QTestState *s, uint32_t command,
                          const uint32_t *data, unsigned count,
                          uint32_t checksum)
{
    qtest_writel(s, REG_COMMAND_SLOT(TOKEN_VIDEO), command);
    for (unsigned i = 0; i < count; i++) {
        qtest_writel(s, REG_COMMAND_DATA, data[i]);
    }
    qtest_writel(s, REG_COMMAND_DATA, checksum);
}

/*
 * The PROM's sync probe, 1 9 0: its mailbox reply shows the command
 * page's framing is back in step after whatever came before it.
 */
static void assert_textport_in_step(QTestState *s)
{
    qtest_writel(s, REG_COMMAND, 1);
    qtest_writel(s, REG_COMMAND, 9);
    qtest_writel(s, REG_COMMAND, 0);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==,
                    INT_CAUSE_MAILBOX);
    g_assert_cmphex(kona_readl(s, REG_MAILBOX), ==, 0x1234abcd);
    qtest_writel(s, REG_MAILBOX, 0);
    qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_MAILBOX);
}

/*
 * GetChannelConfig answers id 7, model status 0xf, eighteen zero words
 * and checksum 0x16, overwriting what an
 * earlier answer left in words 2 onward.
 */
static void test_channel_config_reply(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    guest_fill(s, RETURN_PAGE, 0x5a, 0x80);
    guest_fill_word(s, RETURN_PAGE, 0);
    kona_register_return_page(s, RETURN_PAGE);
    video_command(s, GET_CHANNEL_CONFIG, (uint32_t[]){ 0 }, 1,
                  GET_CHANNEL_CONFIG);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 7);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12), ==, 0xf);
    for (unsigned w = 1; w < 19; w++) {
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * w), ==, 0);
    }
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * 19), ==, 0x16);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * 20), ==,
                    0x5a5a5a5a);
    qtest_quit(s);
}

/* One video command with its checksum, the number plus the data words. */
static void video_send(QTestState *s, uint32_t command, const uint32_t *data,
                       unsigned count)
{
    uint32_t sum = command;

    for (unsigned i = 0; i < count; i++) {
        sum += data[i];
    }
    video_command(s, command, data, count, sum);
}

/*
 * A Get's reply data, `words` of it, after checking the page holds reply
 * `id` and its checksum; the page is refilled first.
 */
static void video_get(QTestState *s, uint32_t command, uint32_t channel,
                      uint32_t id, uint32_t *reply, unsigned words)
{
    uint32_t sum = id;

    guest_fill(s, RETURN_PAGE, 0x5a, 0x80);
    guest_fill_word(s, RETURN_PAGE, 0);
    video_send(s, command, &channel, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, id);
    for (unsigned w = 0; w < words; w++) {
        reply[w] = guest_word(s, RETURN_PAGE + 12 + 4 * w);
        sum += reply[w];
    }
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * words), ==, sum);
}

#define GET_RESIZE          0x15
#define GET_VAMPIRE         0x3a
#define GET_CHANNEL_ENABLES 0x42

/* A configured deskside pipe with display board `dg` (display=). */
static QTestState *kona_init_dg(const char *dg, char **log)
{
    g_autofree char *args = g_strdup_printf(
        "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M "
        "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\","
        "\"slot\":\"io4\",\"fabric-hub-widget\":9,"
        "\"other-identity-parts\":[],\"product\":\"ir2\","
        "\"display\":\"%s\"}'", dg);

    return kona_init_logged(args, "guest_errors,unimp", log);
}

/*
 * A configured pipe describes every channel its display generator has:
 * GetBoardConfig's board mask has a bit for each physical channel, two
 * for the DG5-2 030-1055-001 and eight for the 030-1087-001 seen in a real
 * Onyx2 deskside, and GetChannelConfig answers each one present (0x1), the
 * channels past 0 not yet running. A channel past the board's last gets
 * no reply and is logged.
 */
static void test_configured_channels_answer(void)
{
    static const struct {
        const char *dg;
        uint32_t mask;
    } boards[] = {
        { "dg5-2", 0x3 }, { "dg5-8", 0xff },
    };

    for (size_t i = 0; i < ARRAY_SIZE(boards); i++) {
        unsigned channels = ctpop32(boards[i].mask);
        g_autofree char *log = NULL;
        g_autofree char *found = NULL;
        g_autofree char *refused = NULL;
        QTestState *s = kona_init_dg(boards[i].dg, &log);
        uint32_t reply[19];

        kona_register_return_page(s, RETURN_PAGE);
        video_get(s, GET_BOARD_CONFIG, 0, 6, reply, 5);
        g_assert_cmphex(reply[1], ==, boards[i].mask);
        g_assert_cmphex(reply[3], ==, 0);
        video_get(s, GET_CHANNEL_CONFIG, 0, 7, reply, 19);
        g_assert_cmphex(reply[0], ==, 0xf);
        video_get(s, GET_CHANNEL_CONFIG, channels - 1, 7, reply, 19);
        g_assert_cmphex(reply[0], ==, 0x1);
        video_get(s, GET_VAMPIRE, channels - 1, 16, reply, 6);
        g_assert_cmphex(reply[0], ==, channels - 1);

        guest_fill(s, RETURN_PAGE, 0x5a, 0x80);
        guest_fill_word(s, RETURN_PAGE, 0);
        video_send(s, GET_CHANNEL_CONFIG, (uint32_t[]){ channels }, 1);
        g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 0);
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 0x5a5a5a5a);
        assert_textport_in_step(s);
        qtest_quit(s);

        found = kona_log_read(log);
        refused = g_strdup_printf("unsupported video channel %u for 0x13",
                                  channels);
        g_assert_nonnull(strstr(found, refused));
    }
}

/*
 * The channel setters as the X server's combination load sends them for a
 * 640x480 channel 1 taking (640, 0) of the managed area: DisableChannel,
 * LoadFormat with the format's active lines and pixels in words 23 and
 * 24, Resize with the rectangle's top row counted from the bottom, an
 * unblank, then the two EnableChannel passes. GetChannelConfig then
 * answers it present, enabled and active (0xd), GetResize gives the
 * rectangle back and GetChannelEnables word 1 says it runs.
 * DisableChannel stops it again. A setter naming a channel the board does
 * not have changes nothing and is logged.
 */
static void test_channel_setters(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    QTestState *s = kona_init_dg("dg5-2", &log);
    uint32_t format[383] = { 1, 1 };
    uint32_t reply[19];

    kona_register_return_page(s, RETURN_PAGE);
    format[19] = 60 << 16;
    format[23] = 480;
    format[24] = 640;
    video_send(s, 0x18, (uint32_t[]){ 1 }, 1);
    video_send(s, 0x1f, (uint32_t[]){ 1, 1 }, 2);
    video_send(s, 0x16, format, ARRAY_SIZE(format));
    video_send(s, 0x14, (uint32_t[]){ 1, 640, 1023, 640, 480, 1, 1, 0 }, 8);
    video_send(s, 0x1e, (uint32_t[]){ 1, 3 }, 2);
    video_send(s, 0x1f, (uint32_t[]){ 1, 0 }, 2);
    video_send(s, 0x17, (uint32_t[]){ 1, 1, 0 }, 3);
    video_send(s, 0x17, (uint32_t[]){ 1, 0, 1 }, 3);

    video_get(s, GET_CHANNEL_CONFIG, 1, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0xd);
    g_assert_cmphex(reply[18], ==, 3);
    video_get(s, GET_RESIZE, 1, 8, reply, 18);
    g_assert_cmphex(reply[0], ==, 640);
    g_assert_cmphex(reply[1], ==, 1023);
    g_assert_cmphex(reply[2], ==, 640);
    g_assert_cmphex(reply[3], ==, 480);
    video_get(s, GET_CHANNEL_ENABLES, 1, 19, reply, 2);
    g_assert_cmphex(reply[1], ==, 1);
    video_get(s, GET_RESIZE, 0, 8, reply, 18);
    g_assert_cmphex(reply[0], ==, 0);
    g_assert_cmphex(reply[2], ==, 1280);

    video_send(s, 0x18, (uint32_t[]){ 1 }, 1);
    video_get(s, GET_CHANNEL_CONFIG, 1, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0x1);
    video_get(s, GET_CHANNEL_ENABLES, 1, 19, reply, 2);
    g_assert_cmphex(reply[1], ==, 0);

    video_send(s, 0x18, (uint32_t[]){ 2 }, 1);
    assert_textport_in_step(s);
    qtest_quit(s);

    found = kona_log_read(log);
    g_assert_nonnull(strstr(found, "unsupported video channel 2 for 0x18"));
}

/*
 * A one-channel combination loaded on a two-channel board, in the order
 * the X server sends it: DisableChannel and a blank for both channels,
 * LoadFormat, Resize and an unblank for channel 0 only, then the master's
 * EnableChannel pair, which names physical channel 1 whatever channel the
 * master is ([1, 1, 0], then [1, 0, 1]). Channel 1 had no LoadFormat
 * since its DisableChannel, so it stays off: GetChannelConfig answers it
 * present only (0x1) and GetChannelEnables word 1 is 0. Channel 0 runs.
 */
static void test_one_channel_load_leaves_channel_off(void)
{
    g_autofree char *log = NULL;
    QTestState *s = kona_init_dg("dg5-2", &log);
    uint32_t format[383] = { 0, 1 };
    uint32_t reply[19];

    kona_register_return_page(s, RETURN_PAGE);
    format[19] = 60 << 16;
    format[23] = 1024;
    format[24] = 1280;
    for (uint32_t c = 0; c < 2; c++) {
        video_send(s, 0x18, &c, 1);
        video_send(s, 0x1f, (uint32_t[]){ c, 1 }, 2);
    }
    video_send(s, 0x16, format, ARRAY_SIZE(format));
    video_send(s, 0x14, (uint32_t[]){ 0, 0, 1023, 1280, 1024, 1, 1, 0 }, 8);
    video_send(s, 0x1f, (uint32_t[]){ 0, 0 }, 2);
    video_send(s, 0x17, (uint32_t[]){ 1, 1, 0 }, 3);
    video_send(s, 0x17, (uint32_t[]){ 1, 0, 1 }, 3);

    video_get(s, GET_CHANNEL_CONFIG, 1, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0x1);
    video_get(s, GET_CHANNEL_ENABLES, 1, 19, reply, 2);
    g_assert_cmphex(reply[1], ==, 0);
    video_get(s, GET_CHANNEL_CONFIG, 0, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0xf);
    video_get(s, GET_CHANNEL_ENABLES, 0, 19, reply, 2);
    g_assert_cmphex(reply[1], ==, 1);
    qtest_quit(s);
    g_free(kona_log_read(log));
}

/* LoadFormat for `channel`, 1280x1024 at 60 Hz, named `name`. */
static void load_named_format(QTestState *s, uint32_t channel,
                              const char *name, uint32_t datestamp)
{
    uint32_t format[383] = { channel, 1 };
    char padded[64] = { 0 };

    g_assert_cmpuint(strlen(name), <, sizeof(padded));
    memcpy(padded, name, strlen(name));
    for (unsigned w = 0; w < 16; w++) {
        format[2 + w] = ldl_be_p(padded + 4 * w);
    }
    format[18] = datestamp;
    format[19] = 60 << 16;
    format[23] = 1024;
    format[24] = 1280;
    video_send(s, 0x16, format, ARRAY_SIZE(format));
}

/*
 * LoadFormat carries the format file's name in words 2-17 and its date
 * stamp in word 18, which GetChannelConfig answers in words 1-16 and 17;
 * the X server looks the name up to print and use the channel's output
 * size and rate. DisableChannel stops the channel and keeps the name, as
 * the pipe's firmware does; only its start-up clears it.
 */
static void test_load_format_names_channel(void)
{
    g_autofree char *log = NULL;
    QTestState *s = kona_init_dg("dg5-2", &log);
    uint32_t reply[19];

    kona_register_return_page(s, RETURN_PAGE);
    video_send(s, 0x18, (uint32_t[]){ 1 }, 1);
    load_named_format(s, 1, "1280x1024_60.vfo", 0x6ae3c3e4);
    video_get(s, GET_CHANNEL_CONFIG, 1, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0xd);
    g_assert_cmphex(reply[1], ==, 0x31323830);
    g_assert_cmphex(reply[2], ==, 0x78313032);
    g_assert_cmphex(reply[3], ==, 0x345f3630);
    g_assert_cmphex(reply[4], ==, 0x2e76666f);
    g_assert_cmphex(reply[5], ==, 0);
    g_assert_cmphex(reply[17], ==, 0x6ae3c3e4);

    video_send(s, 0x18, (uint32_t[]){ 1 }, 1);
    video_get(s, GET_CHANNEL_CONFIG, 1, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0x1);
    g_assert_cmphex(reply[1], ==, 0x31323830);
    g_assert_cmphex(reply[17], ==, 0x6ae3c3e4);
    qtest_quit(s);
    g_free(kona_log_read(log));
}

/* Append video command `command` and its checksum to `stream`. */
static void stream_command(GArray *stream, uint32_t command,
                           const uint32_t *data, unsigned count)
{
    uint32_t sum = command;

    g_array_append_val(stream, command);
    for (unsigned i = 0; i < count; i++) {
        g_array_append_val(stream, data[i]);
        sum += data[i];
    }
    g_array_append_val(stream, sum);
}

/* Store `stream` as the flash's video combination, 0x1ec 1 1 n. */
static void flash_store_combination(QTestState *s, GArray *stream)
{
    kona_command(s, 0x1ec, (uint32_t[]){ 1, 1, stream->len }, 3);
    for (unsigned i = 0; i < stream->len; i++) {
        qtest_writel(s, REG_COMMAND, g_array_index(stream, uint32_t, i));
    }
}

/*
 * A start's rebuild resets only the fields the firmware's default state
 * names. Channel 1 loaded live with a named format, a rectangle, a
 * PlacementRes and a cursor priority, then a start running a stored image
 * that touches only channel 0: channel 1 is off, its first name word and
 * date stamp are zero, its pan rectangle is 0, 0, 1280, 1024 and its
 * source itself, while name words 2-16, its input rectangle, PlacementRes
 * words and cursor priority keep their values.
 */
static void test_start_rebuild_keeps_record(void)
{
    g_autofree char *log = NULL;
    g_autoptr(GArray) stream = g_array_new(false, false, sizeof(uint32_t));
    QTestState *s = kona_init_dg("dg5-2", &log);
    uint32_t reply[19];

    kona_register_return_page(s, RETURN_PAGE);
    video_send(s, 0x18, (uint32_t[]){ 1 }, 1);
    load_named_format(s, 1, "1280x1024_60.vfo", 0x6ae3c3e4);
    video_send(s, 0x14, (uint32_t[]){ 1, 640, 1023, 640, 480, 1, 1, 0 }, 8);
    video_send(s, 0x43, (uint32_t[]){ 1, 2, 3, 4, 5, 6, 7, 8, 9 }, 9);
    video_send(s, 0x1e, (uint32_t[]){ 1, 3 }, 2);
    video_send(s, 0x4f, (uint32_t[]){ 1, 0, 0, 0, 0, 0, 0 }, 7);
    stream_command(stream, 0x18, (uint32_t[]){ 0 }, 1);
    stream_command(stream, 0x08, (uint32_t[]){ 1280, 1024, 0 }, 3);
    flash_store_combination(s, stream);
    qtest_writel(s, KONA_REG(0x800328), 1);

    video_get(s, GET_CHANNEL_CONFIG, 1, 7, reply, 19);
    g_assert_cmphex(reply[0], ==, 0x1);
    g_assert_cmphex(reply[1], ==, 0);
    g_assert_cmphex(reply[2], ==, 0x78313032);
    g_assert_cmphex(reply[4], ==, 0x2e76666f);
    g_assert_cmphex(reply[17], ==, 0);
    g_assert_cmphex(reply[18], ==, 3);
    video_get(s, GET_RESIZE, 1, 8, reply, 18);
    g_assert_cmphex(reply[0], ==, 640);
    g_assert_cmphex(reply[2], ==, 640);
    g_assert_cmphex(reply[3], ==, 480);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmphex(reply[5], ==, 0);
    g_assert_cmphex(reply[6], ==, 1280);
    g_assert_cmphex(reply[7], ==, 1024);
    for (unsigned w = 0; w < 8; w++) {
        g_assert_cmphex(reply[8 + w], ==, 2 + w);
    }
    video_get(s, GET_VAMPIRE, 1, 16, reply, 6);
    g_assert_cmphex(reply[0], ==, 1);
    qtest_quit(s);
    g_free(kona_log_read(log));
}

/*
 * A format load that carries a frame rate, fields and lines sets the scan-out's
 * timing: 25 frames a second in two fields is a 50 Hz retrace, five of them
 * in 100 ms, where the 60 Hz default gives six. A load with no line count
 * (every other case here) leaves the default.
 */
static void test_format_load_sets_the_retrace(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-timing-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "trace", NULL);
    g_autofree char *text = NULL;
    QTestState *s = qtest_initf("%s -trace enable=sgi_scanout_fields -D %s",
                                MACHINE_ARGS, log);
    uint32_t format[383] = { 0, 1 };

    qtest_irq_intercept_out_named(s, KONA_QOM_PATH, "sgi-vsync");
    format[19] = 25 << 16;
    format[20] = 2;
    format[21] = 625;
    format[22] = 864;
    format[23] = 576;
    format[24] = 720;
    /* PAL's fields start on lines 0 and 1. */
    format[320] = 1;
    video_send(s, 0x16, format, ARRAY_SIZE(format));
    /* The worker applies the load after it returns; settle it first. */
    kona_fence_at(s, KONA_QOM_PATH);
    qtest_clock_step(s, 100 * 1000 * 1000);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 5);
    qtest_quit(s);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "sgi_scanout_fields 2 fields, 625 lines"));
    g_assert_cmpint(g_unlink(log), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * A flash image that is not the flash's 512 KiB is refused at realize. The
 * parent makes a 4 KiB image and names it to the child in the environment.
 */
static void test_flash_image_size_refused(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *image = NULL;
    g_autofree uint8_t *zero = NULL;

    if (g_test_subprocess()) {
        qtest_quit(qtest_initf(
            "%s -drive if=none,id=dgflash,format=raw,file=%s "
            "-global sgi-kona.drive=dgflash", MACHINE_ARGS,
            g_getenv("SN0_KONA_FLASH_IMAGE")));
        return;
    }
    dir = g_dir_make_tmp("sn0-kona-flash-XXXXXX", NULL);
    g_assert_nonnull(dir);
    image = g_build_filename(dir, "flash.raw", NULL);
    zero = g_malloc0(0x1000);
    g_assert_true(g_file_set_contents(image, (const char *)zero, 0x1000,
                                      NULL));
    g_setenv("SN0_KONA_FLASH_IMAGE", image, true);
    g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_INHERIT_STDIN);
    g_unsetenv("SN0_KONA_FLASH_IMAGE");
    g_assert_cmpint(g_unlink(image), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*the flash image is 4096 bytes, not the "
                              "required 524288*");
}

static void test_zero_data_replies(void)
{
    /*
     * GetChannelBlanking, GetVampire and GetChannelFormatInfo describe a
     * channel, so they name channel 0, the one an unconfigured pipe has;
     * GetVampire's word 0 is that channel's own number, 0.
     */
    static const struct {
        uint32_t command;
        uint32_t id;
        uint32_t bytes;
        uint32_t data;
    } gets[] = {
        { 0x26, 12, 4, 0xffffffff }, { 0x20, 9, 4, 0 },
        { 0x3a, 16, 24, 0 }, { 0x45, 20, 4, 0xffffffff },
        { 0x4a, 23, 20, 0 }, { 0x4c, 24, 16, 0xffffffff },
        { 0x55, 28, 4, 0xffffffff },
    };
    QTestState *s = qtest_init(MACHINE_ARGS);

    kona_register_return_page(s, RETURN_PAGE);
    for (size_t i = 0; i < ARRAY_SIZE(gets); i++) {
        uint32_t words = gets[i].bytes / 4;

        guest_fill(s, RETURN_PAGE, 0x5a, 0x80);
        guest_fill_word(s, RETURN_PAGE, 0);
        video_command(s, gets[i].command, &gets[i].data, 1,
                      gets[i].command + gets[i].data);
        g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 4), ==, 0x5a5a5a5a);
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, gets[i].id);
        for (unsigned w = 0; w < words; w++) {
            g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * w), ==, 0);
        }
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * words), ==,
                        gets[i].id);
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 16 + 4 * words), ==,
                        0x5a5a5a5a);
    }
    assert_textport_in_step(s);
    qtest_quit(s);
}

/*
 * Words shaped to catch a misframed X token: 1 9 0 is the textport's
 * sync probe, which queues a mailbox reply, and 0x1a6 and 0x1e9 open a
 * video command and a configuration request.
 */
static uint32_t x_token_filler(unsigned i)
{
    static const uint32_t pattern[] = { 1, 9, 0, 0x1a6, 0x1e9, 0 };

    return pattern[i % ARRAY_SIZE(pattern)];
}

/*
 * The X tokens the server sends between its video probe and the first
 * drawing command, and the root-window fill's, each with the word count
 * its sender uses: load GC 0x129 (13), load clip 0x12b (5), load
 * display-ID configuration 0x133 (1), X box 0x154 (2), X box6 0x155 (12)
 * and the cursor load 0x130 (261), sent as plain words and with its slot
 * word in the token's slot. Each is consumed whole: the filler words
 * queue no mailbox reply, post nothing on the return page and open no
 * video command, and the page is in step afterwards.
 */
static void test_x_tokens_consumed(void)
{
    static const struct {
        uint32_t token;
        unsigned words;
    } tokens[] = {
        { 0x129, 13 }, { 0x12b, 5 }, { 0x133, 1 }, { 0x154, 2 },
        { 0x155, 12 }, { 0x130, 261 },
    };
    g_autofree uint8_t *before = g_malloc(0x40);
    g_autofree uint8_t *after = g_malloc(0x40);

    kona_reset();
    guest_fill(qts, RETURN_PAGE, 0x5a, 0x40);
    kona_register_return_page(qts, RETURN_PAGE);
    kona_memread(qts, RETURN_PAGE, before, 0x40);
    for (size_t i = 0; i < ARRAY_SIZE(tokens); i++) {
        qtest_writel(qts, REG_COMMAND, tokens[i].token);
        for (unsigned w = 0; w < tokens[i].words; w++) {
            qtest_writel(qts, REG_COMMAND, x_token_filler(w));
        }
        g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE), ==, 0);
    }
    qtest_writel(qts, REG_COMMAND_SLOT(0x130), 0);
    for (unsigned w = 1; w < 261; w++) {
        qtest_writel(qts, REG_COMMAND_DATA, x_token_filler(w));
    }
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE), ==, 0);
    kona_memread(qts, RETURN_PAGE, after, 0x40);
    g_assert_cmpmem(before, 0x40, after, 0x40);
    assert_textport_in_step(qts);
}

/*
 * Reset drops a cursor load still taking its data: the sync probe after
 * it frames at once rather than being consumed as cursor data.
 */
static void test_reset_clears_cursor_load(void)
{
    kona_reset();
    qtest_writel(qts, REG_COMMAND, 0x130);
    qtest_writel(qts, REG_COMMAND, 0);
    for (unsigned w = 0; w < 10; w++) {
        qtest_writel(qts, REG_COMMAND, w);
    }
    kona_reset();
    assert_textport_in_step(qts);
}

/*
 * A cursor load still taking its data at the migration point completes
 * on the destination: its data, all sync probes, queues no mailbox reply
 * on either side.
 */
static void test_migration_mid_cursor_load(void)
{
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    static const uint32_t probe[] = { 1, 9, 0 };
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-cursor-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);

    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    qtest_writel(from, REG_COMMAND_SLOT(0x130), 0);
    for (unsigned w = 1; w < 100; w++) {
        qtest_writel(from, REG_COMMAND_DATA, probe[w % 3]);
    }

    g_assert_cmphex(kona_readl(from, REG_INT_CAUSE), ==, 0);
    sgi_migrate_stopped(from, uri);

    for (unsigned w = 100; w < 261; w++) {
        qtest_writel(to, REG_COMMAND_DATA, probe[w % 3]);
    }
    g_assert_cmphex(kona_readl(to, REG_INT_CAUSE), ==, 0);
    assert_textport_in_step(to);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/*
 * The probe's last wait, GetDGInterruptState (0x3d), answers reply id 17
 * with three zero data words and the checksum 17, which ends that wait.
 */
static void test_dg_interrupt_state_reply(void)
{
    kona_reset();
    guest_fill(qts, RETURN_PAGE, 0x5a, 0x40);
    guest_fill_word(qts, RETURN_PAGE, 0);
    kona_register_return_page(qts, RETURN_PAGE);
    video_command(qts, 0x3d, (uint32_t[]){ 0 }, 1, 0x3d);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE + 4), ==, 0x5a5a5a5a);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE + 8), ==, 17);
    for (unsigned w = 0; w < 3; w++) {
        g_assert_cmphex(guest_word(qts, RETURN_PAGE + 12 + 4 * w), ==, 0);
    }
    g_assert_cmphex(guest_word(qts, RETURN_PAGE + 24), ==, 17);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE + 28), ==, 0x5a5a5a5a);
    assert_textport_in_step(qts);
}

/*
 * The return page after a video reply with zero data: word 0 = 1, word 1
 * untouched, word 2 the reply id, `bytes` bytes of zeros, a checksum equal
 * to the id, and the word after it untouched. The caller filled the page
 * with 0x5a and cleared word 0 first.
 */
static void assert_zero_reply(QTestState *s, uint32_t id, uint32_t bytes)
{
    uint32_t words = bytes / 4;

    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 4), ==, 0x5a5a5a5a);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, id);
    for (unsigned w = 0; w < words; w++) {
        g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * w), ==, 0);
    }
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12 + 4 * words), ==, id);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 16 + 4 * words), ==,
                    0x5a5a5a5a);
}

/* A fresh return page: 0x5a throughout, word 0 clear, registered. */
static void fresh_return_page(QTestState *s)
{
    guest_fill(s, RETURN_PAGE, 0x5a, 0x100);
    guest_fill_word(s, RETURN_PAGE, 0);
    kona_register_return_page(s, RETURN_PAGE);
}

/*
 * QueryMonitorName (0x50), which the X server sends once per channel at
 * extension initialisation and whose wait stopped the stock guest: one
 * data word, the channel's physical number, answered with
 * reply id 25, 68 zero bytes (a zero word 0 and an empty 64-byte name)
 * and the checksum 25, over what an earlier reply left in words 2 onward.
 * This is the generic-reply test.
 */
static void test_query_monitor_name_reply(void)
{
    kona_reset();
    fresh_return_page(qts);
    video_command(qts, 0x3d, (uint32_t[]){ 0 }, 1, 0x3d);
    guest_fill_word(qts, RETURN_PAGE, 0);
    video_command(qts, 0x50, (uint32_t[]){ 0 }, 1, 0x50);
    assert_zero_reply(qts, 25, 68);
    assert_textport_in_step(qts);
}

/* The size of head 0 from a screendump of the pipe's console. */
static void assert_head0(QTestState *s, unsigned w, unsigned h)
{
    g_autofree char *path = NULL;
    g_autofree char *data = NULL;
    unsigned gw = 0, gh = 0;
    int fd = g_file_open_tmp("sn0-kona-video-XXXXXX.ppm", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    /* The worker runs the set-up after the store returns. */
    kona_fence_at(s, KONA_QOM_PATH);
    qtest_qmp_assert_success(s, "{'execute': 'screendump', 'arguments': "
                             "{'filename': %s, 'device': 'kona0'}}", path);
    g_assert_true(g_file_get_contents(path, &data, NULL, NULL));
    g_assert_cmpint(sscanf(data, "P6\n%u %u\n", &gw, &gh), ==, 2);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpuint(gw, ==, w);
    g_assert_cmpuint(gh, ==, h);
}

/*
 * The frame-buffer set-up (0x08: width, height, depth word -1 as the
 * firmware sends it) sets the managed area within what the store holds: a
 * 1920x1200 store takes 1920x1200 and its head follows, and a default
 * store refuses it and its head stays 1280x1024.
 */
static void test_frame_buffer_setup_size(void)
{
    g_autofree char *large = g_strdup_printf(
        MACHINE_ARGS ",product=ir3,rm-count=2,managed-width=1920,"
        "managed-height=1200");
    g_autofree char *plain = g_strdup(MACHINE_ARGS ",product=ir3,rm-count=2");
    QTestState *s = qtest_init(large);

    assert_head0(s, 1280, 1024);
    video_send(s, 0x08, (uint32_t[]){ 1920, 1200, UINT32_MAX }, 3);
    assert_head0(s, 1920, 1200);
    qtest_quit(s);

    s = qtest_init(plain);
    video_send(s, 0x08, (uint32_t[]){ 1920, 1200, UINT32_MAX }, 3);
    assert_head0(s, 1280, 1024);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    qts = qtest_init(MACHINE_ARGS);

    qtest_add_func("sn0/origin2000/kona-video/channel-config-reply",
                   test_channel_config_reply);
    qtest_add_func("sn0/origin2000/kona-video/configured-channels-answer",
                   test_configured_channels_answer);
    qtest_add_func("sn0/origin2000/kona-video/channel-setters",
                   test_channel_setters);
    qtest_add_func("sn0/origin2000/kona-video/"
                   "one-channel-load-leaves-channel-off",
                   test_one_channel_load_leaves_channel_off);
    qtest_add_func("sn0/origin2000/kona-video/load-format-names-channel",
                   test_load_format_names_channel);
    qtest_add_func("sn0/origin2000/kona-video/start-rebuild-keeps-record",
                   test_start_rebuild_keeps_record);
    qtest_add_func("sn0/origin2000/kona-video/flash-image-size-refused",
                   test_flash_image_size_refused);
    qtest_add_func("sn0/origin2000/kona-video/zero-data-replies",
                   test_zero_data_replies);
    qtest_add_func("sn0/origin2000/kona-video/x-tokens-consumed",
                   test_x_tokens_consumed);
    qtest_add_func("sn0/origin2000/kona-video/reset-clears-cursor-load",
                   test_reset_clears_cursor_load);
    qtest_add_func("sn0/origin2000/kona-video/format-load-sets-the-retrace",
                   test_format_load_sets_the_retrace);
    qtest_add_func("sn0/origin2000/kona-video/migration-mid-cursor-load",
                   test_migration_mid_cursor_load);
    qtest_add_func("sn0/origin2000/kona-video/dg-interrupt-state-reply",
                   test_dg_interrupt_state_reply);
    qtest_add_func("sn0/origin2000/kona-video/query-monitor-name-reply",
                   test_query_monitor_name_reply);
    qtest_add_func("sn0/origin2000/kona-video/frame-buffer-setup-size",
                   test_frame_buffer_setup_size);

    ret = g_test_run();
    qtest_quit(qts);
    return ret;
}
