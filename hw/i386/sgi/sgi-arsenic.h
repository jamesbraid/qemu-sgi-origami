/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Arsenic, the Visual Workstation display back end (register stub). */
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

#endif
