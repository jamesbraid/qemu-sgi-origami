/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Express (GR2) board: a shell around the GR2 engine, which owns
 * everything behind the GIO window. Facts: hardware/gr2.rst in the manual.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qemu/aio-wait.h"
#include "block/thread-pool.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/core/sysbus.h"
#include "hw/misc/sgi-mc.h"
#include "hw/misc/sgi-pic1.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "qom/object.h"
#include "ui/display-shm.h"
#include "hw/display/sgi-gr2.h"
#include "hw/display/sgi/engine-host.h"
#include "hw/display/sgi/scanout.h"
#include "sgi_gr2.h"

OBJECT_DECLARE_SIMPLE_TYPE(SGIGr2State, SGI_GR2)

#define GR2_WINDOW      (4 * MiB)
/* The HQ2's data port: the graphics DMA's GIO address within the window. */
#define GR2_GEDMA       0x6a068
/* The frame buffer the engine composes, at most. */
#define GR2_MAX_W       1280
#define GR2_MAX_H       1024
/* Runs of changed rows taken from the engine at a time; it joins the rest. */
#define GR2_MAX_RUNS    16
#define GR2_QUIESCE_NS  (10 * NANOSECONDS_PER_SECOND)
/* An access that waits this long, with the engine silent, stops the machine. */
#define GR2_STALL_NS    (30 * NANOSECONDS_PER_SECOND)
/* The longest a graphics DMA line holds the big lock for the engine. */
#define GR2_DMA_WAIT_NS NANOSECONDS_PER_SECOND
/* How often a busy engine is looked at when it has nothing to tell. */
#define GR2_POLL_MS     10
/* The HQ2 status register, whose bits 12:6 count the command FIFO. */
#define GR2_HQ_STATUS   0x6a040
/* The board's own timing is unknown until the VC1 is programmed. */
#define GR2_DEFAULT_HZ  60
/* The retrace status stays high for 40 of about 1065 lines of a frame. */
#define GR2_BLANK_LINES 40
#define GR2_FRAME_LINES 1065

typedef struct Gr2Compose Gr2Compose;

struct SGIGr2State {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    /* GIO line 0 (FIFO level), GIO line 2 (retrace pulse), INT2 VME bit 0. */
    qemu_irq irq[3];

    char *slot;
    char *product;
    uint32_t monitor_type;

    IrisEngine *engine;
    IrisGr2Composer *composer;  /* reads the picture beside engine calls */
    Gr2Compose *compose;        /* the pool compose in flight, until its done */
    SGIEngineHostCtx *host;
    QEMUBH *bh;
    QEMUTimer *poll;
    QEMUTimer *blank_end;
    QEMUTimer *fifo_fall;
    VMChangeStateEntry *vm_state;
    QemuCond wake;
    bool bh_pending;
    bool in_pump;
    bool fault_reported;
    unsigned progress;          /* notifications, for the stall limit */
    uint32_t gio_base;

    SGIScanout scanout;
    uint32_t *pic;              /* what the console shows: w x h, 0x00RRGGBB */
    uint32_t *next;             /* the engine's newest picture */
    uint32_t w, h;
    SGIVideoTiming timing;

    uint32_t engine_version;
    uint32_t saved_len;
    uint8_t *saved_state;

    uint32_t test_compose_delay_ms;     /* a pool compose holds this long */
    uint64_t test_cpu_frames;           /* updates composed */
};

/* port3 is the memory boards port. The first product is the default. */
static const struct {
    const char *product;
    uint32_t ges;
    uint32_t port3;
} gr2_products[] = {
    { "xs24", 1, 0x15 },
    { "xz", 2, 0x15 },
    { "elan", 4, 0x15 },
    { "xs", 1, 0x3d },
};

static void gr2_fault(SGIGr2State *s, const char *why)
{
    if (s->fault_reported) {
        return;
    }
    s->fault_reported = true;
    error_report("sgi-gr2: %s; stopping the machine", why);
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

static void gr2_check_fault(SGIGr2State *s)
{
    const char *why = iris_engine_fault(s->engine);

    if (why) {
        gr2_fault(s, why);
    }
}

/* The engine's FIFO level is GIO line 0. */
static void gr2_update_irq(SGIGr2State *s)
{
    qemu_set_irq(s->irq[0],
                 iris_engine_irq_levels(s->engine) & IRIS_GR2_IRQ_FIFO);
}

static void gr2_drain(SGIGr2State *s)
{
    IrisEngineEvent ev[32];
    size_t n;

    while ((n = iris_engine_drain_events(s->engine, ev, ARRAY_SIZE(ev)))) {
        for (size_t i = 0; i < n; i++) {
            const IrisEngineEvent *e = &ev[i];

            switch (e->kind) {
            case IRIS_ENGINE_EVENT_BUS_FAULT:
                qemu_log_mask(LOG_GUEST_ERROR, "sgi-gr2: DMA %s at 0x%" PRIx64
                              " reached no RAM\n",
                              e->data.bus_fault.write ? "write" : "read",
                              e->data.bus_fault.addr);
                break;
            case IRIS_ENGINE_EVENT_NOTE:
                qemu_log_mask(LOG_UNIMP, "sgi-gr2: %s\n", e->data.text);
                break;
            case IRIS_ENGINE_EVENT_DEVICE_FAULT:
            case IRIS_ENGINE_EVENT_GPU_LOST:
                gr2_fault(s, e->data.text);
                break;
            default:
                break;
            }
        }
    }
}

static SGIVideoTiming gr2_default_timing(void)
{
    return (SGIVideoTiming) { .frame_clocks = 1, .clock_hz = GR2_DEFAULT_HZ };
}

/* The retrace period: the engine's once the VC1 is programmed, else 60 Hz. */
static void gr2_set_mode(SGIGr2State *s)
{
    SGIScanoutMode mode = {
        .width = s->w, .height = s->h,
        .frame_clocks = s->timing.frame_clocks,
        .clock_hz = s->timing.clock_hz,
        .fields = s->timing.fields,
        .lines = s->timing.lines,
    };

    sgi_scanout_set_mode_if_changed(&s->scanout, &mode);
}

static void gr2_follow_timing(SGIGr2State *s)
{
    IrisEngineHeadTiming t;

    if (iris_engine_head_timing(s->engine, 0, &t) == 1) {
        s->timing = (SGIVideoTiming) {
            .frame_clocks = t.frame_clocks, .clock_hz = t.clock_hz,
            .fields = t.fields, .lines = t.lines,
        };
        if (s->w) {
            gr2_set_mode(s);
        }
    }
}

/* Run the engine's pump: its time, its events, its level and its timing. */
static void gr2_pump(SGIGr2State *s)
{
    IrisEnginePump pump;

    if (!s->engine || s->in_pump) {
        return;
    }
    s->in_pump = true;
    iris_engine_advance(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                        &pump);
    /* A stall only the shell's time ends: give the engine that time. */
    if (pump.idle.state == IRIS_ENGINE_STALLED_TIME) {
        iris_engine_advance(s->engine, pump.idle.stall_time, &pump);
    }
    gr2_drain(s);
    gr2_update_irq(s);
    gr2_follow_timing(s);
    /* Time alone lowers the FIFO level: pump again when the engine says. */
    if (pump.has_deadline) {
        timer_mod(s->fifo_fall, pump.next_deadline);
    } else {
        timer_del(s->fifo_fall);
    }
    if (pump.idle.state == IRIS_ENGINE_FAULTED) {
        gr2_check_fault(s);
    } else if (pump.idle.state != IRIS_ENGINE_IDLE && runstate_is_running() &&
               !timer_pending(s->poll)) {
        /* A stopped VM re-pumps from its change handler on resume. */
        timer_mod(s->poll, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) +
                           GR2_POLL_MS);
    }
    s->in_pump = false;
}

/* Under icount each vCPU qemu_bh_schedule() ends the slice: schedule once. */
static void gr2_kick(SGIGr2State *s)
{
    if (!qatomic_xchg(&s->bh_pending, true)) {
        qemu_bh_schedule(s->bh);
    }
}

static void gr2_notify(void *opaque)
{
    SGIGr2State *s = opaque;

    qatomic_inc(&s->progress);
    qemu_cond_broadcast(&s->wake);
    gr2_kick(s);
}

static void gr2_bh(void *opaque)
{
    SGIGr2State *s = opaque;

    qatomic_set(&s->bh_pending, false);
    gr2_pump(s);
}

static void gr2_poll(void *opaque)
{
    gr2_pump(opaque);
}

static void gr2_fifo_fall(void *opaque)
{
    gr2_pump(opaque);
}

typedef struct Gr2Wait {
    int64_t since;
    unsigned seen;
} Gr2Wait;

/* Wait for the engine, letting the big lock go; false after the stall limit. */
static bool gr2_wait(SGIGr2State *s, Gr2Wait *w)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    unsigned progress = qatomic_read(&s->progress);

    if (!w->since || progress != w->seen) {
        w->since = now;
        w->seen = progress;
    } else if (now - w->since > GR2_STALL_NS) {
        gr2_fault(s, "an access waited too long for the engine");
        return false;
    }
    if (sgi_engine_wait_idle(s->engine, 0)) {
        return true;
    }
    qemu_cond_timedwait_bql(&s->wake, 2);
    return !s->fault_reported;
}

/* One register access; a BUSY answer waits for the engine and asks again. */
static bool gr2_access(SGIGr2State *s, bool write, hwaddr off, unsigned bits,
                       uint64_t *val)
{
    Gr2Wait waited = { 0 };

    for (;;) {
        int r = write ?
            iris_engine_write_at(s->engine,
                                 qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), off,
                                 bits, *val) :
            iris_engine_read(s->engine, off, bits, val);

        if (r == IRIS_ENGINE_OK) {
            return true;
        }
        if (r != IRIS_ENGINE_BUSY) {
            gr2_check_fault(s);
            return false;
        }
        if (!gr2_wait(s, &waited)) {
            return false;
        }
    }
}

static void gr2_after_access(SGIGr2State *s)
{
    gr2_update_irq(s);
    if (iris_engine_events_pending(s->engine)) {
        gr2_kick(s);
    }
}

static uint64_t gr2_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIGr2State *s = opaque;
    uint64_t val = 0;

    if (s->fault_reported) {
        return 0;
    }
    /* The FIFO count in status drains with time: bring the engine up to now. */
    if ((addr & ~3) == GR2_HQ_STATUS) {
        gr2_pump(s);
    }
    if (!gr2_access(s, false, addr, size * 8, &val)) {
        return 0;
    }
    gr2_after_access(s);
    return val;
}

static void gr2_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SGIGr2State *s = opaque;

    if (!s->fault_reported && gr2_access(s, true, addr, size * 8, &val)) {
        gr2_after_access(s);
        /* A store with the line up moves its fall deadline: re-arm at once. */
        if (iris_engine_irq_levels(s->engine) & IRIS_GR2_IRQ_FIFO) {
            gr2_pump(s);
        }
        /* A write may start work; a busy engine is already polled. */
        if (!timer_pending(s->poll)) {
            gr2_kick(s);
        }
    }
}

/* The engine takes the register value whole, whatever the width or lane. */
static const MemoryRegionOps gr2_ops = {
    .read = gr2_read,
    .write = gr2_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/* The MC's lines or the PIC1's runs reach the HQ2's data port as words. */
static bool gr2_gdma_line(SGIGr2State *s, uint32_t gio_addr, uint32_t len,
                          bool to_board, uint8_t *data)
{
    uint32_t off = gio_addr - s->gio_base;
    size_t n = len / 4, done = 0;
    g_autofree uint32_t *words = NULL;
    bool waited = false;
    int64_t left;
    /* The lock is held for the whole line: bound it as one access is. */
    int64_t until = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + GR2_STALL_NS;

    if (off != GR2_GEDMA || !len || len % 4 || s->fault_reported) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-gr2: graphics DMA of %u bytes at "
                      "0x%x refused\n", len, off);
        return false;
    }
    words = g_new(uint32_t, n);
    if (to_board) {
        for (size_t i = 0; i < n; i++) {
            words[i] = ldl_be_p(data + 4 * i);
        }
    }
    while (done < n) {
        /* Sampled before the pull: late HQ2 words are waited for. */
        bool no_work = !to_board &&
            !iris_engine_access_waits(s->engine, GR2_GEDMA, 32, 0);
        size_t took = to_board ?
            iris_engine_push_words(s->engine, GR2_GEDMA, words + done,
                                   n - done) :
            iris_engine_pull_words(s->engine, GR2_GEDMA, words + done,
                                   n - done);

        done += took;
        if (done == n) {
            break;
        }
        waited &= !took;
        /* An empty read port with no work queued has nothing more to give. */
        if (iris_engine_fault(s->engine) || waited || (no_work && !took)) {
            gr2_check_fault(s);
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-gr2: graphics DMA %s the "
                          "data port stopped after %zu of %zu words\n",
                          to_board ? "to" : "from", done, n);
            return false;
        }
        /* The MC's or the PIC1's DMA state spans this call: keep the lock. */
        left = until - qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        if (left <= 0 ||
            !sgi_engine_wait_idle(s->engine, MIN(left, GR2_DMA_WAIT_NS))) {
            gr2_check_fault(s);
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-gr2: graphics DMA waited too "
                          "long for the engine\n");
            return false;
        }
        waited = true;
    }
    if (!to_board) {
        for (size_t i = 0; i < n; i++) {
            stl_be_p(data + 4 * i, words[i]);
        }
    }
    gr2_after_access(s);
    gr2_kick(s);
    return true;
}

static bool gr2_gdma_write(void *opaque, uint32_t gio_addr,
                           const uint8_t *data, uint32_t len)
{
    return gr2_gdma_line(opaque, gio_addr, len, true, (uint8_t *)data);
}

static bool gr2_gdma_read(void *opaque, uint32_t gio_addr, uint8_t *data,
                          uint32_t len)
{
    return gr2_gdma_line(opaque, gio_addr, len, false, data);
}

static const SGIMCGdmaOps gr2_gdma_ops = {
    .write = gr2_gdma_write,
    .read = gr2_gdma_read,
};

bool sgi_gr2_gdma_register(DeviceState *dev, uint32_t base)
{
    SGIGr2State *s = SGI_GR2(dev);
    Object *mc = object_resolve_path_type("", TYPE_SGI_MC, NULL);
    Object *pic1 = object_resolve_path_type("", TYPE_SGI_PIC1, NULL);

    if (!mc && !pic1) {
        return false;
    }
    s->gio_base = base;
    /* The R3000 Indigo's PIC1 hands the board one run for each descriptor. */
    return mc ? sgi_mc_gdma_register_target(SGI_MC(mc), base, GR2_WINDOW,
                                            &gr2_gdma_ops, s)
              : sgi_pic1_gdma_register_target(SGI_PIC1(pic1), base,
                                              GR2_WINDOW, &gr2_gdma_ops, s);
}

/* Rows first up to end of the engine's picture are in s->next: show changes. */
static void gr2_show_rows(SGIGr2State *s, uint32_t first, uint32_t end)
{
    for (uint32_t y = first; y < end; y++) {
        size_t at = (size_t)y * s->w;

        if (memcmp(s->pic + at, s->next + at, s->w * sizeof(uint32_t))) {
            memcpy(s->pic + at, s->next + at, s->w * sizeof(uint32_t));
            sgi_scanout_invalidate(&s->scanout, y, 1);
        }
    }
}

/* The rows the engine drew into, composed into s->next on any one thread. */
typedef struct Gr2Rows {
    uint32_t w, h;              /* the picture's size they must have */
    uint32_t runs[2 * GR2_MAX_RUNS];
    size_t n, composed;         /* runs taken, and how many are composed */
    int r;
} Gr2Rows;

/* A qtest holds a pool compose between its take and its read; 0 ends it. */
static void gr2_test_hold(SGIGr2State *s)
{
    int64_t t0 = g_get_monotonic_time();

    while (qatomic_read(&s->test_compose_delay_ms) &&
           g_get_monotonic_time() - t0 <
           (int64_t)qatomic_read(&s->test_compose_delay_ms) * 1000) {
        g_usleep(1000);
    }
}

static void gr2_compose_rows(SGIGr2State *s, Gr2Rows *rows, bool hold)
{
    rows->n = rows->composed = 0;
    rows->r = sgi_gr2_composer_take_damage(s->composer, rows->runs,
                                           GR2_MAX_RUNS, &rows->n);
    if (hold) {
        gr2_test_hold(s);
    }
    while (rows->r == IRIS_ENGINE_OK && rows->composed < rows->n) {
        uint32_t *run = rows->runs + 2 * rows->composed;
        uint32_t w = 0, h = 0;
        int r = sgi_gr2_composer_scanout_rows(s->composer, run[0], run[1],
                                              s->next, GR2_MAX_W * GR2_MAX_H,
                                              &w, &h);

        if (r == IRIS_ENGINE_OK && (w != rows->w || h != rows->h)) {
            r = IRIS_ENGINE_ERROR;
        }
        if (r == IRIS_ENGINE_OK) {
            rows->composed++;
        } else {
            rows->r = r;
        }
    }
}

/* Show the rows composed; false: the whole picture is needed. */
static bool gr2_show_composed(SGIGr2State *s, const Gr2Rows *rows)
{
    for (size_t i = 0; i < rows->composed; i++) {
        gr2_show_rows(s, rows->runs[2 * i], rows->runs[2 * i + 1]);
    }
    if (rows->r == IRIS_ENGINE_FAULT) {
        gr2_check_fault(s);
        return true;
    }
    return rows->r == IRIS_ENGINE_OK;
}

/* The engine's whole picture: a new size is a new mode, else changed rows. */
static void gr2_refresh_whole(SGIGr2State *s)
{
    uint32_t w = 0, h = 0;
    int r = iris_engine_scanout(s->engine, 0, s->next, GR2_MAX_W * GR2_MAX_H,
                                &w, &h);

    if (r == IRIS_ENGINE_FAULT) {
        gr2_check_fault(s);
        return;
    }
    if (r != IRIS_ENGINE_OK || !w || !h) {
        return;
    }
    if (w != s->w || h != s->h) {
        memcpy(s->pic, s->next, (size_t)w * h * sizeof(uint32_t));
        s->w = w;
        s->h = h;
        gr2_set_mode(s);
        return;
    }
    gr2_show_rows(s, 0, h);
}

/* The engine's newest picture into the console's, by rows if it can. */
static void gr2_refresh(SGIGr2State *s)
{
    Gr2Rows rows = { .w = s->w, .h = s->h };

    s->test_cpu_frames++;
    if (s->w && s->composer) {
        gr2_compose_rows(s, &rows, false);
        if (gr2_show_composed(s, &rows)) {
            return;
        }
    }
    gr2_refresh_whole(s);
}

/* A compose on a pool thread; s->next and the composer are its alone. */
struct Gr2Compose {
    SGIGr2State *s;
    Gr2Rows rows;
    bool finished;              /* the result is shown already */
    QemuEvent ran;
    void (*done)(void *done_opaque);
    void *done_opaque;
};

static int gr2_compose_job(void *opaque)
{
    Gr2Compose *c = opaque;

    gr2_compose_rows(c->s, &c->rows, true);
    qemu_event_set(&c->ran);
    return 0;
}

static void gr2_compose_finish(SGIGr2State *s, Gr2Compose *c)
{
    c->finished = true;
    s->test_cpu_frames++;
    if (!gr2_show_composed(s, &c->rows)) {
        gr2_refresh_whole(s);
    }
}

static void gr2_compose_done(void *opaque, int ret)
{
    Gr2Compose *c = opaque;
    SGIGr2State *s = c->s;

    if (!c->finished) {
        gr2_compose_finish(s, c);
    }
    s->compose = NULL;
    c->done(c->done_opaque);
    qemu_event_destroy(&c->ran);
    g_free(c);
}

/* Whatever needs s->next or the engine still takes the compose first. */
static void gr2_compose_wait(SGIGr2State *s)
{
    Gr2Compose *c = s->compose;

    if (c && !c->finished) {
        qemu_event_wait(&c->ran);
        gr2_compose_finish(s, c);
    }
}

/* Rows composed off the main loop; the first look is pre_update's whole. */
static bool gr2_pre_update_async(void *opaque, void (*done)(void *),
                                 void *done_opaque)
{
    SGIGr2State *s = opaque;
    Gr2Compose *c;

    if (!s->composer || s->compose || !s->w || s->fault_reported) {
        return false;
    }
    c = g_new0(Gr2Compose, 1);
    *c = (Gr2Compose) {
        .s = s, .rows = { .w = s->w, .h = s->h },
        .done = done, .done_opaque = done_opaque,
    };
    qemu_event_init(&c->ran, false);
    s->compose = c;
    thread_pool_submit_aio(gr2_compose_job, c, gr2_compose_done, c);
    return true;
}

static void gr2_pre_update(void *opaque)
{
    SGIGr2State *s = opaque;

    gr2_compose_wait(s);
    if (s->engine && !s->fault_reported) {
        gr2_refresh(s);
    }
}

static void gr2_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    SGIGr2State *s = opaque;

    if (y < s->h) {
        memcpy(dst, s->pic + (size_t)y * s->w, s->w * sizeof(uint32_t));
    }
}

static void gr2_blank_end(void *opaque)
{
    SGIGr2State *s = opaque;

    qemu_set_irq(s->irq[2], 0);
}

/* The retrace status reads 1 for a share of the frame from the retrace. */
static void gr2_blank_start(SGIGr2State *s)
{
    int64_t period;

    if (!s->timing.clock_hz) {
        return;
    }
    period = muldiv64(s->timing.frame_clocks, NANOSECONDS_PER_SECOND,
                      (uint64_t)s->timing.clock_hz * MAX(s->timing.fields, 1));
    qemu_set_irq(s->irq[2], 1);
    timer_mod(s->blank_end, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              period * GR2_BLANK_LINES / GR2_FRAME_LINES);
}

/*
 * A shared-memory viewer is sampled only when lines are marked, so mark what
 * the engine drew into. The rows stay the next compose's to take.
 */
static void gr2_mark_drawn(SGIGr2State *s)
{
    uint32_t runs[2 * GR2_MAX_RUNS];
    size_t n = 0;

    /* The composer is one thread's at a time: a compose out has it. */
    if (!dshm_head_active(s->scanout.dshm) || !s->composer || s->compose ||
        sgi_gr2_composer_take_damage(s->composer, runs, GR2_MAX_RUNS, &n) !=
        IRIS_ENGINE_OK) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        sgi_scanout_invalidate(&s->scanout, runs[2 * i],
                               runs[2 * i + 1] - runs[2 * i]);
    }
}

/* The retrace: the engine's frame boundary, the cursor, and the INT2 lines. */
static void gr2_retrace(void *opaque)
{
    SGIGr2State *s = opaque;
    int32_t x, y;

    if (!s->engine) {
        return;
    }
    iris_engine_frame(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    if (sgi_gr2_cursor_position(s->engine, &x, &y)) {
        sgi_scanout_cursor_report(&s->scanout, x, y);
    } else {
        sgi_scanout_cursor_hide(&s->scanout);
    }
    gr2_pump(s);
    gr2_mark_drawn(s);
    qemu_irq_pulse(s->irq[1]);
    gr2_blank_start(s);
}

static const SGIHeadOps gr2_head_ops = {
    .resolve_row = gr2_resolve_row,
    .pre_update = gr2_pre_update,
    .pre_update_async = gr2_pre_update_async,
    .async_console = true,
    .retrace = gr2_retrace,
};

/* Park the engine's threads; a failure stops the machine. */
static void gr2_quiesce(SGIGr2State *s)
{
    Error *err = NULL;

    if (!sgi_engine_quiesce(s->engine, GR2_QUIESCE_NS, &err)) {
        gr2_fault(s, error_get_pretty(err));
        error_free(err);
    }
}

static void gr2_vm_state(void *opaque, bool running, RunState state)
{
    SGIGr2State *s = opaque;

    if (running) {
        iris_engine_resume(s->engine);
    } else {
        gr2_compose_wait(s);
        /* Queued work must not run on past migration's last pass. */
        gr2_quiesce(s);
    }
    gr2_pump(s);
}

static void gr2_board_reset(SGIGr2State *s)
{
    if (!s->engine) {
        return;
    }
    gr2_compose_wait(s);
    timer_del(s->blank_end);
    timer_del(s->fifo_fall);
    qemu_set_irq(s->irq[2], 0);
    /* A faulted engine parks with an error; its reset clears the fault. */
    sgi_engine_quiesce(s->engine, GR2_QUIESCE_NS, NULL);
    if (iris_engine_reset(s->engine) != IRIS_ENGINE_OK) {
        gr2_fault(s, iris_engine_last_error(s->engine) ?: "reset failed");
        return;
    }
    if (runstate_is_running()) {
        iris_engine_resume(s->engine);
    }
    s->fault_reported = false;
    s->timing = gr2_default_timing();
    sgi_scanout_reset(&s->scanout);
    gr2_refresh(s);
    gr2_pump(s);
}

static void gr2_reset_hold(Object *obj, ResetType type)
{
    gr2_board_reset(SGI_GR2(obj));
}

/* The MC's or the PIC1's graphics reset line clears the board on assertion. */
static void gr2_graphics_reset(void *opaque, int line, int level)
{
    if (level) {
        gr2_board_reset(opaque);
    }
}

static void gr2_realize(DeviceState *dev, Error **errp)
{
    SGIGr2State *s = SGI_GR2(dev);
    IrisGr2Config cfg;
    IrisEngineHost host;
    const char *product = s->product && *s->product ? s->product :
                          gr2_products[0].product;
    uint32_t ges = 0, port3 = 0;

    for (int i = 0; i < ARRAY_SIZE(gr2_products); i++) {
        if (!g_strcmp0(product, gr2_products[i].product)) {
            ges = gr2_products[i].ges;
            port3 = gr2_products[i].port3;
        }
    }
    if (!ges) {
        error_setg(errp, "sgi-gr2: product must be xs, xs24, xz or elan");
        return;
    }
    if (s->monitor_type > 7) {
        error_setg(errp, "sgi-gr2: monitor-type must be 0 to 7");
        return;
    }
    sgi_engine_log_init();

    /* Probe ports of a revision 2 board (see gr2.rst, "The probe"). */
    cfg = (IrisGr2Config) {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(IrisGr2Config),
            .mode = 1,
            .gpu = IRIS_ENGINE_GPU_NONE,
        },
        .ges = ges,
        .ports = { 0xdd, 0x04 | (s->monitor_type & 1),
                   0x34 | ((s->monitor_type >> 1) & 3), port3 },
        .hq_rev = 0,
        .aux_window = 0,
        .jit = -1,
    };
    s->host = g_new0(SGIEngineHostCtx, 1);
    *s->host = (SGIEngineHostCtx) {
        .as = &address_space_memory,
        .notify = gr2_notify,
        .opaque = s,
    };
    sgi_engine_host_init(&host, s->host);
    qemu_cond_init(&s->wake);
    s->bh = qemu_bh_new_guarded(gr2_bh, s, &dev->mem_reentrancy_guard);
    s->poll = timer_new_ms(QEMU_CLOCK_REALTIME, gr2_poll, s);
    s->blank_end = timer_new_ns(QEMU_CLOCK_VIRTUAL, gr2_blank_end, s);
    s->fifo_fall = timer_new_ns(QEMU_CLOCK_VIRTUAL, gr2_fifo_fall, s);
    s->engine = sgi_gr2_new(&cfg, &host);
    if (!s->engine) {
        error_setg(errp, "sgi-gr2: the engine could not be built (see the "
                   "message above)");
        timer_free(s->poll);
        timer_free(s->blank_end);
        timer_free(s->fifo_fall);
        qemu_bh_delete(s->bh);
        qemu_cond_destroy(&s->wake);
        g_free(s->host);
        s->host = NULL;
        return;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    s->composer = sgi_gr2_composer_new(s->engine);

    s->pic = g_new0(uint32_t, GR2_MAX_W * GR2_MAX_H);
    s->next = g_new0(uint32_t, GR2_MAX_W * GR2_MAX_H);
    s->timing = gr2_default_timing();
    sgi_scanout_init(&s->scanout, dev, &gr2_head_ops, s);
    gr2_refresh(s);
    qdev_init_gpio_in(dev, gr2_graphics_reset, 1);
    s->vm_state = qemu_add_vm_change_state_handler(gr2_vm_state, s);
    gr2_pump(s);
}

static void gr2_unrealize(DeviceState *dev)
{
    SGIGr2State *s = SGI_GR2(dev);

    AIO_WAIT_WHILE_UNLOCKED(NULL, s->compose != NULL);
    qemu_del_vm_change_state_handler(s->vm_state);
    sgi_gr2_composer_free(s->composer);
    s->composer = NULL;
    if (s->engine) {
        iris_engine_free(s->engine);
        s->engine = NULL;
    }
    sgi_scanout_cleanup(&s->scanout);
    timer_free(s->poll);
    timer_free(s->blank_end);
    timer_free(s->fifo_fall);
    qemu_bh_delete(s->bh);
    qemu_cond_destroy(&s->wake);
    g_free(s->pic);
    g_free(s->next);
    g_free(s->host);
    g_free(s->saved_state);
}

static int gr2_pre_save(void *opaque)
{
    SGIGr2State *s = opaque;
    g_autoptr(GByteArray) blob = g_byte_array_new();
    Error *err = NULL;

    gr2_compose_wait(s);
    if (!sgi_engine_quiesce(s->engine, GR2_QUIESCE_NS, &err) ||
        !sgi_engine_save(s->engine, blob, &err)) {
        error_report_err(err);
        return -EINVAL;
    }
    s->saved_len = blob->len;
    s->saved_state = g_byte_array_free(g_steal_pointer(&blob), false);
    return 0;
}

static void gr2_post_save(void *opaque)
{
    SGIGr2State *s = opaque;

    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
}

static int gr2_post_load(void *opaque, int version_id)
{
    SGIGr2State *s = opaque;
    Error *err = NULL;
    int ret = 0;

    gr2_compose_wait(s);
    if (s->engine_version != iris_engine_state_version(s->engine)) {
        error_report("sgi-gr2: the stream's engine state is version %u, "
                     "this build's is %u", s->engine_version,
                     iris_engine_state_version(s->engine));
        ret = -EINVAL;
    } else if (!sgi_engine_quiesce(s->engine, GR2_QUIESCE_NS, &err) ||
               !sgi_engine_load(s->engine, s->saved_state, s->saved_len,
                                &err)) {
        error_report_err(err);
        iris_engine_reset(s->engine);
        ret = -EINVAL;
    }
    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    s->w = 0;
    s->h = 0;
    sgi_scanout_invalidate_all(&s->scanout);
    gr2_pump(s);
    return ret;
}

static const VMStateDescription vmstate_sgi_gr2 = {
    .name = TYPE_SGI_GR2,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = gr2_pre_save,
    .post_save = gr2_post_save,
    .post_load = gr2_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(engine_version, SGIGr2State),
        VMSTATE_UINT32(saved_len, SGIGr2State),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_state, SGIGr2State, 0, NULL,
                                     saved_len),
        VMSTATE_TIMER_PTR(blank_end, SGIGr2State),
        VMSTATE_END_OF_LIST()
    },
};

/* slot= and product= are read by the machine's catalogue check. */
static const Property gr2_properties[] = {
    DEFINE_PROP_STRING("slot", SGIGr2State, slot),
    DEFINE_PROP_STRING("product", SGIGr2State, product),
    DEFINE_PROP_UINT32("monitor-type", SGIGr2State, monitor_type, 0),
};

static void gr2_init(Object *obj)
{
    SGIGr2State *s = SGI_GR2(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &gr2_ops, s, TYPE_SGI_GR2,
                          GR2_WINDOW);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq[0]);
    sysbus_init_irq(sbd, &s->irq[1]);
    sysbus_init_irq(sbd, &s->irq[2]);
    if (qtest_driver()) {
        object_property_add_uint32_ptr(obj, "x-test-compose-delay-ms",
                                       &s->test_compose_delay_ms,
                                       OBJ_PROP_FLAG_READWRITE);
        object_property_add_uint64_ptr(obj, "x-test-cpu-frames",
                                       &s->test_cpu_frames,
                                       OBJ_PROP_FLAG_READ);
    }
}

static void gr2_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = gr2_realize;
    dc->unrealize = gr2_unrealize;
    dc->vmsd = &vmstate_sgi_gr2;
    dc->desc = "SGI Indigo Express (GR2) graphics board";
    dc->user_creatable = true;
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
    device_class_set_props(dc, gr2_properties);
    rc->phases.hold = gr2_reset_hold;
}

static const TypeInfo gr2_types[] = {
    {
        .name = TYPE_SGI_GR2,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(SGIGr2State),
        .instance_init = gr2_init,
        .class_init = gr2_class_init,
    },
};

DEFINE_TYPES(gr2_types)
