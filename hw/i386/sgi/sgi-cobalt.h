/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Cobalt, the Visual Workstation system chip (rust/hw/i386/sgi-cobalt). */
#ifndef HW_I386_SGI_SGI_COBALT_H
#define HW_I386_SGI_SGI_COBALT_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_COBALT "sgi-cobalt"
OBJECT_DECLARE_SIMPLE_TYPE(SGICobaltState, SGI_COBALT)

/* sysbus MMIO region indices and the physical addresses the machine maps. */
#define SGI_COBALT_MMIO_IC 0
#define SGI_COBALT_MMIO_CPU 1
#define SGI_COBALT_MMIO_MC 2
#define SGI_COBALT_CPU_BASE 0xc2000000
#define SGI_COBALT_IC_BASE 0xc4000000
#define SGI_COBALT_MC_BASE 0xc6000000

/* Interrupt controller entries, and so GPIO inputs, numbered 0 to 29. */
#define SGI_COBALT_LINES 30

#endif
