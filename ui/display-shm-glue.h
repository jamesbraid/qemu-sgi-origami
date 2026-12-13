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
    uint32_t width, height, mhz;
    /* A source's own reference frame, copied into the producer's at a sample. */
    uint32_t *ref;
    size_t ref_stride;
    unsigned long *changed;     /* its lines that differ, this sample */
    bool in_sample;
    bool sample_ended;
    bool deferred;
    bool waiting_retrace;
    bool unsampled;             /* marked since the source last sampled */
    QEMUBH *bh;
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

void dshm_dcl_mouse_set(DisplayChangeListener *dcl, int x, int y, bool on);
void dshm_dcl_cursor_define(DisplayChangeListener *dcl, QEMUCursor *c);

#endif
