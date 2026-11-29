/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_SGI_PIC1_H
#define HW_SGI_PIC1_H

#include "hw/core/qdev.h"
#include "hw/misc/sgi-mc.h"
#include "system/memory.h"

#define TYPE_SGI_PIC1 "sgi-pic1"
OBJECT_DECLARE_SIMPLE_TYPE(SGIPIC1State, SGI_PIC1)

/* Output lines, for qdev_connect_gpio_out(). */
/* The bus-error interrupt, the processor's INT5: high until parity_clear. */
#define SGI_PIC1_OUT_BUS_ERROR  0
/* Graphics reset: high while cpuctrl bit 15 is clear. */
#define SGI_PIC1_OUT_GFX_RESET  1

/* Input line: a rising edge says a GIO access nothing answered. */
#define SGI_PIC1_IN_GIO_TIMEOUT 0

/*
 * Give the controller the RAM its banks are cut from, before realize; the
 * machine must not map it. The bankN-mib properties add up to the RAM size.
 */
void sgi_pic1_set_ram(SGIPIC1State *s, MemoryRegion *ram);

/*
 * Register a board's GIO window for the graphics DMA with the MC's callback
 * table, called once for each descriptor. False if it is refused.
 */
bool sgi_pic1_gdma_register_target(SGIPIC1State *s, uint32_t base,
                                   uint32_t size, const SGIMCGdmaOps *ops,
                                   void *opaque);

/* The Rust side mirrors the table as two pointers, write then read. */
G_STATIC_ASSERT(sizeof(SGIMCGdmaOps) == 2 * sizeof(void *));
G_STATIC_ASSERT(offsetof(SGIMCGdmaOps, read) == sizeof(void *));

#endif
