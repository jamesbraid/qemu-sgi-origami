/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Task-priority patching for Windows guests on the Visual Workstation.
 */

#ifndef HW_I386_SGI_VISWS_TPR_H
#define HW_I386_SGI_VISWS_TPR_H

#include "hw/core/boards.h"
#include "hw/core/cpu.h"

typedef struct VisWSTPR VisWSTPR;

/* Fails with @errp unless the machine can run the patcher. */
VisWSTPR *visws_tpr_new(MachineState *machine, Error **errp);

/* A qemu_irq handler: the guest wrote an engine register. */
void visws_tpr_regs_written(void *opaque, int n, int level);

/* The machine reset: the patcher starts over, as kvmvapic does. */
void visws_tpr_reset(VisWSTPR *tpr);

/* Installs the patcher at once, whatever the guest does; false on failure. */
bool visws_tpr_install(VisWSTPR *tpr, CPUState *cs);

#endif
