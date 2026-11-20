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

    return g->board->usable(g->opaque);
}

static bool sgl_compose(void *opaque, uint32_t id,
                        void (*done)(void *done_opaque, bool ok),
                        void *done_opaque)
{
    SgiGpuLend *g = opaque;
    SglFrame *slot = sgl_frame(g, id);
    SglVerify *v = NULL;

    if (!slot) {
        return false;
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
    if (!g->board->compose(g->opaque, slot->frame, done, done_opaque)) {
        if (v) {
            g_free(v->expect);
            g_free(v);
        }
        return false;
    }
    return true;
}

static void sgl_quiesce(void *opaque)
{
    SgiGpuLend *g = opaque;

    g->board->quiesce(g->opaque);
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
