/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_IA64_SGI_TIO_H
#define HW_IA64_SGI_TIO_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

/* The Prism's TIO. Its ratings are in docs/system/ia64/tio.rst. */
#define TYPE_SGI_TIO "sgi-tio"
OBJECT_DECLARE_SIMPLE_TYPE(SGITIOState, SGI_TIO)

#endif
