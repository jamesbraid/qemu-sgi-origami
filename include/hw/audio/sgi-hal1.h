/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_AUDIO_SGI_HAL1_H
#define HW_AUDIO_SGI_HAL1_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_HAL1 "sgi-hal1"
OBJECT_DECLARE_SIMPLE_TYPE(SGIHal1State, SGI_HAL1)

/* Input line: high holds the DSP in reset (SGI_HPC1_OUT_DSP_RESET). */
#define SGI_HAL1_GPIO_RESET 0
/* Input line: any change tells a parked DSP the HPC1's registers moved. */
#define SGI_HAL1_GPIO_WAKE  1
/* Input line: the HPC1's request to the DSP's IRQA, high while asserted. */
#define SGI_HAL1_GPIO_IRQA  2

/* The first HPC1: it holds the DSP's memory and its reset control. */
void sgi_hal1_set_hpc1(SGIHal1State *s, DeviceState *hpc1);

#endif
