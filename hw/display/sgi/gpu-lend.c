/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Lent GPU frames for a board's scanout: the slot table, the export handed to
 * display-shm and the verify mode. The board queues the compose itself.
 */
#include "qemu/osdep.h"
#ifdef CONFIG_DARWIN
#include <mach/mach.h>
#endif
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/display/sgi/gpu-lend.h"
#include "hw/display/sgi-gpu-overlay.h"

#define SGL_FRAMES 32

typedef struct SglFrame {
    uint32_t id;
    SgiGpuFrame *frame;
} SglFrame;

/* One compose, for the verify mode's check on the worker thread. */
typedef struct SglVerify {
    SgiGpuLend *g;
    SgiGpuFrame *frame;
    uint32_t *expect;
    uint32_t width, height;
    void (*done)(void *opaque, bool ok);
    void *done_opaque;
} SglVerify;

struct SgiGpuLend {
    SGIScanout *so;
    SgiGpu *gpu;
    const char *who;
    const SgiGpuLendBoard *board;
    void *opaque;
    SglFrame frame[SGL_FRAMES];
    bool verify;
    SgiGpuOverlay *overlay;         /* made when a window first opens */
    bool overlay_failed;
    QEMUTimer *open_timer;          /* waits for the device to finish opening */
    unsigned verified, differing;   /* frames compared, words that differed */
};

static SglFrame *sgl_frame(SgiGpuLend *g, uint32_t id)
{
    for (unsigned i = 0; i < SGL_FRAMES; i++) {
        if (g->frame[i].id == id) {
            return &g->frame[i];
        }
    }
    return NULL;
}

#ifdef _WIN32
/* The viewer's copy of the frame's NT handle and shared fence. */
static bool sgl_lend(const SgiGpuExport *ex, DisplayShmGpuSlot *out)
{
    HANDLE self = GetCurrentProcess(), buffer, fence;

    if (ex->kind != SGI_GPU_EXPORT_WIN32 || ex->fence < 0 ||
        !DuplicateHandle(self, (HANDLE)(intptr_t)ex->handle, self, &buffer, 0,
                         FALSE, DUPLICATE_SAME_ACCESS)) {
        return false;
    }
    if (!DuplicateHandle(self, (HANDLE)(intptr_t)ex->fence, self, &fence, 0,
                         FALSE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(buffer);
        return false;
    }
    *out = (DisplayShmGpuSlot) {
        .kind = DSHM_GPU_WIN32,
        .width = ex->width,
        .height = ex->height,
        .stride = ex->stride,
        .fourcc = ex->fourcc,
        .handle = (intptr_t)buffer,
        .fence = (intptr_t)fence,
        .adapter_luid = ex->adapter_id,
    };
    return true;
}
#elif defined(CONFIG_DARWIN)
/* A send right of our own to the frame's IOSurface, for display-shm to drop. */
static bool sgl_lend(const SgiGpuExport *ex, DisplayShmGpuSlot *out)
{
    if (ex->kind != SGI_GPU_EXPORT_IOSURFACE || ex->handle <= 0 ||
        mach_port_mod_refs(mach_task_self(), (mach_port_t)ex->handle,
                           MACH_PORT_RIGHT_SEND, 1) != KERN_SUCCESS) {
        return false;
    }
    *out = (DisplayShmGpuSlot) {
        .kind = DSHM_GPU_IOSURFACE,
        .width = ex->width,
        .height = ex->height,
        .stride = ex->stride,
        .fourcc = ex->fourcc,
        .handle = ex->handle,
        .fence = -1,
    };
    return true;
}
#else
static bool sgl_lend(const SgiGpuExport *ex, DisplayShmGpuSlot *out)
{
    int fd;

    if (ex->kind != SGI_GPU_EXPORT_DMABUF) {
        return false;
    }
    fd = qemu_dup(ex->handle);
    if (fd < 0) {
        return false;
    }
    *out = (DisplayShmGpuSlot) {
        .kind = DSHM_GPU_DMABUF,
        .width = ex->width,
        .height = ex->height,
        .stride = ex->stride,
        .fourcc = ex->fourcc,
        .modifier = ex->modifier,
        .handle = fd,
        .fence = -1,
    };
    return true;
}
#endif

static bool sgl_slot_new(void *opaque, uint32_t id, uint32_t width,
                         uint32_t height, DisplayShmGpuSlot *out)
{
    SgiGpuLend *g = opaque;
    SglFrame *slot = sgl_frame(g, 0);
    SgiGpuExport ex;
    SgiGpuFrame *frame;

    if (!slot || !sgi_gpu_ready(g->gpu)) {
        return false;
    }
    frame = sgi_gpu_frame_new(g->gpu, width, height);
    if (!frame) {
        return false;
    }
    /* No exportable memory from this adapter: the viewer gets shared memory. */
    if (!sgi_gpu_frame_export(frame, &ex) || !sgl_lend(&ex, out)) {
        sgi_gpu_frame_free(frame);
        return false;
    }
    *slot = (SglFrame) { .id = id, .frame = frame };
    return true;
}

static void sgl_slot_free(void *opaque, uint32_t id)
{
    SglFrame *slot = sgl_frame(opaque, id);

    if (slot) {
        sgi_gpu_frame_free(slot->frame);
        *slot = (SglFrame) { };
    }
}

/* Verify mode, on the worker thread: the GPU's frame against the CPU's. */
static void sgl_verified_done(void *opaque, bool ok)
{
    SglVerify *v = opaque;
    uint32_t w = v->width, h = v->height;
    g_autofree uint32_t *got = g_new(uint32_t, w * h);
    unsigned bad = 0;

    if (ok && sgi_gpu_frame_read(v->frame, got, w)) {
        for (size_t i = 0; i < (size_t)w * h; i++) {
            bad += got[i] != v->expect[i];
        }
        qatomic_inc(&v->g->verified);
        qatomic_add(&v->g->differing, bad);
        if (bad) {
            qemu_log_mask(LOG_GUEST_ERROR, "%s: GPU scan-out %ux%u: %u words "
                          "differ from the CPU's\n", v->g->who, w, h, bad);
        }
    }
    v->done(v->done_opaque, ok);
    g_free(v->expect);
    g_free(v);
}

/* The overlay windows' pass over a composed frame, after the board's compose. */
typedef struct SglOverlay {
    SgiGpuLend *g;
    SgiGpuOverlayJob *job;
    SgiGpuFrame *frame;
    void (*done)(void *opaque, bool ok);
    void *done_opaque;
} SglOverlay;

/* On the board's worker thread: draw the windows over what it composed. */
static void sgl_overlay_done(void *opaque, bool ok)
{
    SglOverlay *o = opaque;

    if (ok && sgi_gpu_overlay_run(o->g->overlay, o->job, o->frame, o->done,
                                  o->done_opaque)) {
        g_free(o);
        return;
    }
    if (!ok) {
        sgi_gpu_overlay_job_free(o->job);
    }
    o->done(o->done_opaque, false);
    g_free(o);
}

static SgiGpuOverlay *sgl_overlay(SgiGpuLend *g)
{
    if (!g->overlay && !g->overlay_failed && sgi_gpu_ready(g->gpu)) {
        g->overlay = sgi_gpu_overlay_new(g->gpu);
        g->overlay_failed = !g->overlay;
    }
    return g->overlay;
}

/*
 * Copy the windows now on screen into o->job: the frames' data lasts only
 * until the scanout's next pull. 0: none show; -1: they cannot be drawn.
 */
static int sgl_overlay_prepare(SgiGpuLend *g, SglOverlay *o)
{
    uint32_t w = g->so->mode.width, h = g->so->mode.height;
    SGIOverlayWindow ow[SGI_OVERLAY_WINDOWS];
    SgiGpuOverlayWindow win[SGI_OVERLAY_WINDOWS];
    g_autofree int32_t *xmap = g_new(int32_t, SGI_OVERLAY_WINDOWS * w);
    g_autofree int32_t *ymap = g_new(int32_t, SGI_OVERLAY_WINDOWS * h);
    unsigned n = sgi_scanout_overlay_resolve(g->so, ow, xmap, ymap);

    QEMU_BUILD_BUG_ON(SGI_OVERLAY_X8R8G8B8 != 0 || SGI_OVERLAY_B8G8R8 != 1 ||
                      SGI_OVERLAY_CBYCRY8 != 2 || SGI_OVERLAY_YUV422P != 3);
    for (unsigned i = 0; i < n; i++) {
        if (ow[i].frame.stride > UINT32_MAX) {
            return -1;
        }
        win[i] = (SgiGpuOverlayWindow) {
            .generation = ow[i].frame.generation,
            .data = ow[i].frame.data, .cb = ow[i].frame.cb,
            .cr = ow[i].frame.cr,
            .xmap = &xmap[i * w], .ymap = &ymap[i * h],
            .format = ow[i].frame.format,
            .width = ow[i].frame.width, .height = ow[i].frame.height,
            .stride = (uint32_t)ow[i].frame.stride,
            .depth = ow[i].frame.depth,
            .left = ow[i].left, .right = ow[i].right,
            .top = ow[i].top, .bottom = ow[i].bottom,
        };
    }
    if (!n) {
        return 0;
    }
    o->job = sgi_gpu_overlay_prepare(g->overlay, w, h, win, n);
    return o->job ? 1 : -1;
}

static bool sgl_ready(void *opaque)
{
    SgiGpuLend *g = opaque;

    return sgi_gpu_ready(g->gpu);
}

/* The device opens on a worker thread: tell the viewers when it is up. */
static void sgl_open_poll(void *opaque)
{
    SgiGpuLend *g = opaque;

    if (sgi_gpu_ready(g->gpu)) {
        sgi_scanout_gpu_ready(g->so);
    } else if (!sgi_gpu_lost(g->gpu)) {
        timer_mod(g->open_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 20);
    }
}

static bool sgl_usable(void *opaque)
{
    SgiGpuLend *g = opaque;

    /* A window has to be drawn into the picture, which takes the overlay pass. */
    if (sgi_scanout_overlay_active(g->so) && !sgl_overlay(g)) {
        return false;
    }
    return g->board->usable(g->opaque);
}

static DShmCompose sgl_compose_failed(SgiGpuLend *g, const char *what)
{
    error_report("%s: cannot compose the GPU scan-out: %s", g->who, what);
    return DSHM_COMPOSE_FAILED;
}

static DShmCompose sgl_compose(void *opaque, uint32_t id,
                               void (*done)(void *done_opaque, bool ok),
                               void *done_opaque)
{
    SgiGpuLend *g = opaque;
    SglFrame *slot = sgl_frame(g, id);
    SglVerify *v = NULL;
    SglOverlay *o = NULL;
    DShmCompose r;
    int made;

    if (!slot) {
        return sgl_compose_failed(g, "no such image");
    }
    if (g->verify) {
        v = g_new0(SglVerify, 1);
        v->g = g;
        v->frame = slot->frame;
        v->width = g->so->mode.width;
        v->height = g->so->mode.height;
        v->expect = g_new0(uint32_t, (size_t)v->width * v->height);
        for (uint32_t y = 0; y < v->height; y++) {
            sgi_scanout_resolve_line(g->so, y,
                                     &v->expect[(size_t)y * v->width]);
        }
        v->done = done;
        v->done_opaque = done_opaque;
        done = sgl_verified_done;
        done_opaque = v;
    }
    if (sgi_scanout_overlay_active(g->so)) {
        o = g_new0(SglOverlay, 1);
        made = sgl_overlay(g) ? sgl_overlay_prepare(g, o) : -1;
        if (made > 0) {
            *o = (SglOverlay) { g, o->job, slot->frame, done, done_opaque };
            done = sgl_overlay_done;
            done_opaque = o;
        } else {
            g_free(o);
            o = NULL;
            if (made < 0) {
                if (v) {
                    g_free(v->expect);
                    g_free(v);
                }
                return sgl_compose_failed(g, "the overlay windows cannot be "
                                          "drawn");
            }
        }
    }
    r = g->board->compose(g->opaque, slot->frame, done, done_opaque);
    if (r != DSHM_COMPOSE_QUEUED) {
        if (o) {
            sgi_gpu_overlay_job_free(o->job);
            g_free(o);
        }
        if (v) {
            g_free(v->expect);
            g_free(v);
        }
    }
    return r;
}

static void sgl_quiesce(void *opaque)
{
    SgiGpuLend *g = opaque;

    g->board->quiesce(g->opaque);
    /* Its done runs the overlay pass, so that is queued by now. */
    sgi_gpu_overlay_quiesce(g->overlay);
}

static void sgl_pre_sample(void *opaque, bool cpu, bool gpu)
{
    SgiGpuLend *g = opaque;

    if (g->board->pre_sample) {
        g->board->pre_sample(g->opaque, cpu, gpu);
    } else if (g->so->ops->pre_update) {
        g->so->ops->pre_update(g->so->opaque);
    }
}

static const SGIScanoutGpuOps sgl_ops = {
    .slot_new = sgl_slot_new,
    .slot_free = sgl_slot_free,
    .ready = sgl_ready,
    .usable = sgl_usable,
    .compose = sgl_compose,
    .quiesce = sgl_quiesce,
    .pre_sample = sgl_pre_sample,
};

SgiGpuLend *sgi_gpu_lend_new(SGIScanout *so, SgiGpu *gpu, const char *who,
                             const SgiGpuLendBoard *board, void *opaque)
{
    SgiGpuLend *g = g_new0(SgiGpuLend, 1);

    g->so = so;
    g->gpu = gpu;
    g->who = who;
    g->board = board;
    g->opaque = opaque;
    g->verify = getenv("SGI_GPU_SCANOUT_VERIFY");
    sgi_scanout_set_gpu(so, &sgl_ops, g);
    if (!sgi_gpu_ready(gpu)) {
        g->open_timer = timer_new_ms(QEMU_CLOCK_REALTIME, sgl_open_poll, g);
        timer_mod(g->open_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 20);
    }
    return g;
}

void sgi_gpu_lend_free(SgiGpuLend *g)
{
    if (!g) {
        return;
    }
    if (g->open_timer) {
        timer_free(g->open_timer);
    }
    sgi_gpu_overlay_free(g->overlay);
    for (unsigned i = 0; i < SGL_FRAMES; i++) {
        if (g->frame[i].id) {
            sgi_gpu_frame_free(g->frame[i].frame);
        }
    }
    if (g->verify) {
        info_report("%s: GPU scan-out verify: %u frames, %u words differ",
                    g->who, g->verified, g->differing);
    }
    g_free(g);
}
