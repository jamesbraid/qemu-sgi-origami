/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The display-shm device: display protocol version 4 over a socket, produced
 * by origami-display-producer (include/origami_display_producer.h). This file
 * owns the QOM device, the heads sources register, the wake handler and the
 * input that reaches the guest; the protocol is the crate's.
 *
 * Features the crate does not have yet are accepted and inert: board GPU
 * images, 10-bit pictures and the closed steering loop.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/atomic.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/qdev-properties.h"
#include "system/runstate.h"
#include "system/system.h"
#include "ui/input.h"
#include "ui/display-shm-glue.h"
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

    OdpProducer *odp;
    bool ready;
    Notifier done;
    Notifier exit;
    VMChangeStateEntry *vm_entry;
    uint32_t echo_seq;          /* input events injected */
    DShmHead *heads[HEADS_MAX];
    unsigned n_heads;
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
    DShmHead *h = head < d->n_heads ? d->heads[head] : NULL;

    if (ev->kind == ODP_INPUT_SYNC) {
        qemu_input_event_sync();
        return;
    }
    if (!h || !h->con) {
        return;
    }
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

static const OdpHostOps host_ops = {
    .size = sizeof(OdpHostOps),
    .log = host_log,
    .input = host_input,
    .trace = host_trace,
};

static void wake_ready(void *opaque)
{
    DisplayShm *d = opaque;

    odp_dispatch(d->odp);
}

/* ---- Sampling ---------------------------------------------------------- */

static void head_finish_sample(DShmHead *h, DShmResolveRow resolve);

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
        head_finish_sample(h, NULL);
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

/*
 * A source's marks reach the producer at its next retrace while the machine
 * runs, so a picture is sampled whole; a viewer's SAMPLE_NOW does not wait.
 */
static void head_bh(void *opaque)
{
    DShmHead *h = opaque;

    if (!h->oh) {
        return;
    }
    if (h->ops && h->ops->retrace_armed && runstate_is_running() &&
        h->ops->retrace_armed(h->opaque)) {
        h->waiting_retrace = true;
        return;
    }
    odp_head_mark(h->oh, 0, 0);
}

void dshm_head_retrace(DShmHead *h)
{
    if (h && h->waiting_retrace && h->oh) {
        h->waiting_retrace = false;
        odp_head_mark(h->oh, 0, 0);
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
    for (unsigned i = 0; i < d->n_heads; i++) {
        dshm_head_retrace(d->heads[i]);
    }
}

void dshm_head_sample_start(DShmHead *h)
{
    if (h) {
        /* the flag clears before the marks are read */
        qatomic_set(&h->unsampled, false);
        smp_mb();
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

void dshm_head_produced(DShmHead *h, unsigned count)
{
}

static void copy_row(void *opaque, unsigned y, uint32_t *dst)
{
    DShmHead *h = opaque;

    memcpy(dst, (uint8_t *)h->ref + (size_t)y * h->ref_stride,
           (size_t)h->width * 4);
}

/* Publish the marked lines, ending a deferred sample if one is open. */
static void head_finish_sample(DShmHead *h, DShmResolveRow resolve)
{
    if (h->deferred) {
        h->deferred = false;
        odp_sample_resume(h->oh, resolve, NULL, h);
    } else {
        odp_sample(h->oh, resolve, NULL, h);
    }
    h->sample_ended = true;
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
    head_finish_sample(h, h->ref ? copy_row : NULL);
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
        head_finish_sample(h, h->ref ? copy_row : NULL);
    }
}

void dshm_head_mark(DShmHead *h, int first, int count)
{
    OdpHead *oh = h ? qatomic_read(&h->oh) : NULL;

    if (oh && first >= 0 && count > 0) {
        odp_head_mark(oh, first, count);
    }
}

void dshm_head_marked(DShmHead *h)
{
    if (!h || !qatomic_read(&h->bh)) {
        return;
    }
    /* the mark is visible before the flag that announces it */
    smp_mb();
    if (!qatomic_xchg(&h->unsampled, true)) {
        qemu_bh_schedule(h->bh);
    }
}

void dshm_head_sample_marks(DShmHead *h, DShmResolveRow resolve, void *opaque)
{
    if (h && h->oh) {
        odp_sample(h->oh, resolve, NULL, opaque);
        h->sample_ended = true;
    }
}

void dshm_head_sample_marks_wide(DShmHead *h, DShmResolveRow resolve,
                                 DShmResolveRow10 resolve10, void *opaque)
{
    dshm_head_sample_marks(h, resolve, opaque);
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
    if (h->deferred) {
        /* The producer's timed sample is stale now: free its slot. */
        h->deferred = false;
        odp_sample_resume(h->oh, NULL, NULL, NULL);
    }
    g_free(h->changed);
    h->changed = bitmap_new(MAX(h->height, 1));
    odp_head_set_mode(h->oh, h->width, h->height, h->mhz, 0);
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
    h->waiting_retrace = false;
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

void dshm_head_guest_cursor(DShmHead *h, unsigned kind, int x, int y)
{
    if (h && h->oh) {
        odp_head_guest_cursor(h->oh, kind, x, y);
    }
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

/* The pointer mode is chosen when the head is published. */
void dshm_head_set_steerable(DShmHead *h, bool steerable)
{
    if (h) {
        h->steerable = steerable;
    }
}

void dshm_head_set_cursor_embedded(DShmHead *h, bool embedded)
{
}

void dshm_head_set_wide(DShmHead *h, bool wide)
{
    if (wide) {
        warn_report_once("display-shm: 10-bit pictures are not published "
                         "yet; viewers get 8 bits");
    }
}

void dshm_head_set_gpu(DShmHead *h, const DShmGpuOps *ops)
{
    if (ops) {
        warn_report_once("display-shm: board GPU images are not lent yet; "
                         "viewers get shared memory");
    }
}

void dshm_head_set_lend(DShmHead *h, bool lend)
{
}

void dshm_set_gpu_adapter(const DisplayShmGpuAdapter *adapter)
{
}

void dshm_head_gpu_ready(DShmHead *h)
{
}

bool dshm_head_cpu_wanted(DShmHead *h)
{
    return true;
}

bool dshm_head_gpu_wanted(DShmHead *h)
{
    return false;
}

uint32_t dshm_head_sample_marks_gpu(DShmHead *h, DShmResolveRow resolve,
                                    void *opaque)
{
    dshm_head_sample_marks(h, resolve, opaque);
    return 0;
}

uint32_t dshm_head_sample_marks_gpu_wide(DShmHead *h, DShmResolveRow resolve,
                                         DShmResolveRow10 resolve10,
                                         void *opaque)
{
    return dshm_head_sample_marks_gpu(h, resolve, opaque);
}

void dshm_head_gpu_publish(DShmHead *h, uint32_t id)
{
}

void dshm_head_gpu_abort(DShmHead *h, uint32_t id)
{
}

/* ---- Heads ------------------------------------------------------------- */

DShmHead *dshm_head_new(DisplayShm *d, QemuConsole *con,
                        const DShmSourceOps *ops, void *opaque,
                        const char *label)
{
    DShmHead *h = g_new0(DShmHead, 1);

    h->idx = UINT_MAX;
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
        .flags = h->unsupported ? ODP_HEAD_UNSUPPORTED : 0,
        .label = h->label,
    };
    OdpHeadOps ops = { .size = sizeof(ops), .sample = head_sample };

    if (h->idx != UINT_MAX) {
        return;
    }
    if (h->con && qemu_input_is_absolute(h->con)) {
        spec.pointer_mode = 1;
    } else {
        spec.pointer_mode = h->steerable ? 3 : 2;
    }
    spec.source_index = h->con ? qemu_console_get_index(h->con) : d->n_heads;
    h->oh = odp_head_add(d->odp, &spec, &ops, h);
    if (!h->oh) {
        warn_report("display-shm: %s is not published (set a larger heads=)",
                    h->label);
        return;
    }
    h->idx = d->n_heads++;
    d->heads[h->idx] = h;
    h->changed = bitmap_new(MAX(h->height, 1));
    h->bh = qemu_bh_new(head_bh, h);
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
    if (h->bh) {
        qemu_bh_delete(h->bh);
        h->bh = NULL;
    }
    if (h->oh) {
        OdpHead *oh = h->oh;

        qatomic_set(&h->oh, NULL);
        odp_head_remove(oh);
    }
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
    cfg.steering = !strcmp(d->steering, "off") ? 0 :
                   !strcmp(d->steering, "on") ? 1 : 2;
    cfg.test = d->x_test;
    cfg.fault = fault_kind(d->gpu_buffers_fault);
    cfg.fault_after = d->gpu_buffers_fault_after;
    d->odp = odp_new(&cfg, &host_ops, d, &err);
    if (!d->odp) {
        error_report("display-shm: %s", err ? err : "cannot start");
        odp_string_free(err);
        exit(1);
    }
    d->ready = true;
    qemu_set_fd_handler(odp_wake_fd(d->odp), wake_ready, NULL, d);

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
}

static void display_shm_stop(DisplayShm *d)
{
    if (!d->odp) {
        return;
    }
    qemu_set_fd_handler(odp_wake_fd(d->odp), NULL, NULL, NULL);
    /* The sources' heads stay for them to remove; the producer does not. */
    for (unsigned i = 0; i < d->n_heads; i++) {
        DShmHead *h = d->heads[i];

        if (h) {
            head_unpublish(h);
            h->d = NULL;
        }
    }
    odp_free(d->odp);
    d->odp = NULL;
}

static void display_shm_exit(Notifier *n, void *data)
{
    display_shm_stop(container_of(n, DisplayShm, exit));
}

static void display_shm_realize(DeviceState *dev, Error **errp)
{
    DisplayShm *d = DISPLAY_SHM(dev);

    if (HOST_BIG_ENDIAN) {
        error_setg(errp, "display-shm needs a little-endian host");
        return;
    }
#ifdef _WIN32
    error_setg(errp, "display-shm needs a host the producer can wake on a "
               "file descriptor; Windows is not supported yet");
    return;
#endif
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
    if (d->shm_prefix && *d->shm_prefix) {
        error_setg(errp, "shm-prefix is not implemented by the producer");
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

    for (unsigned i = 0; i < ARRAY_SIZE(counters); i++) {
        object_property_add(obj, counters[i].name, "uint64", NULL,
                            get_counter, NULL, NULL,
                            GINT_TO_POINTER(counters[i].id));
    }
    object_property_add_uint32_ptr(obj, "input-seq", &d->echo_seq,
                                   OBJ_PROP_FLAG_READ);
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
