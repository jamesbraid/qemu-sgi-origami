/* SPDX-License-Identifier: BSD-3-Clause */
/* The IO9's time-of-day chip: 32 KiB of RAM, the clock in the top bytes. */

#ifndef HW_MIPS_SGI_SGI_BOARD_TOD_H
#define HW_MIPS_SGI_SGI_BOARD_TOD_H

#include "system/memory.h"

/*
 * The IOC4's clock chip, reading host UTC. @instance_id names its RAM's
 * migration section and must differ between chips in one machine.
 */
MemoryRegion *sgi_board_tod_new(Object *owner, const char *name,
                                int instance_id);

#endif /* HW_MIPS_SGI_SGI_BOARD_TOD_H */
