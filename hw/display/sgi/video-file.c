/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Video file sink: every frame a board plays out, as Y4M.
 * See docs/system/mips/sgi/video-io.rst.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/thread.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "exec/icount.h"
#include "hw/display/sgi/video-io.h"

#define TYPE_SGI_VIDEO_FILE_SINK "sgi-video-file-sink"
OBJECT_DECLARE_SIMPLE_TYPE(SGIVideoFileSink, SGI_VIDEO_FILE_SINK)

#define SINK_QUEUE 8
/* How long a waiting board gives a stuck writer before it drops a frame. */
#define SINK_WAIT_MS 10000

struct SGIVideoFileSink {
    DeviceState parent_obj;

    char *path;
    char *repeat;               /* "full" (default) or "index" */
    bool lockstep;
    int fd, idx_fd;             /* idx_fd: the index, in repeat=index */
    char *idx_path;

    QemuThread thread;
    QemuMutex lock;
    QemuCond wake;              /* the queue changed */
    bool started, stop;
    struct {
        SGIVideoFrame *f;
        uint64_t seq;
        int64_t ns;             /* virtual clock when the board sent it */
    } queue[SINK_QUEUE];
    unsigned head, count;
    SGIVideoFormat fmt;         /* of the header; valid once header is set */
    bool header, failed, idx_failed, stuck;
    SGIVideoFrame *last;        /* the last full frame; writer thread only */

    uint64_t frames, dropped, written, repeated;
};

static bool sink_write(SGIVideoFileSink *s, const void *buf, size_t len)
{
    if (qemu_write_full(s->fd, buf, len) == len) {
        return true;
    }
    if (!s->failed) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_VIDEO_FILE_SINK
                      ": cannot write %s: %s; later frames are dropped\n",
                      s->path, strerror(errno));
        s->failed = true;
    }
    return false;
}

/* A failed index is logged once and no longer used; the Y4M file goes on. */
static bool sink_index(SGIVideoFileSink *s, uint64_t seq, int64_t ns,
                       char kind)
{
    g_autofree char *line = g_strdup_printf("%" PRIu64 " %" PRId64 " %c\n",
                                            seq, ns, kind);

    if (qemu_write_full(s->idx_fd, line, strlen(line)) == strlen(line)) {
        return true;
    }
    qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_VIDEO_FILE_SINK
                  ": cannot write %s: %s; the index stops here\n",
                  s->idx_path, strerror(errno));
    s->idx_failed = true;
    return false;
}

static bool sink_indexing(const SGIVideoFileSink *s)
{
    return s->idx_fd >= 0 && !s->idx_failed;
}

static bool sink_same(const SGIVideoFrame *a, const SGIVideoFrame *b)
{
    return a && !memcmp(a->y, b->y, (size_t)a->fmt.width * a->fmt.height * 2 *
                        sizeof(uint16_t));
}

typedef enum { SINK_LOST, SINK_FULL, SINK_REPEAT } SinkResult;

/*
 * Write a frame; in repeat=index one equal to the last full frame is only
 * indexed. *fp is cleared when the sink keeps the frame as the last.
 */
static SinkResult sink_write_frame(SGIVideoFileSink *s, SGIVideoFrame **fp,
                                   uint64_t seq, int64_t ns)
{
    SGIVideoFrame *f = *fp;
    g_autofree uint8_t *buf = NULL;
    size_t len;

    if (s->failed) {
        return SINK_LOST;
    }
    if (!s->header) {
        g_autofree char *h = sgi_y4m_header(&f->fmt);

        s->fmt = f->fmt;
        s->header = true;
        if (!sink_write(s, h, strlen(h))) {
            return SINK_LOST;
        }
    } else if (memcmp(&s->fmt, &f->fmt, sizeof(s->fmt))) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_VIDEO_FILE_SINK
                      ": frame format changed mid-stream, frame dropped\n");
        return SINK_LOST;
    }
    if (sink_indexing(s) && sink_same(s->last, f)) {
        return sink_index(s, seq, ns, 'R') ? SINK_REPEAT : SINK_LOST;
    }
    buf = g_malloc(6 + sgi_video_frame_bytes(&f->fmt));
    len = sgi_y4m_frame_put(f, buf);
    if (!sink_write(s, buf, len)) {
        return SINK_LOST;
    }
    if (sink_indexing(s)) {
        sink_index(s, seq, ns, 'W');
        sgi_video_frame_free(s->last);
        s->last = f;
        *fp = NULL;
    }
    return SINK_FULL;
}

static void *sink_thread(void *opaque)
{
    SGIVideoFileSink *s = opaque;

    qemu_mutex_lock(&s->lock);
    for (;;) {
        SGIVideoFrame *f;
        uint64_t seq;
        int64_t ns;
        SinkResult res;

        while (!s->count && !s->stop) {
            qemu_cond_wait(&s->wake, &s->lock);
        }
        if (!s->count) {
            break;
        }
        f = s->queue[s->head].f;
        seq = s->queue[s->head].seq;
        ns = s->queue[s->head].ns;
        qemu_mutex_unlock(&s->lock);
        res = sink_write_frame(s, &f, seq, ns);
        sgi_video_frame_free(f);
        qemu_mutex_lock(&s->lock);
        s->head = (s->head + 1) % SINK_QUEUE;
        s->count--;
        s->stuck = false;
        if (res == SINK_LOST) {
            s->dropped++;
        } else {
            s->written++;
            s->repeated += res == SINK_REPEAT;
        }
        qemu_cond_broadcast(&s->wake);
    }
    qemu_mutex_unlock(&s->lock);
    return NULL;
}

/*
 * Realtime drops a frame when the writer is behind and counts it. Under
 * icount, or lockstep, the board waits for room, for a bounded time.
 */
static void sink_put_frame(Object *obj, const SGIVideoFrame *f)
{
    SGIVideoFileSink *s = SGI_VIDEO_FILE_SINK(obj);
    int64_t deadline = qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + SINK_WAIT_MS;
    int64_t ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t seq;

    qemu_mutex_lock(&s->lock);
    seq = s->frames++;
    /* After one timeout the writer is stuck until it next finishes a frame. */
    while (s->count == SINK_QUEUE && !s->stuck &&
           (s->lockstep || icount_enabled())) {
        int64_t left = deadline - qemu_clock_get_ms(QEMU_CLOCK_REALTIME);

        if (left <= 0 || !qemu_cond_timedwait(&s->wake, &s->lock, left)) {
            qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_VIDEO_FILE_SINK
                          ": writer stuck for %d s, frame dropped\n",
                          SINK_WAIT_MS / 1000);
            s->stuck = true;
            break;
        }
    }
    if (s->count == SINK_QUEUE) {
        s->dropped++;
    } else {
        unsigned at = (s->head + s->count++) % SINK_QUEUE;

        s->queue[at].f = sgi_video_frame_dup(f);
        s->queue[at].seq = seq;
        s->queue[at].ns = ns;
        qemu_cond_broadcast(&s->wake);
    }
    qemu_mutex_unlock(&s->lock);
}

static void sink_realize(DeviceState *dev, Error **errp)
{
    SGIVideoFileSink *s = SGI_VIDEO_FILE_SINK(dev);

    if (!s->path) {
        error_setg(errp, "sgi-video-file-sink needs a path");
        return;
    }
    if (s->repeat && strcmp(s->repeat, "full") && strcmp(s->repeat, "index")) {
        error_setg(errp, "repeat must be full or index");
        return;
    }
    s->fd = qemu_create(s->path, O_WRONLY | O_TRUNC | O_BINARY, 0666, errp);
    if (s->fd < 0) {
        return;
    }
    if (s->repeat && !strcmp(s->repeat, "index")) {
        s->idx_path = g_strdup_printf("%s.idx", s->path);
        s->idx_fd = qemu_create(s->idx_path, O_WRONLY | O_TRUNC | O_BINARY,
                                0666, errp);
        if (s->idx_fd < 0) {
            close(s->fd);
            s->fd = -1;
            g_free(s->idx_path);
            s->idx_path = NULL;
            return;
        }
    }
    qemu_mutex_init(&s->lock);
    qemu_cond_init(&s->wake);
    qemu_thread_create(&s->thread, "sgi-video-sink", sink_thread, s,
                       QEMU_THREAD_JOINABLE);
    s->started = true;
}

static void sink_init(Object *obj)
{
    SGIVideoFileSink *s = SGI_VIDEO_FILE_SINK(obj);

    s->fd = s->idx_fd = -1;
    object_property_add_uint64_ptr(obj, "frames", &s->frames,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "dropped", &s->dropped,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "written", &s->written,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "repeated", &s->repeated,
                                   OBJ_PROP_FLAG_READ);
}

static void sink_unrealize(DeviceState *dev)
{
    SGIVideoFileSink *s = SGI_VIDEO_FILE_SINK(dev);

    if (s->started) {
        qemu_mutex_lock(&s->lock);
        s->stop = true;
        qemu_cond_broadcast(&s->wake);
        qemu_mutex_unlock(&s->lock);
        qemu_thread_join(&s->thread);
        qemu_cond_destroy(&s->wake);
        qemu_mutex_destroy(&s->lock);
        s->started = false;
    }
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    if (s->idx_fd >= 0) {
        close(s->idx_fd);
        s->idx_fd = -1;
    }
    sgi_video_frame_free(s->last);
    s->last = NULL;
    g_free(s->idx_path);
    s->idx_path = NULL;
}

static const Property sink_properties[] = {
    DEFINE_PROP_STRING("path", SGIVideoFileSink, path),
    DEFINE_PROP_STRING("repeat", SGIVideoFileSink, repeat),
    DEFINE_PROP_BOOL("lockstep", SGIVideoFileSink, lockstep, false),
};

static void sink_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    SGIVideoSinkClass *sc = SGI_VIDEO_SINK_CLASS(oc);

    dc->realize = sink_realize;
    dc->unrealize = sink_unrealize;
    dc->user_creatable = true;
    dc->desc = "SGI video file sink (Y4M)";
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
    device_class_set_props(dc, sink_properties);
    sc->put_frame = sink_put_frame;
}

static const TypeInfo video_file_types[] = {
    {
        .name = TYPE_SGI_VIDEO_SINK,
        .parent = TYPE_INTERFACE,
        .class_size = sizeof(SGIVideoSinkClass),
    },
    {
        .name = TYPE_SGI_VIDEO_FILE_SINK,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(SGIVideoFileSink),
        .instance_init = sink_init,
        .class_init = sink_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_SGI_VIDEO_SINK },
            { }
        },
    },
};

DEFINE_TYPES(video_file_types)
