/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Cobalt rendering engine (rust/hw/i386/sgi-cobalt-engine). */
#ifndef HW_I386_SGI_SGI_COBALT_ENGINE_H
#define HW_I386_SGI_SGI_COBALT_ENGINE_H

#define TYPE_SGI_COBALT_ENGINE "sgi-cobalt-engine"

/* Sysbus MMIO regions and where the machine maps them. */
#define SGI_COBALT_ENGINE_MMIO_REGS 0
#define SGI_COBALT_ENGINE_REGS_BASE 0xc8000000
/*
 * The CPU's linear view of the front buffer. Where the machine decodes it is
 * not known, so the visws machine leaves it unmapped.
 */
#define SGI_COBALT_ENGINE_MMIO_CPU_WINDOW 1

/* The sysbus interrupt is the engine interrupt, Cobalt entry 25. */
#define SGI_COBALT_ENGINE_LINE 25

#endif
