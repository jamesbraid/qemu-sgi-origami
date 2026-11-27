/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_SGI_PIC1_H
#define HW_SGI_PIC1_H

#include "hw/core/qdev.h"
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

#endif
