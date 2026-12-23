/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The machine properties that select what -M builds: nodes=, population= and
 * processor=, and on a machine made of modules, modules and cables.
 */

#ifndef HW_MIPS_SGI_SGI_SELECTION_H
#define HW_MIPS_SGI_SGI_SELECTION_H

#include "hw/core/boards.h"
#include "hw/mips/sgi/sgi-machines.h"

typedef struct SGISelection {
    uint32_t nodes;
    /* Processors on each node, colon-separated: "4:2". */
    char *population;
    char *processor;
    SGIModuleList *modules;
    bool has_cables;
    SGICableList *cables;
} SGISelection;

/*
 * For the instance_init of a machine type of more than one size: with no
 * -smp, the processors follow from the rest of the selection.
 */
void sgi_selection_init(MachineState *machine);

/*
 * Add the selection properties, held in the SGISelection @offset bytes into
 * each instance of machine class @oc.
 */
void sgi_selection_class_add_properties(ObjectClass *oc, size_t offset);

/*
 * Describe machine class @oc from its catalogue entry, processors included,
 * and add its selection properties. @cpu_suffix ends the target's CPU types.
 */
void sgi_selection_class_init(ObjectClass *oc, size_t offset,
                              const char *cpu_suffix);

/*
 * The CPU type of the processor @selection asks machine class @mc for, or of
 * its default one.
 */
const char *sgi_selection_cpu_type(const SGISelection *selection,
                                   const MachineClass *mc);

/* What default_ram_size holds where the default depends on the selection. */
#define SGI_RAM_UNSET (UINT64_MAX & ~(UINT64_C(8192) - 1))

/*
 * A create_default_memdev() for such a machine: give it @bytes when -m is
 * absent, and refuse maxmem= and slots=.
 */
bool sgi_selection_create_memdev(MachineState *machine, const char *path,
                                 uint64_t bytes, Error **errp);

/* The memory @t's node boards fit, in bytes. */
uint64_t sgi_model_ram(const SGIModelTopology *t);

/*
 * The machine @selection, whose nodes is filled in, and @machine's -smp and
 * -cpu ask for, or NULL. Free it with sgi_machine_build_free().
 */
SGIMachineBuild *sgi_selection_build(SGISelection *selection,
                                     MachineState *machine,
                                     Error **errp);

/* Refuse a -cpu that is not the processor @build fits. */
bool sgi_selection_check_cpu(const SGIMachineBuild *build,
                             const MachineState *machine, Error **errp);

/* Free what the properties hold; for the machine's finalizer. */
void sgi_selection_cleanup(SGISelection *selection);

#endif /* HW_MIPS_SGI_SGI_SELECTION_H */
