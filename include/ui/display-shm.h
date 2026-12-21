/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What a source of pixels calls (docs/interop/display-shm.rst). It owns a
 * reference frame; ops->sample reports the lines that differ with
 * dshm_head_changed() and ends with dshm_head_sample_end().
 */
#ifndef UI_DISPLAY_SHM_H
#define UI_DISPLAY_SHM_H

#include "ui/console.h"

typedef struct DisplayShm DisplayShm;
typedef struct DShmHead DShmHead;

typedef struct DShmSourceOps {
    /* Sampling steps 1 to 3: acquire, take marks, produce, report. */
    void (*sample)(void *opaque);
    /* Whether a retrace will come to pace a sample; NULL: never. */
    bool (*retrace_armed)(void *opaque);
} DShmSourceOps;

/* Register a source; the device adopts it when the machine is done. */
DShmHead *dshm_head_add(QemuConsole *con, const DShmSourceOps *ops,
                        void *opaque, const char *label);
void dshm_head_remove(DShmHead *h);

extern bool dshm_producer_present;

/* Whether a device exists, so a source can skip work only one needs. */
static inline bool dshm_head_active(DShmHead *h)
{
    return dshm_producer_present && h;
}

/*
 * The head's mode and its reference frame, which the source owns until the
 * next call (NULL or 0x0: nothing shown). The source marks every line.
 */
void dshm_head_set_mode(DShmHead *h, uint32_t width, uint32_t height,
                        uint32_t refresh_mhz, uint32_t *ref, size_t stride);

/*
 * A source that has no frame of its own: the producer allocates the
 * reference frame and resolve_row fills a line of it.
 */
typedef void (*DShmResolveRow)(void *opaque, unsigned y, uint32_t *dst);
void dshm_head_set_mode_owned(DShmHead *h, uint32_t width, uint32_t height,
                              uint32_t refresh_mhz);
void dshm_head_mark(DShmHead *h, int first, int count);
void dshm_head_sample_marks(DShmHead *h, DShmResolveRow resolve,
                            void *opaque);

/*
 * A head whose source carries more than 8 bits per colour says so and samples
 * with the _wide calls. resolve10 fills x2b10g10r10 words (red low); the
 * 8-bit picture is their top 8 bits.
 */
typedef void (*DShmResolveRow10)(void *opaque, unsigned y, uint32_t *dst);
void dshm_head_set_wide(DShmHead *h, bool wide);
void dshm_head_sample_marks_wide(DShmHead *h, DShmResolveRow resolve,
                                 DShmResolveRow10 resolve10, void *opaque);

/* A line was marked: any thread, after the mark's store. */
void dshm_head_marked(DShmHead *h);
/*
 * From the sample hook: the sample then ends in dshm_head_sample_resume().
 * The lines it will publish are the ones marked before this call.
 */
void dshm_head_sample_defer(DShmHead *h);
/* Main loop: run finish() as the rest of the deferred sample, then end it. */
void dshm_head_sample_resume(DShmHead *h, void (*finish)(void *opaque),
                             void *opaque);
/* Lines first .. first + count - 1 differed from the reference frame. */
void dshm_head_changed(DShmHead *h, int first, int count);
/* Sampling step 4, also for an update someone else asked for. */
void dshm_head_sample_end(DShmHead *h);
/* The source's retrace fired, or its timer stopped. */
void dshm_head_retrace(DShmHead *h);
void dshm_head_retrace_stopped(DShmHead *h);

/*
 * Board GPU images: the head makes the images its GPU composes into, and
 * the producer lends them to a viewer and never maps one. Main loop only.
 */
typedef enum DisplayShmGpuKind {
    DSHM_GPU_NONE,
    DSHM_GPU_DMABUF,
    DSHM_GPU_IOSURFACE,
    DSHM_GPU_WIN32,
    DSHM_GPU_AHB,
} DisplayShmGpuKind;

/*
 * Whether handle names an image. An arm64 AHardwareBuffer pointer is tagged in
 * its top byte, so it reads as negative.
 */
static inline bool dshm_gpu_handle_ok(DisplayShmGpuKind kind, int64_t handle)
{
    switch (kind) {
    case DSHM_GPU_DMABUF:
        return handle >= 0;
    case DSHM_GPU_AHB:
        return handle != 0;
    case DSHM_GPU_IOSURFACE:
    case DSHM_GPU_WIN32:
        return handle > 0;
    default:
        return false;
    }
}

typedef struct DisplayShmGpuSlot {
    DisplayShmGpuKind kind;
    uint32_t width, height, stride, fourcc;
    uint64_t modifier;
    /* fd, Mach port, HANDLE or AHardwareBuffer pointer; the producer's */
    int64_t handle;
    /*
     * The head waits on its GPU itself. Windows also lends this shared fence
     * HANDLE (the producer's; 0 or less for none) so the viewer may wait.
     */
    int64_t fence;
    uint64_t adapter_luid;      /* Windows: the GPU's LUID */
    uint64_t fence_value;
} DisplayShmGpuSlot;

/* What a board did with a request to compose. */
typedef enum DShmCompose {
    DSHM_COMPOSE_QUEUED,    /* started: done will run */
    DSHM_COMPOSE_RESIZING,  /* no picture of the image's size now: no error */
    DSHM_COMPOSE_FAILED,    /* could not: the viewer's GPU images fail */
} DShmCompose;

typedef struct DShmGpuOps {
    /* Make image id for the head's mode; the producer owns out->handle. */
    bool (*slot_new)(void *opaque, uint32_t id, uint32_t width,
                     uint32_t height, DisplayShmGpuSlot *out);
    /* No viewer holds the image: destroy it. Not called after remove. */
    void (*slot_free)(void *opaque, uint32_t id);
    /* Optional: false while the GPU is still opening. */
    bool (*ready)(void *opaque);
    /*
     * Compose the head's picture into image id. Only QUEUED runs done, on any
     * thread, and never after dshm_head_set_gpu(NULL).
     */
    DShmCompose (*compose)(void *opaque, uint32_t id,
                           void (*done)(void *done_opaque, bool ok),
                           void *done_opaque);
} DShmGpuOps;

/* The head's GPU, or NULL for none: its images are freed. */
void dshm_head_set_gpu(DShmHead *h, const DShmGpuOps *ops);
/*
 * Whether the head can compose on its GPU now. Without, a viewer on its
 * images has its connection ended and none joins; with, they may again.
 */
void dshm_head_set_lend(DShmHead *h, bool lend);

/*
 * The adapter the head's GPU images live on, for a viewer to match against
 * its own; until it is set images go to any viewer. A NULL or all-zero
 * device UUID is ignored.
 */
typedef struct DisplayShmGpuAdapter {
    uint8_t device_uuid[16], driver_uuid[16];
    uint32_t render_major, render_minor;
    uint64_t luid;              /* Windows */
} DisplayShmGpuAdapter;
void dshm_set_gpu_adapter(const DisplayShmGpuAdapter *adapter);
/* The GPU has finished opening: viewers refused only for want of it get it. */
void dshm_head_gpu_ready(DShmHead *h);
/* Whether a viewer reads the CPU frame, so the source must keep it current. */
bool dshm_head_cpu_wanted(DShmHead *h);
/* Whether a viewer holds the head's GPU images, to be composed into. */
bool dshm_head_gpu_wanted(DShmHead *h);

/* The source reports where the guest drew its cursor, so ABS can steer. */
void dshm_head_set_steerable(DShmHead *h, bool steerable);
/* The source draws its cursor into the pixels it resolves. */
void dshm_head_set_cursor_embedded(DShmHead *h, bool embedded);

void dshm_head_cursor_move(DShmHead *h, int x, int y, bool on);
void dshm_head_cursor_define(DShmHead *h, QEMUCursor *c);
/*
 * Where the guest drew its cursor: kind 1 hot spot, 2 glyph top-left, 0 none.
 * False if the head is not published, so nothing was told.
 */
bool dshm_head_guest_cursor(DShmHead *h, unsigned kind, int x, int y);

#endif
