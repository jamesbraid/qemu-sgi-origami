/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The heads of qemu.test, version 1, offered by a device started with x-test:
 * each draws a picture that is a pure function of the stimuli it was sent, so
 * a conformance suite can tell what it was shown. The producer crate passes
 * every stimulus here and owns the rest of the extension.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qemu/thread.h"
#include "ui/display-shm-glue.h"
#include "ui/display-shm-proto.h"
#ifdef CONFIG_LINUX
#include "qemu/memfd.h"
#include <sys/mman.h>
#endif

/*
 * The test heads' GPU images: memfds, pagefile sections or IOSurfaces. Android
 * has none: the producer draws its own images from the head's CPU frame.
 */
#if (defined(CONFIG_LINUX) && !defined(CONFIG_ANDROID_AHB)) || \
    defined(CONFIG_DARWIN) || defined(_WIN32)
#define TEST_GPU 1
#endif

#define TEST_W 128
#define TEST_H 64
#define TEST_HEADS 32
#define TEST_IMAGES 24

/*
 * A memfd, a pagefile section on Windows or an IOSurface on macOS, standing in
 * for a GPU image: the protocol carries the handle only.
 */
typedef struct TestImage {
    uint32_t id;
#ifdef _WIN32
    HANDLE h;
#else
    int fd;
#endif
    uint8_t *map;
    size_t size;
    uint32_t stride;
    void *surface;              /* macOS */
} TestImage;

typedef struct TestHead {
    DShmHead *h;
    TestImage image[TEST_IMAGES];
    uint32_t pattern;
    uint64_t seed;
    uint32_t step;
    uint32_t mark_delay_us;     /* control 4: the next mark comes from a thread */
    bool gpu_wait;              /* stimulus 7: the GPU is still opening */
} TestHead;

static TestHead *test_heads[TEST_HEADS];

static TestHead *test_by_number(uint32_t head)
{
    for (unsigned i = 0; i < TEST_HEADS; i++) {
        if (test_heads[i] && test_heads[i]->h->idx == head) {
            return test_heads[i];
        }
    }
    return NULL;
}

/* ---- The pictures ------------------------------------------------------ */

static uint64_t fnv(uint64_t seed, uint32_t y, uint32_t s)
{
    uint64_t h = 0xcbf29ce484222325ull;
    uint8_t b[16];

    stq_le_p(b, seed);
    stl_le_p(b + 8, y);
    stl_le_p(b + 12, s);
    for (unsigned i = 0; i < sizeof(b); i++) {
        h = (h ^ b[i]) * 0x100000001b3ull;
    }
    return h;
}

static uint32_t pixel(const TestHead *t, unsigned y)
{
    unsigned hgt = t->h->height;

    switch (t->pattern) {
    case 1:
        return (t->seed * 2654435761ull + t->step) & 0xffffff;
    case 2:
        return ((y + (uint64_t)t->step * 8) % hgt) < 8 ? 0xffffff : 0;
    case 3: {
        int64_t s = (int64_t)t->step - (((int64_t)t->step - (y % 7)) % 7 +
                                        7) % 7;

        /* the largest s <= step with s mod 7 == y mod 7 */
        if (s < 0) {
            return 0;
        }
        return fnv(t->seed, y, s) & 0xffffff;
    }
    default:
        return 0;
    }
}

static void test_resolve(void *opaque, unsigned y, uint32_t *dst)
{
    TestHead *t = opaque;
    uint32_t p = pixel(t, y);

    for (unsigned x = 0; x < t->h->width; x++) {
        dst[x] = p;
    }
    if (y == 0) {
        for (unsigned i = 0; i < 8 && i < t->h->width; i++) {
            dst[i] = (t->step >> (4 * i)) & 0xf;
        }
    }
}

/* The 10-bit line: each 8-bit channel, then two set bits; black stays 0. */
static void test_resolve10(void *opaque, unsigned y, uint32_t *dst)
{
    TestHead *t = opaque;

    test_resolve(opaque, y, dst);
    for (unsigned x = 0; x < t->h->width; x++) {
        uint32_t p = dst[x];

        dst[x] = !p ? 0 : ((((p & 0xff) << 2) | 3) << 20) |
                 (((((p >> 8) & 0xff) << 2) | 3) << 10) |
                 ((((p >> 16) & 0xff) << 2) | 3);
    }
}

#ifdef TEST_GPU
/* Make the image's memory and the slot that lends it. */
static bool test_image_make(TestImage *im, uint32_t w, uint32_t hgt,
                            DisplayShmGpuSlot *out)
{
#ifdef CONFIG_DARWIN
    if (!dshm_mach_test_surface_new(w, hgt, out, &im->surface)) {
        return false;
    }
    im->stride = out->stride;
    return true;
#else
    uint32_t stride = ROUND_UP(w * 4, 256);
    size_t size = (size_t)stride * hgt;
#ifdef _WIN32
    HANDLE self = GetCurrentProcess(), dup, fence, fence_dup;

    im->h = CreateFileMapping(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                              size >> 32, size & 0xffffffff, NULL);
    im->map = im->h ? MapViewOfFile(im->h, FILE_MAP_ALL_ACCESS, 0, 0, size)
                    : NULL;
    /* an event stands in for the shared fence */
    fence = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!im->map || !fence ||
        !DuplicateHandle(self, im->h, self, &dup, 0, FALSE,
                         DUPLICATE_SAME_ACCESS) ||
        !DuplicateHandle(self, fence, self, &fence_dup, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
        if (im->map) {
            UnmapViewOfFile(im->map);
        }
        if (im->h) {
            CloseHandle(im->h);
        }
        if (fence) {
            CloseHandle(fence);
        }
        return false;
    }
    CloseHandle(fence);
    *out = (DisplayShmGpuSlot) {
        .kind = DSHM_GPU_WIN32, .width = w, .height = hgt, .stride = stride,
        .fourcc = DSHM_FOURCC_XR24, .handle = (intptr_t)dup,
        .fence = (intptr_t)fence_dup, .adapter_luid = 0x7256,
    };
#else
    int fd = qemu_memfd_create("dshm-gpu", size, false, 0, 0, NULL);

    if (fd < 0) {
        return false;
    }
    im->map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (im->map == MAP_FAILED) {
        close(fd);
        return false;
    }
    im->fd = fd;
    *out = (DisplayShmGpuSlot) {
        .kind = DSHM_GPU_DMABUF, .width = w, .height = hgt, .stride = stride,
        .fourcc = DSHM_FOURCC_XR24, .handle = qemu_dup(fd), .fence = -1,
    };
#endif
    im->size = size;
    im->stride = stride;
    return out->handle >= 0;
#endif
}

static bool test_gpu_slot_new(void *opaque, uint32_t id, uint32_t w,
                              uint32_t hgt, DisplayShmGpuSlot *out)
{
    TestHead *t = opaque;

    for (unsigned i = 0; i < TEST_IMAGES; i++) {
        TestImage *im = &t->image[i];

        if (!im->id) {
            *im = (TestImage) { };
            if (!test_image_make(im, w, hgt, out)) {
                return false;
            }
            im->id = id;
            return true;
        }
    }
    return false;
}

static void test_gpu_image_free(TestImage *im)
{
#ifdef CONFIG_DARWIN
    dshm_mach_test_surface_free(im->surface);
#elif defined(_WIN32)
    UnmapViewOfFile(im->map);
    CloseHandle(im->h);
#else
    munmap(im->map, im->size);
    close(im->fd);
#endif
    *im = (TestImage) { };
}

static void test_gpu_slot_free(void *opaque, uint32_t id)
{
    TestHead *t = opaque;

    for (unsigned i = 0; i < TEST_IMAGES; i++) {
        if (t->image[i].id == id) {
            test_gpu_image_free(&t->image[i]);
        }
    }
}

static bool test_gpu_ready(void *opaque)
{
    return !((TestHead *)opaque)->gpu_wait;
}

/* The "GPU" draws the head's picture at once. */
static DShmCompose test_gpu_compose(void *opaque, uint32_t id,
                                    void (*done)(void *done_opaque, bool ok),
                                    void *done_opaque)
{
    TestHead *t = opaque;

    switch (dshm_test_compose_mode(t->h->d)) {
    case 1:
        return DSHM_COMPOSE_RESIZING;
    case 2:
        return DSHM_COMPOSE_FAILED;
    }
    for (unsigned i = 0; i < TEST_IMAGES; i++) {
        TestImage *im = &t->image[i];
        uint8_t *map;

        if (im->id != id) {
            continue;
        }
#ifdef CONFIG_DARWIN
        map = dshm_mach_test_surface_lock(im->surface);
#else
        map = im->map;
#endif
        for (unsigned y = 0; y < t->h->height; y++) {
            test_resolve(t, y, (uint32_t *)(map + (size_t)y * im->stride));
        }
#ifdef CONFIG_DARWIN
        dshm_mach_test_surface_unlock(im->surface);
#endif
        done(done_opaque, true);
        return DSHM_COMPOSE_QUEUED;
    }
    return DSHM_COMPOSE_FAILED;
}

static const DShmGpuOps test_gpu_ops = {
    .slot_new = test_gpu_slot_new,
    .slot_free = test_gpu_slot_free,
    .ready = test_gpu_ready,
    .compose = test_gpu_compose,
};
#endif

static void test_sample(void *opaque)
{
    TestHead *t = opaque;

    if (t->h->wide) {
        dshm_head_sample_marks_wide(t->h, test_resolve, test_resolve10, t);
    } else {
        dshm_head_sample_marks(t->h, test_resolve, t);
    }
}

static const DShmSourceOps test_ops = { .sample = test_sample };

static void test_head_free(TestHead *t)
{
    for (unsigned i = 0; i < TEST_HEADS; i++) {
        if (test_heads[i] == t) {
            test_heads[i] = NULL;
        }
    }
    dshm_head_remove(t->h);
    g_free(t);
}

static void test_head_new(DisplayShm *d)
{
    TestHead *t = g_new0(TestHead, 1);
    unsigned slot = 0;

    while (slot < TEST_HEADS && test_heads[slot]) {
        slot++;
    }
    t->pattern = 1;
    t->h = dshm_head_new(d, NULL, &test_ops, t, "test");
    t->h->fresh = true;
    dshm_head_set_steerable(t->h, true);
    dshm_head_set_mode_owned(t->h, TEST_W, TEST_H, 60000);
#ifdef TEST_GPU
    dshm_head_set_gpu(t->h, &test_gpu_ops);
#endif
    if (slot < TEST_HEADS) {
        dshm_head_announce(t->h);
    }
    if (!t->h->oh) {
        warn_report("display-shm: no room for a test head");
        test_head_free(t);
        return;
    }
    test_heads[slot] = t;
}

void dshm_test_head_add(DisplayShm *d)
{
    test_head_new(d);
}

void dshm_test_stop(void)
{
    for (unsigned i = 0; i < TEST_HEADS; i++) {
        if (test_heads[i]) {
            test_head_free(test_heads[i]);
        }
    }
}

/* ---- Stimulus ---------------------------------------------------------- */

typedef struct TestMark {
    OdpHead *oh;
    uint32_t lines, delay_us;
} TestMark;

static void *mark_thread(void *opaque)
{
    TestMark *m = opaque;

    /* The bits, a pause, then the flag: a race a single thread cannot show. */
    odp_head_mark_bits(m->oh, 0, m->lines);
    g_usleep(m->delay_us);
    odp_head_mark(m->oh, 0, 0);
    g_free(m);
    return NULL;
}

static void mark_all(TestHead *t)
{
    if (t->mark_delay_us) {
        QemuThread th;
        TestMark *m = g_new(TestMark, 1);

        *m = (TestMark) { .oh = t->h->oh, .lines = t->h->height,
                          .delay_us = t->mark_delay_us };
        qemu_thread_create(&th, "dshm-mark", mark_thread, m,
                           QEMU_THREAD_DETACHED);
        t->mark_delay_us = 0;
    } else {
        dshm_head_mark(t->h, 0, t->h->height);
    }
}

void dshm_test_delay_next_mark(uint32_t head, uint32_t micros)
{
    TestHead *t = test_by_number(head);

    if (t) {
        t->mark_delay_us = MAX(micros, 1u);
    }
}

void dshm_test_stimulus(DisplayShm *d, uint32_t head, uint32_t kind,
                        uint64_t seed, uint32_t step, uint32_t arg)
{
    TestHead *t = test_by_number(head);

    if (kind == 5) {
        if (arg) {
            test_head_new(d);
        } else if (t) {
            test_head_free(t);
        }
        return;
    }
    if (kind == 9) {
        /* The producer learns its GPU's identity: linux.dmabuf version 2. */
        DisplayShmGpuAdapter a = { .render_major = 226, .render_minor = 128 };

        for (unsigned i = 0; i < 16 && !arg; i++) {
            a.device_uuid[i] = 0x10 + i;
            a.driver_uuid[i] = 0xa0 + i;
        }
        dshm_set_gpu_adapter(&a);
        return;
    }
    if (!t) {
        warn_report_once("display-shm: a stimulus names head %u, which is "
                         "not a test head; dropped", head);
        return;
    }
    switch (kind) {
    case 1:
        t->pattern = arg;
        t->seed = seed;
        t->step = step;
        mark_all(t);
        break;
    case 2:
        /* The test cursor stands for the guest's: steering follows it. */
        dshm_head_cursor_move(t->h, seed & 0xffff, (seed >> 16) & 0xffff,
                              arg != 0);
        dshm_head_guest_cursor(t->h, arg ? 1 : 0, seed & 0xffff,
                               (seed >> 16) & 0xffff);
        break;
    case 3: {
        uint32_t n = MIN(MAX(arg, 1u), 256u);
        QEMUCursor *c = cursor_alloc(n, n);

        for (uint32_t i = 0; i < n * n; i++) {
            c->data[i] = seed;
        }
        dshm_head_cursor_define(t->h, c);
        cursor_unref(c);
        break;
    }
    case 4:
        t->pattern = 1;
        t->seed = 0;
        t->step = 0;
        dshm_head_set_mode_owned(t->h, seed & 0xffff, (seed >> 16) & 0xffff,
                                 60000);
        break;
#ifdef TEST_GPU
    case 7:
        /* The GPU is opening (arg 1), or has opened and viewers may have it. */
        t->gpu_wait = arg != 0;
        t->h->lend = true;
        dshm_head_set_gpu(t->h, &test_gpu_ops);
        break;
#endif
    case 8:
        /* The head carries 10 bits (arg 1) or is 8-bit again. */
        dshm_head_set_wide(t->h, arg != 0);
        break;
#ifdef TEST_GPU
    case 10:
        /* The head can compose on its GPU (arg 1) or cannot (arg 0). */
        t->gpu_wait = false;
        t->h->lend = arg != 0;
        dshm_head_set_gpu(t->h, &test_gpu_ops);
        break;
#endif
    default:
        break;
    }
}
