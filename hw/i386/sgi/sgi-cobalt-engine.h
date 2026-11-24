/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Cobalt rendering engine (sgi-cobalt-engine.c). */
#ifndef HW_I386_SGI_SGI_COBALT_ENGINE_H
#define HW_I386_SGI_SGI_COBALT_ENGINE_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_COBALT_ENGINE "sgi-cobalt-engine"
OBJECT_DECLARE_SIMPLE_TYPE(SGICobaltEngineState, SGI_COBALT_ENGINE)

/* Sysbus MMIO regions and where the machine maps them. */
#define SGI_COBALT_ENGINE_MMIO_REGS 0
#define SGI_COBALT_ENGINE_REGS_BASE 0xc8000000
/*
 * The CPU's windows onto the buffers with descriptor ids 0 (the packet pool),
 * 2 (the front buffer), 5 (the overlay) and 6 (its back buffer), each 16 MiB
 * at 0x80000000 + (id << 24), and the pool's second view at 0xc0000000.
 */
#define SGI_COBALT_ENGINE_MMIO_POOL 1
#define SGI_COBALT_ENGINE_MMIO_FRONT 2
#define SGI_COBALT_ENGINE_MMIO_OVERLAY 3
#define SGI_COBALT_ENGINE_MMIO_OVERLAY_BACK 4
#define SGI_COBALT_ENGINE_MMIO_POOL_FLUSH 5
#define SGI_COBALT_ENGINE_APERTURE_BASE(id) (0x80000000u + ((id) << 24))
#define SGI_COBALT_ENGINE_POOL_FLUSH_BASE 0xc0000000u

/* The sysbus interrupt is the engine interrupt, Cobalt entry 25. */
#define SGI_COBALT_ENGINE_LINE 25

#define SGI_COBALT_ENGINE_WINDOW_SIZE 0x19000
#define SGI_COBALT_ENGINE_APERTURE_SIZE 0x1000000
#define SGI_COBALT_ENGINE_WINDOWS 5

#endif
