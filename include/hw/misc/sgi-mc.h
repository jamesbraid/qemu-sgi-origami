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
/* The bus-error interrupt: high while a GIO error is latched and enabled. */
#define SGI_MC_OUT_BUS_ERROR      8
/* Graphics reset: high while cpuctrl0.grr is clear. */
#define SGI_MC_OUT_GFX_RESET      9

/* The RAM the banks are cut from, given before realize; do not map it. */
void sgi_mc_set_ram(SGIMCState *s, MemoryRegion *ram);

/* No board answered a GIO access at @addr: latch the time-out and IRQ. */
void sgi_mc_gio_timeout(SGIMCState *s, uint64_t addr);

/* A board's side of the graphics DMA: one call per line; false refuses it. */
typedef struct SGIMCGdmaOps {
    bool (*write)(void *opaque, uint32_t gio_addr, const uint8_t *data,
                  uint32_t len);
    bool (*read)(void *opaque, uint32_t gio_addr, uint8_t *data, uint32_t len);
} SGIMCGdmaOps;

/* Register the GIO window a board answers the engine at; false if refused. */
bool sgi_mc_gdma_register_target(SGIMCState *s, uint32_t base, uint32_t size,
                                 const SGIMCGdmaOps *ops, void *opaque);

#endif
