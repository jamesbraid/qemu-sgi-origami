/* SPDX-License-Identifier: BSD-3-Clause */
/* The Visual Workstation's 512 KiB boot flash. */
#ifndef HW_I386_SGI_SGI_VISWS_FLASH_H
#define HW_I386_SGI_SGI_VISWS_FLASH_H

#include "qemu/units.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_VISWS_FLASH "sgi-visws-flash"
OBJECT_DECLARE_SIMPLE_TYPE(SGIVisWSFlash, SGI_VISWS_FLASH)

#define SGI_VISWS_FLASH_SIZE (512 * KiB)

#endif
