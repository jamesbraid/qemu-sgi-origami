/* SPDX-License-Identifier: BSD-3-Clause */
/* The NUMAlink 4 router; see docs/system/ia64/nl4-router.rst. */
#ifndef HW_MISC_SGI_NL4_ROUTER_H
#define HW_MISC_SGI_NL4_ROUTER_H

#include "qom/object.h"

#define TYPE_SGI_NL4_ROUTER "sgi-nl4-router"
OBJECT_DECLARE_SIMPLE_TYPE(SGINL4RouterState, SGI_NL4_ROUTER)

/* Connectors A to H, as ports 1 to 8. */
#define SGI_NL4_ROUTER_PORTS 8

#endif
