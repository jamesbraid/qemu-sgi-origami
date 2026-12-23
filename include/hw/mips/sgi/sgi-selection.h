/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The machine properties that select what -M builds: topology=, nodes=,
 * population= and processor=. Every machine the catalogue describes takes
 * all four, so a launcher can always name its whole choice.
 */

#ifndef HW_MIPS_SGI_SGI_SELECTION_H
#define HW_MIPS_SGI_SGI_SELECTION_H

#include "hw/mips/sgi/sgi-machines.h"

/* What a machine holds for the properties it does not handle itself. */
typedef struct SGISelection {
    char *topology;
    uint32_t nodes;
    /* Processors on each node, colon-separated: "4:2". */
    char *population;
    char *processor;
} SGISelection;

/*
 * Add those of the four properties @oc lacks, held in the SGISelection
 * @offset bytes into each instance. Call it after the machine's own.
 */
void sgi_selection_class_add_properties(ObjectClass *oc, size_t offset);

/*
 * Refuse a selection that is not the machine about to be built: topology
 * @topology with @nodes node boards, and -cpu and -smp as @machine has them.
 */
bool sgi_selection_check(const SGISelection *selection,
                         const MachineState *machine, const char *topology,
                         unsigned int nodes, Error **errp);

/* Free what the four properties hold; for the machine's finalizer. */
void sgi_selection_cleanup(SGISelection *selection);

#endif /* HW_MIPS_SGI_SGI_SELECTION_H */
