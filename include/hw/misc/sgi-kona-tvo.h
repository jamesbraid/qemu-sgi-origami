/* SPDX-License-Identifier: BSD-3-Clause */
/* The TVO option board of a DG5-2; see hw/misc/sgi-kona-tvo.c. */
#ifndef HW_MISC_SGI_KONA_TVO_H
#define HW_MISC_SGI_KONA_TVO_H

#include "hw/i2c/i2c.h"
#include "qom/object.h"

#define TYPE_SGI_KONA_TVO "sgi-kona-tvo"
OBJECT_DECLARE_SIMPLE_TYPE(SGIKonaTvoState, SGI_KONA_TVO)

/* The engine's display-bus callbacks: 1 when the board has the register. */
int sgi_kona_tvo_bus_read(void *opaque, uint32_t addr, uint32_t *data);
int sgi_kona_tvo_bus_write(void *opaque, uint32_t addr, uint32_t data);

#endif
