/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Arsenic, the Visual Workstation display back end. */
#ifndef HW_I386_SGI_SGI_ARSENIC_H
#define HW_I386_SGI_SGI_ARSENIC_H

#include "hw/core/sysbus.h"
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

#endif
