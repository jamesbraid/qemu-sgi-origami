/* SPDX-License-Identifier: BSD-3-Clause */
/* What sgi-sn1-router adds when an SN2 node reaches it; see sn1-router.rst. */
#ifndef HW_MISC_SGI_SN1_ROUTER_SN2_H
#define HW_MISC_SGI_SN1_ROUTER_SN2_H

#include "chardev/char-fe.h"
#include "hw/misc/sgi-sn1-router.h"

/* Register 0 as a SHub asks for it: bit 32 of the request address. */
#define SGI_SN1_ROUTER_SN2_CHIP_WORD (UINT64_C(1) << 32)

#define SGI_SN1_ROUTER_SN2_RX_SIZE 256

typedef struct SGISN1RouterSN2 {
    bool enabled;
    CharFrontend chr;
    /* Reply bytes from the L1, and the word the PROM is looking at. */
    uint8_t rx[SGI_SN1_ROUTER_SN2_RX_SIZE];
    uint32_t rx_len;
    uint64_t rx_word;
    bool rx_full;
    /* Not migrated: only keeps the log to one line. */
    bool no_l1_noted;
    uint64_t port_word;
    uint64_t port_status[SGI_SN1_ROUTER_PORTS];
} SGISN1RouterSN2;

typedef enum SGISN1RouterSN2Result {
    SGI_SN1_ROUTER_SN2_UNHANDLED,
    SGI_SN1_ROUTER_SN2_OK,
    SGI_SN1_ROUTER_SN2_REFUSED,
} SGISN1RouterSN2Result;

extern const VMStateDescription vmstate_sgi_sn1_router_sn2;

void sgi_sn1_router_sn2_enable(SGISN1RouterSN2 *sn2);
bool sgi_sn1_router_sn2_realize(SGISN1RouterSN2 *sn2, Error **errp);
void sgi_sn1_router_sn2_reset(SGISN1RouterSN2 *sn2);
SGISN1RouterSN2Result sgi_sn1_router_sn2_access(SGISN1RouterSN2 *sn2,
    SGINetPacket *packet, SGINetPacketFailure *failure);

#endif
