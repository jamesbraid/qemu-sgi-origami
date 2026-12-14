/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Arsenic, the Visual Workstation display back end. */
#ifndef HW_I386_SGI_SGI_ARSENIC_H
#define HW_I386_SGI_SGI_ARSENIC_H

#include "hw/core/sysbus.h"
#include "hw/display/sgi-gpu.h"
#include "ui/display-shm.h"
#include "qom/object.h"

#define TYPE_SGI_ARSENIC "sgi-arsenic"
OBJECT_DECLARE_SIMPLE_TYPE(SGIArsenicState, SGI_ARSENIC)

/* Sysbus MMIO regions and where the machine maps them. */
#define SGI_ARSENIC_MMIO_REGS 0
#define SGI_ARSENIC_MMIO_RETRACE 1
#define SGI_ARSENIC_REGS_BASE 0xd0000000
#define SGI_ARSENIC_RETRACE_BASE 0xca000000

/* The sysbus interrupt is the retrace interrupt, Cobalt entry 24. */
#define SGI_ARSENIC_RETRACE_LINE 24

/* Scan-out in rust/hw/i386/sgi-arsenic. */
#define SGI_ARSENIC_REG_WORDS (0x81000 / 4)

enum {
    SGI_ARSENIC_MODE_OFF,
    SGI_ARSENIC_MODE_OK,
    /* A plane that is on and cannot be drawn: depth, mode word, size. */
    SGI_ARSENIC_MODE_BAD_DEPTH,
    SGI_ARSENIC_MODE_BAD_WORD,
    SGI_ARSENIC_MODE_BAD_SIZE,
};
/* Planes that are enabled and not drawn. */
enum {
    SGI_ARSENIC_FLAG_OVERLAY = 1,
    SGI_ARSENIC_FLAG_DID = 2,
};

typedef struct SGIArsenicMode {
    uint32_t width, height, flags;
    uint32_t bits;          /* a pixel in memory */
    uint32_t linear;
    uint32_t address;       /* the frame buffer, or the tile list */
    uint32_t mode_word;
} SGIArsenicMode;

typedef struct SGIArsenicRows {
    uint32_t first, last;
} SGIArsenicRows;

typedef struct SGIArsenicTiming {
    uint64_t line_ns;
    uint32_t lines;
} SGIArsenicTiming;

void *sgi_arsenic_scanout_new(void);
void sgi_arsenic_scanout_free(void *sc);
void sgi_arsenic_scanout_invalidate(void *sc);
/* Returns an SGI_ARSENIC_MODE_ code. */
uint32_t sgi_arsenic_scanout_mode(const uint32_t *reg, SGIArsenicMode *mode);
/*
 * Paint the plane into dst, width * height words of 0x00RRGGBB. Returns -1
 * if no plane is drawn, 0 if no row changed, else 1 with the changed rows.
 */
int sgi_arsenic_scanout_compose(void *sc, const uint32_t *reg,
                                bool (*read)(void *opaque, uint64_t addr,
                                             uint8_t *buf, size_t len),
                                void *opaque, uint32_t *dst, size_t dst_len,
                                SGIArsenicRows *rows);
void sgi_arsenic_timing(const uint32_t *reg, SGIArsenicTiming *out);

/* The flat-panel I2C bus in rust/hw/i386/sgi-arsenic, behind register 0x010. */
typedef struct SGIArsenicPanel {
    uint32_t id, power;
    uint32_t scl_low, sda_low, dev_low;
    uint32_t phase, bits, shift, read, more;
    uint32_t dev, nbytes, tx, ptr, sensor, cmd;
    uint32_t wcr[2], dr[2];
    uint32_t event;
} SGIArsenicPanel;

size_t sgi_arsenic_panel_size(void);
void sgi_arsenic_panel_reset(SGIArsenicPanel *p, uint32_t id, bool sensor);
uint32_t sgi_arsenic_panel_read(const SGIArsenicPanel *p);
void sgi_arsenic_panel_write(SGIArsenicPanel *p, uint32_t val);
/* What the last write did on the bus, kind in 11:8 and byte in 7:0, or 0. */
uint32_t sgi_arsenic_panel_take_event(SGIArsenicPanel *p);

/* Words of the plane description a GPU compose reads in place of the registers. */
#define SGI_ARSENIC_PLANE_WORDS 1104
/*
 * The plane the registers describe, as SGI_ARSENIC_PLANE_WORDS words: the
 * geometry, the cursor, the four colour tables and the glyph. False, and
 * nothing written, where no plane is drawn.
 */
bool sgi_arsenic_plane(const uint32_t *reg, uint32_t *out);

/*
 * A GPU that composes the plane: into a viewer's own frame, or read back for
 * the console and shared memory. With one set the CPU never draws the plane.
 */
typedef struct SGIArsenicGpu {
    /* Whether a compose can be queued now. */
    bool (*usable)(void *opaque);
    /*
     * Queue a compose of the plane (SGI_ARSENIC_PLANE_WORDS words) into frame
     * and call done(done_opaque, ok) from any thread once the GPU has
     * finished it. RESIZING: the frame is another size. FAILED: the device
     * has failed, which stops the machine. Main loop.
     */
    DShmCompose (*compose)(void *opaque, const uint32_t *plane,
                           SgiGpuFrame *frame,
                           void (*done)(void *done_opaque, bool ok),
                           void *done_opaque);
    /*
     * Compose the plane into out (cap words) and call done from any thread
     * once it is written. False: not queued. Main loop.
     */
    bool (*readback)(void *opaque, const uint32_t *plane, uint32_t *out,
                     size_t cap, void (*done)(void *done_opaque, bool ok),
                     void *done_opaque);
    /* No compose is running or will call done after this returns. */
    void (*quiesce)(void *opaque);
} SGIArsenicGpu;

/* Guest RAM reads of CPU composes of the display since the GPU was set: 0. */
uint64_t sgi_arsenic_cpu_reads(SGIArsenicState *s);

/*
 * For the qtest: the plane the registers describe now, and the CPU's frame of
 * it (0x00RRGGBB, valid until the next call). False where none is drawn.
 */
bool sgi_arsenic_cpu_plane(SGIArsenicState *s, uint32_t *plane,
                           const uint32_t **frame, uint32_t *w, uint32_t *h);

/* Lend the display's viewers the frames ops composes on gpu. */
void sgi_arsenic_set_gpu(SGIArsenicState *s, SgiGpu *gpu,
                         const SGIArsenicGpu *ops, void *opaque);
/* Call settle(opaque) before each CPU compose of the plane; NULL for none. */
void sgi_arsenic_set_settle(SGIArsenicState *s, void (*settle)(void *opaque),
                            void *opaque);
/* Before the engine goes: no compose runs or will call done. */
void sgi_arsenic_clear_gpu(SGIArsenicState *s);

#endif
