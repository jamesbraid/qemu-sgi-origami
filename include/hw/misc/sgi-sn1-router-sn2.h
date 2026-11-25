/* SPDX-License-Identifier: BSD-3-Clause */
/* What sgi-sn1-router adds when an SN2 node reaches it; see sn1-router.rst. */
#ifndef HW_MISC_SGI_SN1_ROUTER_SN2_H
#define HW_MISC_SGI_SN1_ROUTER_SN2_H

#include "hw/char/serial.h"
#include "hw/misc/sgi-sn1-router.h"

/* Register 0 as a SHub asks for it: bit 32 of the request address. */
#define SGI_SN1_ROUTER_SN2_CHIP_WORD (UINT64_C(1) << 32)

typedef struct SGISN1RouterSN2 {
    bool enabled;
    SerialState serial;
    uint64_t port_word;
    uint64_t port_status[SGI_SN1_ROUTER_PORTS];
} SGISN1RouterSN2;

typedef enum SGISN1RouterSN2Result {
    SGI_SN1_ROUTER_SN2_UNHANDLED,
    SGI_SN1_ROUTER_SN2_OK,
    SGI_SN1_ROUTER_SN2_REFUSED,
} SGISN1RouterSN2Result;

extern const VMStateDescription vmstate_sgi_sn1_router_sn2;

/* Adds the "chardev" property, so call it before that is set. */
void sgi_sn1_router_sn2_enable(SGISN1RouterSN2 *sn2, Object *owner);
bool sgi_sn1_router_sn2_realize(SGISN1RouterSN2 *sn2, Error **errp);
void sgi_sn1_router_sn2_reset(SGISN1RouterSN2 *sn2);
SGISN1RouterSN2Result sgi_sn1_router_sn2_access(SGISN1RouterSN2 *sn2,
    SGINetPacket *packet, SGINetPacketFailure *failure);

#endif
