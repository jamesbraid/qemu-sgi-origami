/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Open-source ARCS/IP27 PROM for SGI SN0 machines
 * (Origin 200, Origin 2000, Onyx2).
 */

#ifndef HW_MIPS_SGI_SN0_OPEN_PROM_H
#define HW_MIPS_SGI_SN0_OPEN_PROM_H

#include "hw/core/boards.h"
#include "hw/mips/sgi/sn0.h"
#include "hw/mips/sgi/xio-board.h"
#include "hw/misc/sgi-router.h"

void sgi_sn0_open_prom_install(uint8_t *flash, size_t size);
void sgi_sn0_open_prom_init(MachineState *machine,
                            SN0NodeState **nodes,
                            unsigned int num_nodes,
                            SGIRouterState **routers,
                            unsigned int router_count,
                            SGIXioLink *node_links,
                            SGIXioBoardState **io_boards,
                            unsigned int io_board_count,
                            bool is_sn00);
void sgi_sn0_open_prom_reset(MachineState *machine);

#endif
