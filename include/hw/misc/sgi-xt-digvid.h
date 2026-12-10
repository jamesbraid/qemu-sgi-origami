/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI DMediaPro XIO video boards: the DM2 (hw/misc/sgi-xt-digvid.c) and the
 * DM3, which shares its register contract.
 */

#ifndef HW_MISC_SGI_XT_DIGVID_H
#define HW_MISC_SGI_XT_DIGVID_H

#include "qom/object.h"

#define TYPE_SGI_DM3 "sgi-dm3"

/* The DM3 board assemblies the published inventories list. */
#define SGI_DM3_TEZRO_PART        "030-1927-003"
#define SGI_DM3_TEZRO_REVISION    "B"
#define SGI_DM3_ONYX350_PART      "030-1927-004"
#define SGI_DM3_ONYX350_REVISION  "A"

/* The machine that places a DM3 calls this before realizing it. */
void sgi_dm3_claim(Object *dm3);

#endif /* HW_MISC_SGI_XT_DIGVID_H */
