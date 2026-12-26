/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_MACE_AV_H
#define HW_MIPS_SGI_MACE_AV_H

#include "hw/i2c/i2c.h"
#include "qapi/error.h"

/* What the decoder finds at its input. */
typedef enum MACEAVSignal {
    MACE_AV_NO_SIGNAL,
    MACE_AV_525,
    MACE_AV_625,
} MACEAVSignal;

/* Fit the analog video module, and the O2Cam on it, to the MACE I2C bus. */
bool mace_av_attach(I2CBus *bus, MACEAVSignal signal, bool camera,
                    Error **errp);

#endif
