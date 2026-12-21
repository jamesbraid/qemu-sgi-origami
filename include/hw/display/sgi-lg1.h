/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_DISPLAY_SGI_LG1_H
#define HW_DISPLAY_SGI_LG1_H

#include "hw/core/qdev.h"

#define TYPE_SGI_LG1 "sgi-lg1"

/* The console of an Indigo Entry board: 1024 by 768 lines of 0x00RRGGBB. */
typedef struct SGILg1Scanout SGILg1Scanout;
typedef void (*SGILg1ResolveFn)(void *opaque, unsigned line, uint32_t *dst);

/* Called by rust/hw/misc/sgi-lg1 when it realizes. */
SGILg1Scanout *sgi_lg1_scanout_new(DeviceState *dev, SGILg1ResolveFn resolve,
                                   void *opaque);
void sgi_lg1_scanout_invalidate(SGILg1Scanout *l, int first, int count);
/* Where the guest has put the cursor glyph's top-left corner, or hid it. */
void sgi_lg1_scanout_cursor(SGILg1Scanout *l, bool shown, int x, int y);

/* Let the MC's or PIC1's graphics DMA reach the port in GIO window @base. */
bool sgi_lg1_gdma_register(DeviceState *dev, uint32_t base, uint32_t size);

/* In rust/hw/misc/sgi-lg1: one line of a DMA at @off in the board's window. */
bool sgi_lg1_gdma(DeviceState *dev, uint32_t off, uint8_t *data, uint32_t len,
                  bool to_board);

#endif
