/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Anything an SN2 NASID names: a SHub, or a TIO reached over a NUMAlink
 * cable. A SHub finds a target by walking its cables (sgi-net-port) and keys
 * it by nasid(). The contract's ratings are in docs/system/ia64/shub.rst.
 */

#ifndef HW_IA64_SGI_SN2_NASID_TARGET_H
#define HW_IA64_SGI_SN2_NASID_TARGET_H

#include "qom/object.h"
#include "system/memory.h"
#include "hw/ia64/sgi-shub.h"

#define TYPE_SGI_SN2_NASID_TARGET "sgi-sn2-nasid-target"
typedef struct SGISn2NasidTargetClass SGISn2NasidTargetClass;
DECLARE_CLASS_CHECKERS(SGISn2NasidTargetClass, SGI_SN2_NASID_TARGET,
                       TYPE_SGI_SN2_NASID_TARGET)

struct SGISn2NasidTargetClass {
    InterfaceClass parent_class;

    /* The NASID the target answers to now. */
    unsigned (*nasid)(Object *target);

    /*
     * An access from the SHub 1 @from, by its processor on @slice; a SHub 2
     * passes NULL and slice 0. @offset is
     * the address-space-0 node offset: bit 35 set for the global window,
     * clear for widget space. @value is in host order.
     */
    MemTxResult (*access)(Object *target, SGIShubState *from, unsigned slice,
                          hwaddr offset, uint64_t *value, unsigned size,
                          bool write);
};

/* Called when any NASID or cable changes: every SHub's map is stale. */
void sgi_sn2_nasid_changed(void);

/* Moves on with each sgi_sn2_nasid_changed(); older maps are stale. */
uint64_t sgi_sn2_nasid_generation(void);

#endif /* HW_IA64_SGI_SN2_NASID_TARGET_H */
