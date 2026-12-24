/* SPDX-License-Identifier: BSD-3-Clause */
/* Machines assembled from modules, for sgi-machines.c. */

#ifndef HW_MIPS_SGI_SGI_COMPOSE_H
#define HW_MIPS_SGI_SGI_COMPOSE_H

#include "hw/mips/sgi/sgi-machines.h"

/* The most node boards of a machine of bricks, and I-bricks or G-bricks. */
#define SGI_COMPOSED_MAX_NODES   128
#define SGI_COMPOSED_MAX_BRICKS  16
/* An L1 numbers its boards by its module's place, in a byte. */
#define SGI_COMPOSED_MAX_MODULES 256
/* The most numbered chassis that cables can join. */
#define SGI_COMPOSED_MAX_CHASSIS 16

/* A module type as parsed on first use. */
typedef struct SGIModuleParsed {
    /* What its parts are named for: "c" makes c0, c1 and so on. */
    const char *root;
    SGIModuleType *type;
    /* NULL-terminated. */
    SGIModelTopology **records;
} SGIModuleParsed;

const SGIModuleParsed *sgi_module_type(const char *name);

/* Whether even a machine's only @module has a number in its parts' names. */
bool sgi_module_numbered(const SGIModuleParsed *module);

/*
 * Whether a module of @type has @slot of its own. If not the slot is on the
 * first module listed, as the machine's.
 */
bool sgi_module_has_slot(const SGIModuleType *type,
                         const SGIModelGraphicsSlot *slot);

/* The standard configurations of @machine, the default first. */
SGIMachineSizeList *sgi_compose_sizes(const char *machine);

/* @cpus processors in pairs over @nodes boards, the first boards first. */
uint32List *sgi_spread_processors(unsigned int cpus, unsigned int nodes);

/* The standard modules of @machine for @request, or NULL for no such size. */
SGIModuleList *sgi_compose_modules(const char *machine,
                                   const SGIMachineRequest *request);

/*
 * The record of @modules joined by *@cables, which is filled with their
 * @standard cabling if asked. NULL with a problem when they make no machine.
 */
SGIModelTopology *sgi_compose(const char *machine, const char *processor,
                              const SGIModuleList *modules,
                              bool standard, SGICableList **cables,
                              SGIMachineProblemList **problems);

#endif /* HW_MIPS_SGI_SGI_COMPOSE_H */
