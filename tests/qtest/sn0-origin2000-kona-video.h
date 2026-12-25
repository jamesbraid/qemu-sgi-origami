/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What the KONA video qtests share: the pipe, the video command and the
 * heads.
 */
#ifndef SN0_ORIGIN2000_KONA_VIDEO_H
#define SN0_ORIGIN2000_KONA_VIDEO_H

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_COMMAND_DATA    KONA_REG(0xc1000c)
#define REG_COMMAND_SLOT(t) KONA_REG(0xc1000c + 0x20 * (uint64_t)(t))

#define TOKEN_VIDEO         0x1a6

/* Display request numbers, from the X server's video command table. */
#define REQ_RESIZE          0x14
#define REQ_LOAD_FORMAT     0x16

#define KONA_QOM_PATH "/machine/module0/kona0"

#define PIPE_ARGS(display, extra) \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\"," \
    "\"slot\":\"io4\",\"fabric-hub-widget\":9," \
    "\"other-identity-parts\":[],\"product\":\"ir2\"," \
    "\"display\":\"" display "\"" extra "}'"

/* One video command with its checksum, the number plus the data words. */
static void video_send(QTestState *s, uint32_t command, const uint32_t *data,
                       unsigned count)
{
    uint32_t sum = command;

    qtest_writel(s, REG_COMMAND_SLOT(TOKEN_VIDEO), command);
    for (unsigned i = 0; i < count; i++) {
        qtest_writel(s, REG_COMMAND_DATA, data[i]);
        sum += data[i];
    }
    qtest_writel(s, REG_COMMAND_DATA, sum);
}

/*
 * A format load for channel, `pixels` by `lines` active at `rate` frames a
 * second in `fields` fields; the word positions are the display request's.
 */
static void G_GNUC_UNUSED load_format(QTestState *s, uint32_t channel,
                                      uint32_t pixels, uint32_t lines,
                                      uint32_t rate, uint32_t fields)
{
    uint32_t format[383] = { channel, 1 };

    format[19] = rate << 16;
    format[20] = fields;
    format[21] = lines + 40;
    format[22] = pixels + 100;
    format[23] = lines;
    format[24] = pixels;
    /* Words 319 on: field start lines. NTSC's two differ, one per retrace. */
    if (fields == 2) {
        g_assert_cmpuint(lines, ==, 486);
        format[319] = 1;
    }
    video_send(s, REQ_LOAD_FORMAT, format, ARRAY_SIZE(format));
}

/* The channel shows the managed area's rectangle at x, y_from_bottom. */
static void G_GNUC_UNUSED resize(QTestState *s, uint32_t channel, uint32_t x,
                                 uint32_t y_from_bottom, uint32_t w,
                                 uint32_t h)
{
    video_send(s, REQ_RESIZE, (uint32_t[]){ channel, x, y_from_bottom, w, h,
                                            1, 1, 0 }, 8);
}

/* The size of the pipe's head `head` from a screendump of its console. */
static bool head_size(QTestState *s, unsigned head, unsigned *w, unsigned *h)
{
    g_autofree char *path = NULL;
    g_autofree char *data = NULL;
    QDict *resp;
    bool ok;
    int fd = g_file_open_tmp("sn0-kona-gvo-XXXXXX.ppm", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    /* The worker runs the stores that size the head after they return. */
    kona_fence_at(s, KONA_QOM_PATH);
    resp = qtest_qmp(s, "{'execute': 'screendump', 'arguments': "
                     "{'filename': %s, 'device': 'kona0', 'head': %u}}",
                     path, head);
    ok = !qdict_haskey(resp, "error");
    qobject_unref(resp);
    if (ok) {
        g_assert_true(g_file_get_contents(path, &data, NULL, NULL));
        ok = sscanf(data, "P6\n%u %u\n", w, h) == 2;
    }
    g_assert_cmpint(g_unlink(path), ==, 0);
    return ok;
}

static void G_GNUC_UNUSED assert_head(QTestState *s, unsigned head,
                                      unsigned w, unsigned h)
{
    unsigned gw = 0, gh = 0;

    g_assert_true(head_size(s, head, &gw, &gh));
    g_assert_cmpuint(gw, ==, w);
    g_assert_cmpuint(gh, ==, h);
}

/* How many heads the pipe has: its "sgi-vsync" and "sgi-vsync-N" pins. */
static unsigned G_GNUC_UNUSED head_count(QTestState *s)
{
    QDict *resp = qtest_qmp(s, "{'execute': 'qom-list', 'arguments': "
                            "{'path': %s}}", KONA_QOM_PATH);
    QList *list = qdict_get_qlist(resp, "return");
    unsigned n = 0;

    for (const QListEntry *e = qlist_first(list); e; e = qlist_next(e)) {
        const char *name = qdict_get_str(qobject_to(QDict, qlist_entry_obj(e)),
                                         "name");

        n += g_str_has_prefix(name, "sgi-vsync") &&
             g_str_has_suffix(name, "[0]");
    }
    qobject_unref(resp);
    return n;
}

#endif
