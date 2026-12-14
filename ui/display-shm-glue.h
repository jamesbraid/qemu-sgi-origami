/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The display-shm device's glue to the display producer crate
 * (origami_display_producer.h): what ui/display-shm.c and
 * ui/display-shm-console.c share.
 */
#ifndef UI_DISPLAY_SHM_GLUE_H
#define UI_DISPLAY_SHM_GLUE_H

#include "hw/core/qdev.h"
#include "ui/console.h"
#include "ui/display-shm.h"
#include "origami_display_producer.h"

#define TYPE_DISPLAY_SHM "display-shm"
OBJECT_DECLARE_SIMPLE_TYPE(DisplayShm, DISPLAY_SHM)

struct DShmHead {
    DisplayShm *d;              /* NULL until the producer exists */
    OdpHead *oh;                /* NULL until the head is published */
    unsigned marking;           /* marks from other threads in flight */
    unsigned idx;               /* the producer's head number */
    QemuConsole *con;
    QemuConsole *seen_con;      /* the console of an unsupported head */
    const DShmSourceOps *ops;
    void *opaque;
    char label[32];
    DisplayChangeListener dcl;
    const DisplayChangeListenerOps *dcl_ops;
    bool dcl_on;
    bool unsupported;
    bool steerable;
    uint32_t pointer_mode;      /* the DSHM_POINTER_* the producer has */
    Notifier mode_notifier;     /* the guest's pointer device changed kind */
    bool mode_on;
    bool wide;                  /* the source carries 10 bits per colour */
    bool cursor_embedded;
    bool fresh;                 /* a number no earlier head had */
    uint32_t width, height, mhz;
    /* A source's own reference frame, copied into the producer's at a sample. */
    uint32_t *ref;
    size_t ref_stride;
    unsigned long *changed;     /* its lines that differ, this sample */
    bool in_sample;
    bool sample_ended;
    bool deferred;
    /* The board's GPU (dshm_head_set_gpu) and the images made on it. */
    const DShmGpuOps *gpu;
    bool gpu_ready;
    bool lend;
    bool cpu_idle;              /* no viewer read the CPU frame at the last ask */
    uint32_t gpu_sent;          /* the ODP_GPU_* state the producer has */
    GArray *images;             /* uint32_t ids */
    bool announce_pending;      /* the main loop publishes it after its setup */
    bool removed;
};

DShmHead *dshm_head_new(DisplayShm *d, QemuConsole *con,
                        const DShmSourceOps *ops, void *opaque,
                        const char *label);
void dshm_head_announce(DShmHead *h);

bool dshm_surface_wanted(QemuConsole *con);
void dshm_surface_attach(DisplayShm *d, QemuConsole *con);
extern const DisplayChangeListenerOps dshm_head_dcl_ops;

/* The test heads and pattern source of x-test (display-shm-test.c). */
void dshm_test_head_add(DisplayShm *d);
void dshm_test_stimulus(DisplayShm *d, uint32_t head, uint32_t kind,
                        uint64_t seed, uint32_t step, uint32_t arg);
void dshm_test_delay_next_mark(uint32_t head, uint32_t micros);
void dshm_test_stop(void);
/* How the test heads' GPU composes: 0 draws, 1 has no picture now, 2 fails. */
uint32_t dshm_test_compose_mode(DisplayShm *d);
#ifdef CONFIG_DARWIN
/* IOSurfaces for the test heads' GPU images (display-shm-mach-test.c). */
bool dshm_mach_test_surface_new(uint32_t w, uint32_t h, DisplayShmGpuSlot *out,
                                void **surface);
uint8_t *dshm_mach_test_surface_lock(void *surface);
void dshm_mach_test_surface_unlock(void *surface);
void dshm_mach_test_surface_free(void *surface);
#endif

void dshm_dcl_mouse_set(DisplayChangeListener *dcl, int x, int y, bool on);
void dshm_dcl_cursor_define(DisplayChangeListener *dcl, QEMUCursor *c);

#endif
