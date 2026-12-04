/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * android.ahb (docs/interop/display-shm.rst): a slot is an AHardwareBuffer.
 * It cannot ride SCM_RIGHTS, so each goes to the viewer over a socket of its
 * own, and a worker thread fills it from the head's reference frame.
 */
#include "qemu/osdep.h"
#include <android/hardware_buffer.h>
#include <sys/socket.h>
#include "block/thread-pool.h"
#include "qemu/bswap.h"
#include "qemu/main-loop.h"
#include "qemu/sockets.h"
#include "ui/display-shm-priv.h"

typedef struct AhbDraw {
    AHardwareBuffer *buffer;
    uint32_t width, height;
    uint32_t *pixels;           /* a copy of the reference frame, tight rows */
    void (*done)(void *opaque, bool ok);
    void *opaque;
} AhbDraw;

static unsigned draws;
static GMutex hold_lock;
static GCond hold_cond;
static bool hold;

/* readable: x-test viewers read the pixels back on the CPU. */
bool dshm_ahb_slot_new(uint32_t width, uint32_t height, bool readable,
                       DisplayShmGpuSlot *out)
{
    AHardwareBuffer_Desc want = {
        .width = width,
        .height = height,
        .layers = 1,
        .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
                 AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                 (readable ? AHARDWAREBUFFER_USAGE_CPU_READ_RARELY : 0),
    };
    AHardwareBuffer_Desc got;
    AHardwareBuffer *buffer;

    if (AHardwareBuffer_allocate(&want, &buffer)) {
        return false;
    }
    AHardwareBuffer_describe(buffer, &got);
    if (got.width != width || got.height != height || got.stride < width ||
        got.format != want.format) {
        AHardwareBuffer_release(buffer);
        return false;
    }
    *out = (DisplayShmGpuSlot) {
        .kind = DSHM_GPU_AHB, .width = width, .height = height,
        .stride = got.stride * 4, .fourcc = DSHM_FOURCC_AB24,
        .handle = (intptr_t)buffer, .fence = -1,
    };
    return true;
}

void dshm_ahb_slot_drop(int64_t handle)
{
    if (handle) {
        AHardwareBuffer_release((AHardwareBuffer *)(intptr_t)handle);
    }
}

/* The socket the buffers go to, handed to the viewer in its own message. */
bool dshm_ahb_viewer_socket(DShmViewer *v, unsigned ext_index)
{
    uint8_t msg[16] = { };
    int sv[2];

    if (qemu_socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        return false;
    }
    qemu_set_blocking(sv[0], false, NULL);
    v->ahb_fd = sv[0];
    stw_le_p(msg, DSHM_EXT_TYPE(ext_index, DSHM_EXT_AHB_SOCKET));
    stw_le_p(msg + 2, DSHM_F_MUST);
    /* the queue closes sv[1], also when it refuses the message */
    return dshm_queue(v, msg, sizeof(msg), sv[1], true) != NULL;
}

void dshm_ahb_viewer_free(DShmViewer *v)
{
    if (v->ahb_fd >= 0) {
        close(v->ahb_fd);
        v->ahb_fd = -1;
    }
}

/* The buffer follows its region's id; a full socket is the viewer's fault. */
bool dshm_ahb_lend(DShmViewer *v, const DShmRegion *r)
{
    uint8_t head[8];
    int ret;

    stl_le_p(head, DSHM_AHB_MAGIC);
    stl_le_p(head + 4, r->id);
    if (v->ahb_fd < 0 || send(v->ahb_fd, head, sizeof(head), MSG_NOSIGNAL) !=
        sizeof(head)) {
        return false;
    }
    ret = AHardwareBuffer_sendHandleToUnixSocket(
        (AHardwareBuffer *)(intptr_t)r->gpu_slot.handle, v->ahb_fd);
    return ret == 0;
}

static int ahb_draw_worker(void *opaque)
{
    AhbDraw *d = opaque;
    AHardwareBuffer_Desc desc;
    uint32_t *dst;
    int ret;

    g_mutex_lock(&hold_lock);
    while (hold) {
        g_cond_wait(&hold_cond, &hold_lock);
    }
    g_mutex_unlock(&hold_lock);
    AHardwareBuffer_describe(d->buffer, &desc);
    ret = AHardwareBuffer_lock(d->buffer, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
                               -1, NULL, (void **)&dst);
    if (ret) {
        return ret;
    }
    for (uint32_t y = 0; y < d->height; y++) {
        const uint32_t *src = d->pixels + (size_t)y * d->width;
        uint32_t *row = dst + (size_t)y * desc.stride;

        /* The reference frame's B, G, R, X bytes become R, G, B, opaque. */
        for (uint32_t x = 0; x < d->width; x++) {
            uint32_t p = src[x];

            row[x] = 0xff000000u | (p & 0xff00u) | (p & 0xffu) << 16 |
                     (p >> 16 & 0xffu);
        }
    }
    /* No fence: this returns once the buffer's contents are final. */
    return AHardwareBuffer_unlock(d->buffer, NULL);
}

static void ahb_draw_done(void *opaque, int ret)
{
    AhbDraw *d = opaque;

    d->done(d->opaque, ret == 0);
    AHardwareBuffer_release(d->buffer);
    g_free(d->pixels);
    g_free(d);
    draws--;
}

/* Fill the buffer from a copy of the frame: the head goes on sampling. */
void dshm_ahb_draw(int64_t handle, const uint32_t *ref, size_t ref_stride,
                   uint32_t width, uint32_t height,
                   void (*done)(void *opaque, bool ok), void *opaque)
{
    AhbDraw *d = g_new0(AhbDraw, 1);

    d->buffer = (AHardwareBuffer *)(intptr_t)handle;
    AHardwareBuffer_acquire(d->buffer);
    d->width = width;
    d->height = height;
    d->pixels = g_malloc((size_t)width * height * 4);
    for (uint32_t y = 0; y < height; y++) {
        memcpy(d->pixels + (size_t)y * width,
               (const uint8_t *)ref + y * ref_stride, (size_t)width * 4);
    }
    d->done = done;
    d->opaque = opaque;
    draws++;
    thread_pool_submit_aio(ahb_draw_worker, d, ahb_draw_done, d);
}

/* Let the workers finish before the producer goes. */
void dshm_ahb_stop(void)
{
    dshm_ahb_test_hold(false);
    while (draws) {
        aio_poll(qemu_get_aio_context(), true);
    }
}

/* qemu.test holds the workers to test a viewer leaving while one is out. */
void dshm_ahb_test_hold(bool on)
{
    g_mutex_lock(&hold_lock);
    hold = on;
    g_cond_broadcast(&hold_cond);
    g_mutex_unlock(&hold_lock);
}
