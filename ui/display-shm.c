/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The display-shm device: display protocol version 4 over a socket, produced
 * by origami-display-producer (include/origami_display_producer.h). This file
 * owns the QOM device, the heads sources register, the wake handler and the
 * input that reaches the guest; the protocol is the crate's.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/atomic.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/qdev-properties.h"
#include "system/runstate.h"
#include "system/system.h"
#include "ui/input.h"
#include "ui/display-shm-glue.h"
#include "ui/display-shm-proto.h"
#include "trace.h"

#define CONSOLE_SCAN 256
#define HEADS_SPARE 8
#define HEADS_MAX 511
#define VIEWERS_MAX 8

struct DisplayShm {
    DeviceState parent_obj;
    int32_t listen_fd_prop;
    char *path;
    uint32_t max_viewers;
    uint32_t head_capacity;
    char *allow_uid;
    char *vulkan;
    char *udmabuf;
    char *steering;
    uint64_t max_head_bytes;
    uint32_t max_sets;
    uint64_t max_retained;
    char *retire;
    char *shm_prefix;
    bool x_test;
    char *gpu_buffers_fault;
    uint32_t gpu_buffers_fault_after;
    uint32_t x_test_compose;    /* test heads: 0 draws, 1 refuses, 2 fails */

    OdpProducer *odp;
    QemuMutex odp_lock;         /* odp is valid while this is held */
    bool exiting;               /* the process is quitting */
    bool ready;
    Notifier done;
    Notifier exit;
    Notifier leds;
    VMChangeStateEntry *vm_entry;
    uint32_t echo_seq;          /* input events injected */
    DShmHead *heads[HEADS_MAX];     /* by the producer's head number */
    unsigned n_sourceless;          /* heads with no console so far */
};

bool dshm_producer_present;
static DisplayShm *the_display;
/* Sources come up before the device is done and wait here to be adopted. */
static GPtrArray *registered;

static const InputButton button_map[] = {
    INPUT_BUTTON_LEFT, INPUT_BUTTON_MIDDLE, INPUT_BUTTON_RIGHT,
    INPUT_BUTTON_WHEEL_UP, INPUT_BUTTON_WHEEL_DOWN, INPUT_BUTTON_SIDE,
    INPUT_BUTTON_EXTRA, INPUT_BUTTON_WHEEL_LEFT, INPUT_BUTTON_WHEEL_RIGHT,
};

/* ---- Host callbacks ---------------------------------------------------- */

static void host_log(void *opaque, uint32_t level, const char *text)
{
    if (level == ODP_LOG_WARN) {
        warn_report("display-shm: %s", text);
    } else {
        info_report("display-shm: %s", text);
    }
}

static void host_trace(void *opaque, uint32_t viewer, uint32_t head,
                       uint32_t kind, uint32_t reason)
{
    trace_display_shm_path(viewer, head, kind, reason);
}

static void host_input(void *opaque, uint32_t head, const OdpInputEvent *ev)
{
    DisplayShm *d = opaque;
    DShmHead *h = head < HEADS_MAX ? d->heads[head] : NULL;

    if (ev->kind == ODP_INPUT_SYNC) {
        qemu_input_event_sync();
        return;
    }
    if (!h) {
        return;
    }
    /* A head with no console sends NULL, which the input layer accepts. */
    switch (ev->kind) {
    case ODP_INPUT_KEY: {
        QemuInputEvent evt = {
            .type = INPUT_EVENT_KIND_KEY,
            .key = { .key = ev->code, .down = ev->down },
        };

        qemu_input_event_send(h->con, &evt);
        break;
    }
    case ODP_INPUT_BUTTON:
        if (ev->code >= ARRAY_SIZE(button_map)) {
            return;
        }
        qemu_input_queue_btn(h->con, button_map[ev->code], ev->down);
        break;
    case ODP_INPUT_REL:
        if (ev->x) {
            qemu_input_queue_rel(h->con, INPUT_AXIS_X, ev->x);
        }
        if (ev->y) {
            qemu_input_queue_rel(h->con, INPUT_AXIS_Y, ev->y);
        }
        break;
    case ODP_INPUT_ABS:
        if (!h->width || !h->height) {
            return;
        }
        qemu_input_queue_abs(h->con, INPUT_AXIS_X,
                             MAX(0, MIN(ev->x, (int)h->width - 1)),
                             0, h->width);
        qemu_input_queue_abs(h->con, INPUT_AXIS_Y,
                             MAX(0, MIN(ev->y, (int)h->height - 1)),
                             0, h->height);
        break;
    default:
        return;
    }
    qatomic_set(&d->echo_seq, d->echo_seq + 1);
}

static uint64_t host_guest_ns(void *opaque)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void host_stimulus(void *opaque, uint32_t head, uint32_t kind,
                          uint64_t seed, uint32_t step, uint32_t arg)
{
    dshm_test_stimulus(opaque, head, kind, seed, step, arg);
}

static void host_delay_next_mark(void *opaque, uint32_t head, uint32_t micros)
{
    dshm_test_delay_next_mark(head, micros);
}

static const OdpHostOps host_ops = {
    .size = sizeof(OdpHostOps),
    .log = host_log,
    .input = host_input,
    .trace = host_trace,
    .guest_ns = host_guest_ns,
    .stimulus = host_stimulus,
    .delay_next_mark = host_delay_next_mark,
};

uint32_t dshm_test_compose_mode(DisplayShm *d)
{
    return qatomic_read(&d->x_test_compose);
}

static void wake_ready(void *opaque)
{
    DisplayShm *d = opaque;

    odp_dispatch(d->odp);
}

/* ---- Sampling ---------------------------------------------------------- */

static void head_publish(DShmHead *h, DShmResolveRow resolve,
                         DShmResolveRow10 resolve10, void *opaque)
{
    if (h->deferred) {
        h->deferred = false;
        odp_sample_resume(h->oh, resolve, resolve10, opaque);
    } else {
        odp_sample(h->oh, resolve, resolve10, opaque);
    }
    h->sample_ended = true;
}

static void head_run_sample(DShmHead *h)
{
    h->in_sample = true;
    h->sample_ended = false;
    if (h->ops && h->ops->sample && h->width) {
        h->ops->sample(h->opaque);
    }
    h->in_sample = false;
    /* A sample the source never ended still completes, as no change. */
    if (h->oh && !h->sample_ended && !h->deferred) {
        head_publish(h, NULL, NULL, NULL);
    }
}

/* The producer wants a picture of the head: sample it now. */
static void head_sample(void *opaque)
{
    DShmHead *h = opaque;

    if (!h->in_sample && !h->deferred) {
        head_run_sample(h);
    }
}

/* The source's marks wait for its next retrace while the machine runs. */
static bool head_retrace_armed(void *opaque)
{
    DShmHead *h = opaque;

    return h->ops && h->ops->retrace_armed && runstate_is_running() &&
           h->ops->retrace_armed(h->opaque);
}

void dshm_head_retrace(DShmHead *h)
{
    if (h && h->oh) {
        odp_head_retrace(h->oh);
    }
}

void dshm_head_retrace_stopped(DShmHead *h)
{
    dshm_head_retrace(h);
}

static void run_state_change(void *opaque, bool running, RunState state)
{
    DisplayShm *d = opaque;

    if (running) {
        return;
    }
    /* A sample waiting for a retrace the stopped guest will not raise. */
    for (unsigned i = 0; i < HEADS_MAX; i++) {
        dshm_head_retrace(d->heads[i]);
    }
}

void dshm_head_changed(DShmHead *h, int first, int count)
{
    int last = MIN(first + count, (int)h->height);

    first = MAX(first, 0);
    if (h->changed && first < last) {
        bitmap_set(h->changed, first, last - first);
    }
}

static void copy_row(void *opaque, unsigned y, uint32_t *dst)
{
    DShmHead *h = opaque;

    memcpy(dst, (uint8_t *)h->ref + (size_t)y * h->ref_stride,
           (size_t)h->width * 4);
}

void dshm_head_sample_end(DShmHead *h)
{
    unsigned long first, end;

    if (!h || !h->oh) {
        return;
    }
    if (h->ref && h->changed) {
        for (first = find_first_bit(h->changed, h->height); first < h->height;
             first = find_next_bit(h->changed, h->height, end)) {
            end = find_next_zero_bit(h->changed, h->height, first);
            odp_head_mark(h->oh, first, end - first);
        }
        bitmap_zero(h->changed, h->height);
    }
    head_publish(h, h->ref ? copy_row : NULL, NULL, h);
}

/*
 * A deferred sample is begun at once, so the producer times it from its
 * start, and takes the lines the source has marked by now.
 */
void dshm_head_sample_defer(DShmHead *h)
{
    if (h && h->oh && h->in_sample && !h->deferred) {
        h->deferred = true;
        odp_sample_defer(h->oh);
    }
}

void dshm_head_sample_resume(DShmHead *h, void (*finish)(void *opaque),
                             void *opaque)
{
    if (!h || !h->deferred) {
        return;
    }
    h->in_sample = true;
    h->sample_ended = false;
    finish(opaque);
    h->in_sample = false;
    if (h->oh && !h->sample_ended) {
        head_publish(h, h->ref ? copy_row : NULL, NULL, h);
    }
}

/* Any thread; head_unpublish waits for the marks in flight. */
static void head_mark_any(DShmHead *h, uint32_t first, uint32_t count)
{
    OdpHead *oh;

    qatomic_inc(&h->marking);
    smp_mb__after_rmw();
    oh = qatomic_read(&h->oh);
    if (oh) {
        odp_head_mark(oh, first, count);
    }
    qatomic_dec(&h->marking);
}

void dshm_head_mark(DShmHead *h, int first, int count)
{
    if (h && first >= 0 && count > 0) {
        head_mark_any(h, first, count);
    }
}

/* Any thread; the producer takes the marks at the next sample or retrace. */
void dshm_head_marked(DShmHead *h)
{
    if (h) {
        head_mark_any(h, 0, 0);
    }
}

void dshm_head_sample_marks(DShmHead *h, DShmResolveRow resolve, void *opaque)
{
    if (h && h->oh) {
        head_publish(h, resolve, NULL, opaque);
    }
}

void dshm_head_sample_marks_wide(DShmHead *h, DShmResolveRow resolve,
                                 DShmResolveRow10 resolve10, void *opaque)
{
    if (h && h->oh) {
        head_publish(h, resolve, resolve10, opaque);
    }
}

/* ---- Modes ------------------------------------------------------------- */

static bool dim_ok(uint32_t width, uint32_t height)
{
    if (width > 16384 || height > 16384) {
        warn_report_once("display-shm: a %ux%u mode is past 16384; "
                         "not published", width, height);
        return false;
    }
    return true;
}

static void head_apply_mode(DShmHead *h)
{
    if (!h->oh) {
        return;
    }
    g_free(h->changed);
    h->changed = bitmap_new(MAX(h->height, 1));
    odp_head_set_mode(h->oh, h->width, h->height, h->mhz,
                      h->wide ? ODP_MODE_WIDE : 0);
    if (h->height) {
        odp_head_mark(h->oh, 0, h->height);
    }
}

void dshm_head_set_mode(DShmHead *h, uint32_t width, uint32_t height,
                        uint32_t refresh_mhz, uint32_t *ref, size_t stride)
{
    if (!h) {
        return;
    }
    if (!width || !height || !ref || !dim_ok(width, height)) {
        width = height = 0;
        ref = NULL;
    }
    h->width = width;
    h->height = height;
    h->mhz = refresh_mhz;
    h->ref = ref;
    h->ref_stride = stride;
    head_apply_mode(h);
}

void dshm_head_set_mode_owned(DShmHead *h, uint32_t width, uint32_t height,
                              uint32_t refresh_mhz)
{
    if (!h) {
        return;
    }
    if (!dim_ok(width, height)) {
        width = height = 0;
    }
    h->width = width;
    h->height = height;
    h->mhz = refresh_mhz;
    h->ref = NULL;
    head_apply_mode(h);
}

/* ---- Cursor, steering, 10 bits and board GPU images -------------------- */

void dshm_head_cursor_move(DShmHead *h, int x, int y, bool on)
{
    if (h && h->oh) {
        odp_head_cursor_move(h->oh, x, y, on);
    }
}

void dshm_head_cursor_define(DShmHead *h, QEMUCursor *c)
{
    if (h && h->oh) {
        odp_head_cursor_define(h->oh, c ? c->width : 0, c ? c->height : 0,
                               c ? c->hot_x : 0, c ? c->hot_y : 0,
                               c ? c->data : NULL);
    }
}

bool dshm_head_guest_cursor(DShmHead *h, unsigned kind, int x, int y)
{
    if (h && h->oh) {
        odp_head_guest_cursor(h->oh, kind, x, y);
        return true;
    }
    return false;
}

void dshm_dcl_mouse_set(DisplayChangeListener *dcl, int x, int y, bool on)
{
    dshm_head_cursor_move(container_of(dcl, DShmHead, dcl), x, y, on);
}

void dshm_dcl_cursor_define(DisplayChangeListener *dcl, QEMUCursor *c)
{
    dshm_head_cursor_define(container_of(dcl, DShmHead, dcl), c);
}

const DisplayChangeListenerOps dshm_head_dcl_ops = {
    .dpy_name = "display-shm",
    .dpy_mouse_set = dshm_dcl_mouse_set,
    .dpy_cursor_define = dshm_dcl_cursor_define,
};

/* The pointer mode the console's current input device gives. */
static uint32_t head_pointer_mode(DShmHead *h)
{
    if (h->con && qemu_input_is_absolute(h->con)) {
        return DSHM_POINTER_ABSOLUTE;
    }
    return h->steerable ? DSHM_POINTER_STEERED : DSHM_POINTER_RELATIVE;
}

/* A tablet or vmmouse turning on, or off, after the head is published. */
static void head_mode_changed(Notifier *n, void *data)
{
    DShmHead *h = container_of(n, DShmHead, mode_notifier);
    uint32_t mode = head_pointer_mode(h);

    if (h->oh && mode != h->pointer_mode) {
        h->pointer_mode = mode;
        odp_head_set_pointer_mode(h->oh, mode);
    }
}

void dshm_head_set_steerable(DShmHead *h, bool steerable)
{
    if (h) {
        h->steerable = steerable;
        if (h->oh) {
            odp_head_set_steerable(h->oh, steerable);
        }
    }
}

void dshm_head_set_cursor_embedded(DShmHead *h, bool embedded)
{
    if (h) {
        h->cursor_embedded = embedded;
        if (h->oh) {
            odp_head_set_cursor_embedded(h->oh, embedded);
        }
    }
}

void dshm_head_set_wide(DShmHead *h, bool wide)
{
    if (h) {
        h->wide = wide;
        if (h->oh) {
            odp_head_set_wide(h->oh, wide);
        }
    }
}

/* The head's GPU state: what the board can do now, as the producer sees it. */
static void head_apply_gpu(DShmHead *h)
{
    uint32_t state = ODP_GPU_NONE;

    if (h->gpu) {
        state = !h->lend ? ODP_GPU_UNUSABLE :
                h->gpu_ready ? ODP_GPU_READY : ODP_GPU_OPENING;
    }
    if (h->oh && state != h->gpu_sent) {
        h->gpu_sent = state;
        odp_head_set_gpu(h->oh, state);
    }
}

static void head_free_images(DShmHead *h)
{
    /* At exit the board's release frees them, and the GPU may be closed. */
    bool board = h->gpu && !(h->d && h->d->exiting);

    while (h->images && h->images->len) {
        uint32_t id = g_array_index(h->images, uint32_t, h->images->len - 1);

        g_array_set_size(h->images, h->images->len - 1);
        if (board) {
            h->gpu->slot_free(h->opaque, id);
        }
    }
}

void dshm_head_set_gpu(DShmHead *h, const DShmGpuOps *ops)
{
    if (!h) {
        return;
    }
    if (h->gpu && !ops) {
        head_free_images(h);
    }
    h->gpu = ops;
    h->gpu_ready = ops && (!ops->ready || ops->ready(h->opaque));
    head_apply_gpu(h);
}

void dshm_head_set_lend(DShmHead *h, bool lend)
{
    if (h) {
        h->lend = lend;
        head_apply_gpu(h);
    }
}

void dshm_head_gpu_ready(DShmHead *h)
{
    if (h && h->gpu) {
        h->gpu_ready = true;
        head_apply_gpu(h);
    }
}

void dshm_set_gpu_adapter(const DisplayShmGpuAdapter *adapter)
{
    OdpAdapter a = { .size = sizeof(a) };

    if (!the_display || !the_display->odp || !adapter) {
        return;
    }
    memcpy(a.device_uuid, adapter->device_uuid, sizeof(a.device_uuid));
    memcpy(a.driver_uuid, adapter->driver_uuid, sizeof(a.driver_uuid));
    a.render_major = adapter->render_major;
    a.render_minor = adapter->render_minor;
    a.luid = adapter->luid;
    odp_set_gpu_adapter(the_display->odp, &a);
}

/* The frame goes stale while no viewer reads it, so mark it whole on return. */
bool dshm_head_cpu_wanted(DShmHead *h)
{
    bool wanted;

    if (!h || !h->oh) {
        return true;
    }
    wanted = odp_head_cpu_wanted(h->oh);
    if (wanted && h->cpu_idle && h->height) {
        odp_head_mark(h->oh, 0, h->height);
    }
    h->cpu_idle = !wanted;
    return wanted;
}

bool dshm_head_gpu_wanted(DShmHead *h)
{
    return h && h->images && h->images->len;
}

/*
 * image_new: what the board lent, as the crate takes it. The crate names every
 * board image XRGB8888; an IOSurface's BGRA is the same bytes.
 */
static bool slot_image(const DisplayShmGpuSlot *slot, OdpImage *out)
{
    OdpImage im = { .size = sizeof(im), .width = slot->width,
                    .height = slot->height, .stride = slot->stride,
                    .fourcc = slot->kind == DSHM_GPU_IOSURFACE ?
                              DSHM_FOURCC_XR24 : slot->fourcc,
                    .modifier = slot->modifier,
                    .adapter_luid = slot->adapter_luid };

    switch (slot->kind) {
    case DSHM_GPU_DMABUF:
        im.handle = (OdpHandle) { .type = ODP_HANDLE_FD,
                                  .u.fd = slot->handle };
        break;
    case DSHM_GPU_WIN32:
        im.handle = (OdpHandle) { .type = ODP_HANDLE_WIN32,
                                  .u.win32 = (void *)(intptr_t)slot->handle };
        if (slot->fence > 0) {
            im.fence = (OdpHandle) { .type = ODP_HANDLE_WIN32,
                                     .u.win32 = (void *)(intptr_t)slot->fence };
        }
        break;
    case DSHM_GPU_IOSURFACE:
        im.handle = (OdpHandle) { .type = ODP_HANDLE_MACH,
                                  .u.mach_port = slot->handle };
        break;
    default:
        return false;
    }
    *out = im;
    return true;
}

/* The crate checks the handle's kind against the one it asked for. */
static bool head_image_new(void *opaque, uint32_t id, uint32_t kind,
                           uint32_t width, uint32_t height, OdpImage *out,
                           const char **why)
{
    DShmHead *h = opaque;
    DisplayShmGpuSlot slot;

    if (!h->gpu || !h->gpu->slot_new(h->opaque, id, width, height, &slot)) {
        *why = "the board made no image";
        return false;
    }
    if (!slot_image(&slot, out)) {
        h->gpu->slot_free(h->opaque, id);
        *why = "the board made an image of no known kind";
        return false;
    }
    g_array_append_val(h->images, id);
    return true;
}

static void head_image_free(void *opaque, uint32_t id)
{
    DShmHead *h = opaque;

    for (guint i = 0; h->gpu && i < h->images->len; i++) {
        if (g_array_index(h->images, uint32_t, i) == id) {
            g_array_remove_index_fast(h->images, i);
            h->gpu->slot_free(h->opaque, id);
            return;
        }
    }
}

typedef struct HeadCompose {
    DisplayShm *d;
    uint64_t token;
    char label[32];
} HeadCompose;

/* Any thread: the board finished, whole or not. */
static void head_compose_done(HeadCompose *c, uint32_t result, const char *why)
{
    if (result == ODP_COMPOSE_FAILED) {
        warn_report("display-shm: %s: %s", c->label, why);
    }
    qemu_mutex_lock(&c->d->odp_lock);
    if (c->d->odp) {
        odp_compose_done(c->d->odp, c->token, result, why);
    }
    qemu_mutex_unlock(&c->d->odp_lock);
    g_free(c);
}

static void head_compose_board_done(void *opaque, bool ok)
{
    head_compose_done(opaque, ok ? ODP_COMPOSE_OK : ODP_COMPOSE_FAILED,
                      ok ? NULL : "the board's compose failed");
}

static bool head_compose(void *opaque, uint32_t id, uint64_t token)
{
    DShmHead *h = opaque;
    HeadCompose *c;

    if (!h->gpu) {
        return false;
    }
    c = g_new(HeadCompose, 1);
    *c = (HeadCompose) { .d = h->d, .token = token };
    snprintf(c->label, sizeof(c->label), "%s", h->label);
    switch (h->gpu->compose(h->opaque, id, head_compose_board_done, c)) {
    case DSHM_COMPOSE_QUEUED:
        break;
    case DSHM_COMPOSE_RESIZING:
        head_compose_done(c, ODP_COMPOSE_REFUSED, NULL);
        break;
    default:
        head_compose_done(c, ODP_COMPOSE_FAILED, "the board cannot compose");
        break;
    }
    return true;
}

/* ---- Heads ------------------------------------------------------------- */

DShmHead *dshm_head_new(DisplayShm *d, QemuConsole *con,
                        const DShmSourceOps *ops, void *opaque,
                        const char *label)
{
    DShmHead *h = g_new0(DShmHead, 1);

    h->idx = UINT_MAX;
    h->lend = true;
    h->images = g_array_new(false, false, sizeof(uint32_t));
    h->d = d;
    h->con = con;
    h->ops = ops;
    h->opaque = opaque;
    snprintf(h->label, sizeof(h->label), "%s", label ? label : "");
    h->dcl.update_interval = GUI_REFRESH_INTERVAL_IDLE;
    return h;
}

static void head_announce_bh(void *opaque)
{
    DShmHead *h = opaque;

    h->announce_pending = false;
    if (h->removed) {
        g_array_free(h->images, true);
            g_free(h);
        return;
    }
    dshm_head_announce(h);
}

DShmHead *dshm_head_add(QemuConsole *con, const DShmSourceOps *ops,
                        void *opaque, const char *label)
{
    DisplayShm *d = the_display && the_display->ready ? the_display : NULL;
    DShmHead *h = dshm_head_new(d, con, ops, opaque, label);

    if (d) {
        /* The source says whether it is steerable only after this returns. */
        h->announce_pending = true;
        aio_bh_schedule_oneshot(qemu_get_aio_context(), head_announce_bh, h);
    } else {
        if (!registered) {
            registered = g_ptr_array_new();
        }
        g_ptr_array_add(registered, h);
    }
    return h;
}

/* The head gets its producer, its number and its viewers. */
void dshm_head_announce(DShmHead *h)
{
    DisplayShm *d = h->d;
    OdpHeadSpec spec = {
        .size = sizeof(spec),
        .width = h->width,
        .height = h->height,
        .refresh_mhz = h->mhz,
        .flags = (h->unsupported ? ODP_HEAD_UNSUPPORTED : 0) |
                 (h->fresh ? ODP_HEAD_FRESH : 0),
        .label = h->label,
    };
    const OdpHeadOps ops = {
        .size = sizeof(ops),
        .sample = head_sample,
        .retrace_armed = head_retrace_armed,
        .image_new = head_image_new,
        .image_free = head_image_free,
        .compose = head_compose,
    };

    if (h->idx != UINT_MAX) {
        return;
    }
    h->pointer_mode = spec.pointer_mode = head_pointer_mode(h);
    spec.source_index = h->con ? qemu_console_get_index(h->con) :
                                 d->n_sourceless++;
    h->oh = odp_head_add(d->odp, &spec, &ops, h);
    if (!h->oh) {
        warn_report("display-shm: %s is not published (set a larger heads=)",
                    h->label);
        return;
    }
    h->idx = odp_head_index(h->oh);
    d->heads[h->idx] = h;
    h->mode_notifier.notify = head_mode_changed;
    qemu_add_mouse_mode_change_notifier(&h->mode_notifier);
    h->mode_on = true;
    h->changed = bitmap_new(MAX(h->height, 1));
    if (h->steerable) {
        odp_head_set_steerable(h->oh, true);
    }
    if (h->cursor_embedded) {
        odp_head_set_cursor_embedded(h->oh, true);
    }
    if (h->wide) {
        odp_head_set_wide(h->oh, true);
    }
    head_apply_gpu(h);
    if (h->con && !h->dcl_on) {
        h->dcl_on = true;
        qemu_console_register_listener(h->con, &h->dcl,
                                       h->dcl_ops ? h->dcl_ops :
                                                    &dshm_head_dcl_ops);
    }
    if (h->height) {
        odp_head_mark(h->oh, 0, h->height);
    }
}

static void head_unpublish(DShmHead *h)
{
    if (h->dcl_on) {
        qemu_console_unregister_listener(&h->dcl);
        h->dcl_on = false;
    }
    if (h->mode_on) {
        qemu_remove_mouse_mode_change_notifier(&h->mode_notifier);
        h->mode_on = false;
    }
    if (h->oh) {
        OdpHead *oh = h->oh;

        qatomic_set(&h->oh, NULL);
        smp_mb();
        while (qatomic_read(&h->marking)) {
            g_usleep(10);
        }
        odp_head_remove(oh);
    }
    /* The producer does not call image_free for a head once it is removed. */
    head_free_images(h);
}

void dshm_head_remove(DShmHead *h)
{
    if (!h) {
        return;
    }
    if (registered) {
        g_ptr_array_remove(registered, h);
    }
    if (h->announce_pending) {
        h->ops = NULL;
        h->removed = true;
        return;
    }
    if (h->d) {
        head_unpublish(h);
        if (h->idx != UINT_MAX) {
            h->d->heads[h->idx] = NULL;
        }
    }
    g_array_free(h->images, true);
    g_free(h->changed);
    g_free(h);
}

/* ---- The object -------------------------------------------------------- */

static unsigned parse_uids(const char *list, uint32_t **out)
{
    g_auto(GStrv) ids = g_strsplit(list ? list : "", ",", -1);
    unsigned n = 0;

    *out = g_new0(uint32_t, g_strv_length(ids) + 1);
    for (unsigned i = 0; ids[i]; i++) {
        if (*ids[i]) {
            (*out)[n++] = g_ascii_strtoull(ids[i], NULL, 10);
        }
    }
    return n;
}

static uint32_t fault_kind(const char *name)
{
    static const char *const names[] = {
        "none", "allocate", "fill", "carriage", "unusable",
    };

    for (unsigned i = 0; i < ARRAY_SIZE(names); i++) {
        if (!strcmp(name, names[i])) {
            return i;
        }
    }
    return UINT32_MAX;
}

static void leds_changed(Notifier *n, void *data)
{
    DisplayShm *d = container_of(n, DisplayShm, leds);

    odp_set_leds(d->odp, qemu_input_get_leds_mask(NULL));
}

static void display_shm_done(Notifier *n, void *data)
{
    DisplayShm *d = container_of(n, DisplayShm, done);
    OdpConfig cfg = { .size = sizeof(cfg) };
    g_autofree uint32_t *uids = NULL;
    unsigned ncons = 0, n_pre = registered ? registered->len : 0;
    char *err = NULL;
    QemuConsole *con;

    for (unsigned i = 0; i < CONSOLE_SCAN; i++) {
        con = qemu_console_lookup_by_index(i);
        ncons = con ? i + 1 : ncons;
    }
    cfg.path = d->path && *d->path ? d->path : NULL;
    cfg.listen_fd = d->listen_fd_prop;
    cfg.max_viewers = d->max_viewers;
    cfg.heads = d->head_capacity ? d->head_capacity :
                ncons + n_pre + (d->x_test ? 4 : 0) + HEADS_SPARE;
    cfg.heads = MIN(cfg.heads, HEADS_MAX);
    cfg.max_sets_per_head = d->max_sets;
    cfg.max_head_bytes = d->max_head_bytes;
    cfg.max_retained_bytes = d->max_retained;
    cfg.n_allow_uids = parse_uids(d->allow_uid, &uids);
    cfg.allow_uids = uids;
    /* "on" and "auto" both close the loop on a head that reports its cursor. */
    cfg.steering = strcmp(d->steering, "off") ? 2 : 0;
    cfg.test = d->x_test;
    cfg.fault = fault_kind(d->gpu_buffers_fault);
    cfg.fault_after = d->gpu_buffers_fault_after;
    cfg.shm_prefix = d->shm_prefix && *d->shm_prefix ? d->shm_prefix : NULL;
    d->odp = odp_new(&cfg, &host_ops, d, &err);
    if (!d->odp) {
        error_report("display-shm: %s", err ? err : "cannot start");
        odp_string_free(err);
        exit(1);
    }
    d->ready = true;
#ifdef _WIN32
    qemu_add_wait_object(odp_wake_event(d->odp), wake_ready, d);
#else
    qemu_set_fd_handler(odp_wake_fd(d->odp), wake_ready, NULL, d);
#endif

    /* The test head is head 0, where the conformance suite looks for it. */
    if (d->x_test) {
        dshm_test_head_add(d);
    }
    /* Heads in console order: a registered source, a 2D device, or neither. */
    for (unsigned i = 0; i < ncons; i++) {
        QemuConsole *c = qemu_console_lookup_by_index(i);
        bool taken = false;

        if (!c || !qemu_console_is_graphic(c)) {
            continue;
        }
        for (unsigned p = 0; registered && p < registered->len; p++) {
            DShmHead *h = g_ptr_array_index(registered, p);

            if (h && h->con == c && h->idx == UINT_MAX) {
                h->d = d;
                dshm_head_announce(h);
                taken = true;
            }
        }
        if (!taken) {
            dshm_surface_attach(d, c);
        }
    }
    for (unsigned p = 0; registered && p < registered->len; p++) {
        DShmHead *h = g_ptr_array_index(registered, p);

        if (h->idx == UINT_MAX && h->d != d) {
            h->d = d;
            dshm_head_announce(h);
        }
    }
    if (registered) {
        g_ptr_array_free(registered, true);
        registered = NULL;
    }
    d->vm_entry = qemu_add_vm_change_state_handler(run_state_change, d);
    d->leds.notify = leds_changed;
    qemu_input_led_notifier_add(&d->leds);
    leds_changed(&d->leds, NULL);
}

static void display_shm_stop(DisplayShm *d)
{
    if (!d->odp) {
        return;
    }
#ifdef _WIN32
    qemu_del_wait_object(odp_wake_event(d->odp), wake_ready, d);
#else
    qemu_set_fd_handler(odp_wake_fd(d->odp), NULL, NULL, NULL);
#endif
    if (d->leds.notify) {
        qemu_input_led_notifier_remove(&d->leds);
        d->leds.notify = NULL;
    }
    dshm_test_stop();
    /* The sources' heads stay for them to remove; the producer does not. */
    for (unsigned i = 0; i < HEADS_MAX; i++) {
        DShmHead *h = d->heads[i];

        if (h) {
            head_unpublish(h);
            h->d = NULL;
        }
    }
    qemu_mutex_lock(&d->odp_lock);
    odp_free(d->odp);
    d->odp = NULL;
    qemu_mutex_unlock(&d->odp_lock);
}

static void display_shm_exit(Notifier *n, void *data)
{
    DisplayShm *d = container_of(n, DisplayShm, exit);

    d->exiting = true;
    display_shm_stop(d);
}

static void display_shm_realize(DeviceState *dev, Error **errp)
{
    DisplayShm *d = DISPLAY_SHM(dev);

    if (HOST_BIG_ENDIAN) {
        error_setg(errp, "display-shm needs a little-endian host");
        return;
    }
    if (the_display) {
        error_setg(errp, "there is one display-shm device");
        return;
    }
    if ((d->vulkan && strcmp(d->vulkan, "off")) ||
        (d->udmabuf && strcmp(d->udmabuf, "off"))) {
        error_setg(errp, "display-shm: vulkan and udmabuf are not "
                   "implemented; leave them out or set them to off");
        return;
    }
    if (d->retire && *d->retire && strcmp(d->retire, "held")) {
        error_setg(errp, "retire-on-disconnect=%s is not implemented",
                   d->retire);
        return;
    }
    if ((d->listen_fd_prop < 0) == (!d->path || !*d->path)) {
        error_setg(errp, "display-shm needs exactly one of fd and path");
        return;
    }
    if (d->max_viewers < 1 || d->max_viewers > VIEWERS_MAX) {
        error_setg(errp, "max-viewers is 1 to %d", VIEWERS_MAX);
        return;
    }
    if (!d->steering) {
        d->steering = g_strdup("auto");
    }
    if (strcmp(d->steering, "off") && strcmp(d->steering, "on") &&
        strcmp(d->steering, "auto")) {
        error_setg(errp, "steering is off, on or auto");
        return;
    }
    if (!d->gpu_buffers_fault) {
        d->gpu_buffers_fault = g_strdup("none");
    }
    if (fault_kind(d->gpu_buffers_fault) == UINT32_MAX) {
        error_setg(errp, "x-gpu-buffers-fault is none, allocate, fill, "
                   "carriage or unusable");
        return;
    }
    the_display = d;
    dshm_producer_present = true;
    d->done.notify = display_shm_done;
    qemu_add_machine_init_done_notifier(&d->done);
    d->exit.notify = display_shm_exit;
    qemu_add_exit_notifier(&d->exit);
}

static void display_shm_unrealize(DeviceState *dev)
{
    DisplayShm *d = DISPLAY_SHM(dev);

    notifier_remove(&d->done);
    notifier_remove(&d->exit);
    if (d->vm_entry) {
        qemu_del_vm_change_state_handler(d->vm_entry);
        d->vm_entry = NULL;
    }
    display_shm_stop(d);
    dshm_producer_present = false;
    the_display = NULL;
}

static const Property display_shm_props[] = {
    DEFINE_PROP_INT32("fd", DisplayShm, listen_fd_prop, -1),
    DEFINE_PROP_STRING("path", DisplayShm, path),
    DEFINE_PROP_UINT32("max-viewers", DisplayShm, max_viewers, 4),
    DEFINE_PROP_UINT32("heads", DisplayShm, head_capacity, 0),
    DEFINE_PROP_STRING("allow-uid", DisplayShm, allow_uid),
    DEFINE_PROP_STRING("vulkan", DisplayShm, vulkan),
    DEFINE_PROP_STRING("udmabuf", DisplayShm, udmabuf),
    DEFINE_PROP_STRING("steering", DisplayShm, steering),
    DEFINE_PROP_SIZE("max-head-bytes", DisplayShm, max_head_bytes,
                     256 * MiB),
    DEFINE_PROP_UINT32("max-sets-per-head", DisplayShm, max_sets, 3),
    DEFINE_PROP_SIZE("max-retained-bytes", DisplayShm, max_retained, 1 * GiB),
    DEFINE_PROP_STRING("retire-on-disconnect", DisplayShm, retire),
    DEFINE_PROP_STRING("shm-prefix", DisplayShm, shm_prefix),
    DEFINE_PROP_BOOL("x-test", DisplayShm, x_test, false),
    DEFINE_PROP_STRING("x-gpu-buffers-fault", DisplayShm, gpu_buffers_fault),
    DEFINE_PROP_UINT32("x-gpu-buffers-fault-after", DisplayShm,
                       gpu_buffers_fault_after, 0),
};

/* Counters a measurement reads over QMP, with no x-test and no viewer. */
typedef enum Counter {
    CTR_FRAMES_SENT,
    CTR_FRAMES_ACKED,
    CTR_FRAMES_REPLACED,
    CTR_GPU_BUFFER_FAILURES,
    CTR_PATH_FALLBACKS,
} Counter;

static void get_counter(Object *obj, Visitor *v, const char *name,
                        void *opaque, Error **errp)
{
    DisplayShm *d = DISPLAY_SHM(obj);
    OdpCounters c = { .size = sizeof(c) };
    uint64_t value = 0;

    if (d->odp) {
        odp_counters(d->odp, &c);
    }
    switch ((Counter)GPOINTER_TO_INT(opaque)) {
    case CTR_FRAMES_SENT:
        value = c.frames_sent;
        break;
    case CTR_FRAMES_ACKED:
        value = c.frames_acked;
        break;
    case CTR_FRAMES_REPLACED:
        value = c.frames_replaced;
        break;
    case CTR_GPU_BUFFER_FAILURES:
        value = c.gpu_buffer_failures;
        break;
    case CTR_PATH_FALLBACKS:
        value = c.path_fallbacks;
        break;
    }
    visit_type_uint64(v, name, &value, errp);
}

static void display_shm_init(Object *obj)
{
    DisplayShm *d = DISPLAY_SHM(obj);
    static const struct {
        const char *name;
        Counter id;
    } counters[] = {
        { "frames-sent", CTR_FRAMES_SENT },
        { "frames-acked", CTR_FRAMES_ACKED },
        { "frames-replaced", CTR_FRAMES_REPLACED },
        { "gpu-buffer-failures", CTR_GPU_BUFFER_FAILURES },
        { "path-fallbacks", CTR_PATH_FALLBACKS },
    };

    qemu_mutex_init(&d->odp_lock);
    for (unsigned i = 0; i < ARRAY_SIZE(counters); i++) {
        object_property_add(obj, counters[i].name, "uint64", NULL,
                            get_counter, NULL, NULL,
                            GINT_TO_POINTER(counters[i].id));
    }
    object_property_add_uint32_ptr(obj, "input-seq", &d->echo_seq,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "x-test-compose", &d->x_test_compose,
                                   OBJ_PROP_FLAG_READWRITE);
}

static void display_shm_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = display_shm_realize;
    dc->unrealize = display_shm_unrealize;
    dc->hotpluggable = false;
    dc->desc = "display protocol version 4 producer";
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
    device_class_set_props(dc, display_shm_props);
}

static const TypeInfo display_shm_info = {
    .name = TYPE_DISPLAY_SHM,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(DisplayShm),
    .instance_init = display_shm_init,
    .class_init = display_shm_class_init,
};

static void display_shm_register(void)
{
    type_register_static(&display_shm_info);
}

type_init(display_shm_register);
