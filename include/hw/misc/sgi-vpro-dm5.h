/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The DM5 option of a VPro board: the video breakout box's slave behind the
 * display option port. See hw/misc/sgi-vpro-dm5.c.
 */
#ifndef HW_MISC_SGI_VPRO_DM5_H
#define HW_MISC_SGI_VPRO_DM5_H

#include "hw/i2c/i2c.h"
#include "qom/object.h"

#define TYPE_SGI_VPRO_DM5 "sgi-vpro-dm5"
OBJECT_DECLARE_SIMPLE_TYPE(SGIVproDm5State, SGI_VPRO_DM5)

/*
 * The engine's option-port callbacks, which a processor's store reaches
 * without the big lock: each is 1 when the box took the byte.
 */
int sgi_vpro_dm5_start(void *opaque, uint8_t byte);
int sgi_vpro_dm5_send(void *opaque, uint8_t byte);
int sgi_vpro_dm5_receive(void *opaque, uint8_t *byte);
void sgi_vpro_dm5_stop(void *opaque);

#endif
