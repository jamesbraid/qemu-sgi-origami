/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_SGI_MC_H
#define HW_SGI_MC_H

#include "hw/core/qdev.h"
#include "system/memory.h"

#define TYPE_SGI_MC "sgi-mc"
OBJECT_DECLARE_SIMPLE_TYPE(SGIMCState, SGI_MC)

/* Output lines of the controller, for qdev_connect_gpio_out(). */
#define SGI_MC_OUT_DMA_DONE       6
#define SGI_MC_OUT_RESET_REQUEST  7

/* The RAM the banks are cut from, given before realize; do not map it. */
void sgi_mc_set_ram(SGIMCState *s, MemoryRegion *ram);

#endif
