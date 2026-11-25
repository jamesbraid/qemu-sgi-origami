/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_DISPLAY_SGI_GR2_H
#define HW_DISPLAY_SGI_GR2_H

#include "hw/core/qdev.h"

#define TYPE_SGI_GR2 "sgi-gr2"

/* Let the MC's graphics DMA reach the HQ2 port of the window at @base. */
bool sgi_gr2_gdma_register(DeviceState *dev, uint32_t base);

#endif
