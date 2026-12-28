/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Open-source ARCS/IP35 PROM for SGI SN1 machines (-kernel direct boot).
 */
#ifndef HW_MIPS_SGI_SN1_OPEN_PROM_H
#define HW_MIPS_SGI_SN1_OPEN_PROM_H

#include "hw/core/boards.h"
#include "hw/core/qdev.h"

uint8_t *sgi_sn1_open_prom_build(size_t size);
void sgi_sn1_open_prom_init(MachineState *machine,
                            DeviceState **bedrock_nodes,
                            unsigned int num_nodes);
void sgi_sn1_open_prom_reset(MachineState *machine);

#endif /* HW_MIPS_SGI_SN1_OPEN_PROM_H */
