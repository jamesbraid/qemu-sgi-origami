/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_MACE_H
#define HW_MIPS_SGI_MACE_H

#include "hw/core/qdev.h"
#include "hw/i2c/i2c.h"
#include "qapi/error.h"
#include "qom/object.h"

#define TYPE_SGI_MACE "sgi-mace"
OBJECT_DECLARE_SIMPLE_TYPE(SGIMACEState, SGI_MACE)

void sgi_mace_enable_rx_host_flow_control(DeviceState *dev, Error **errp);
/* Whether "volume" input @button (0 down, 1 up) is being held. */
bool sgi_mace_volume_held(DeviceState *dev, unsigned button);
void sgi_mace_enable_serial_ring_offsets(DeviceState *dev, Error **errp);
void sgi_mace_enable_storage_diagnostic(DeviceState *dev, Error **errp);
/* After realize. Endpoints must implement TYPE_I2C_WIRE_ENDPOINT untimed. */
I2CBus *sgi_mace_i2c_bus(DeviceState *dev);

#endif
