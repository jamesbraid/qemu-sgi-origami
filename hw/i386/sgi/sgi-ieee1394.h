/* SPDX-License-Identifier: BSD-3-Clause */
/* The Visual Workstation's IEEE 1394 link, as registers only. */
#ifndef HW_I386_SGI_SGI_IEEE1394_H
#define HW_I386_SGI_SGI_IEEE1394_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_IEEE1394 "sgi-ieee1394"
OBJECT_DECLARE_SIMPLE_TYPE(SGIIEEE1394State, SGI_IEEE1394)

#define SGI_IEEE1394_BASE 0xfe000000
#define SGI_IEEE1394_SIZE 0x1000
/* The sysbus interrupt is Cobalt entry 20 and is never raised. */
#define SGI_IEEE1394_LINE 20

/* Mirror of the Rust structure; sgi_ieee1394_size() checks it. */
typedef struct SGIIEEE1394Core {
    uint32_t reg[SGI_IEEE1394_SIZE / 4];
    uint8_t phy[16];
} SGIIEEE1394Core;

size_t sgi_ieee1394_size(void);
void sgi_ieee1394_reset(SGIIEEE1394Core *s);
uint32_t sgi_ieee1394_read(const SGIIEEE1394Core *s, uint32_t off);
void sgi_ieee1394_write(SGIIEEE1394Core *s, uint32_t off, uint32_t val,
                        uint32_t lanes);

#endif
