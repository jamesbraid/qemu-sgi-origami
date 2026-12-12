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
#include "qapi/error.h"
#include "qemu/main-loop.h"
#include "qemu/sockets.h"
#include "ui/display-shm-priv.h"

typedef struct AhbDraw {
    AHardwareBuffer *buffer;
    uint32_t width, height;
    uint32_t *pixels;           /* a copy of the reference frame, tight rows */
    char *failure;              /* set by the worker; NULL when it filled it */
    void (*done)(void *opaque, const char *failure);
    void *opaque;
} AhbDraw;

static unsigned draws;
static GMutex hold_lock;
static GCond hold_cond;
static bool hold;

/* Write-often first, then write-rarely: the viewer takes either. */
static const uint64_t cpu_write[] = {
    AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
    AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY,
};

static void desc_append(GString *s, const AHardwareBuffer_Desc *d)
{
    g_string_append_printf(s, "%ux%u layers %u format %u usage 0x%" PRIx64,
                           d->width, d->height, d->layers, d->format,
                           d->usage);
}

/* readable: x-test viewers read the pixels back on the CPU. */
bool dshm_ahb_slot_new(uint32_t width, uint32_t height, bool readable,
                       DisplayShmGpuSlot *out, Error **errp)
{
    g_autoptr(GString) why = g_string_new(NULL);

    for (unsigned i = 0; i < ARRAY_SIZE(cpu_write); i++) {
        AHardwareBuffer_Desc want = {
            .width = width,
            .height = height,
            .layers = 1,
            .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
            .usage = cpu_write[i] | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                     (readable ? AHARDWAREBUFFER_USAGE_CPU_READ_RARELY : 0),
        };
        AHardwareBuffer_Desc got;
        AHardwareBuffer *buffer;
        uint64_t cpu;
        int ret;

        g_string_append(why, i ? "; " : "");
        desc_append(why, &want);
        if (!AHardwareBuffer_isSupported(&want)) {
            g_string_append(why, ": not supported");
            continue;
        }
        ret = AHardwareBuffer_allocate(&want, &buffer);
        if (ret) {
            g_string_append_printf(why, ": allocate returned %d", ret);
            continue;
        }
        AHardwareBuffer_describe(buffer, &got);
        /* the viewer's own rule for a buffer's usage */
        cpu = got.usage & AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK;
        if (got.width != width || got.height != height || got.stride < width ||
            got.format != want.format ||
            (cpu != AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY &&
             cpu != AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN) ||
            !(got.usage & AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE)) {
            g_string_append_printf(why, ": got width %u height %u stride %u "
                                   "format %u usage 0x%" PRIx64,
                                   got.width, got.height, got.stride,
                                   got.format, got.usage);
            AHardwareBuffer_release(buffer);
            continue;
        }
        *out = (DisplayShmGpuSlot) {
            .kind = DSHM_GPU_AHB, .width = width, .height = height,
            .stride = got.stride * 4, .fourcc = DSHM_FOURCC_AB24,
            .handle = (intptr_t)buffer, .fence = -1,
        };
        return true;
    }
    error_setg(errp, "no buffer: %s", why->str);
    return false;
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
    uint64_t usage;
    uint32_t *dst;
    int ret;

    g_mutex_lock(&hold_lock);
    while (hold) {
        g_cond_wait(&hold_cond, &hold_lock);
    }
    g_mutex_unlock(&hold_lock);
    AHardwareBuffer_describe(d->buffer, &desc);
    /* a lock may ask for no more than the buffer was made with */
    usage = desc.usage & AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    ret = AHardwareBuffer_lock(d->buffer, usage, -1, NULL, (void **)&dst);
    if (ret) {
        d->failure = g_strdup_printf("filling a buffer: lock for write "
                                     "returned %d (buffer usage 0x%" PRIx64
                                     ", lock 0x%" PRIx64 ")", ret, desc.usage,
                                     usage);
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
    ret = AHardwareBuffer_unlock(d->buffer, NULL);
    if (ret) {
        d->failure = g_strdup_printf("filling a buffer: unlock returned %d",
                                     ret);
    }
    return ret;
}

static void ahb_draw_done(void *opaque, int ret)
{
    AhbDraw *d = opaque;

    const char *failure = NULL;

    if (ret) {
        failure = d->failure ?: "the worker did not run";
    }
    d->done(d->opaque, failure);
    AHardwareBuffer_release(d->buffer);
    g_free(d->failure);
    g_free(d->pixels);
    g_free(d);
    draws--;
}

/* Fill the buffer from a copy of the frame: the head goes on sampling. */
void dshm_ahb_draw(int64_t handle, const uint32_t *ref, size_t ref_stride,
                   uint32_t width, uint32_t height,
                   void (*done)(void *opaque, const char *failure),
                   void *opaque)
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
