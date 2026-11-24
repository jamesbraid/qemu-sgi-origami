/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The Intel 82557 Ethernet as the Visual Workstation wires it.
 */

#ifndef HW_I386_SGI_I82557_H
#define HW_I386_SGI_I82557_H

#include "hw/pci/pci_device.h"

/* Make the software interrupt bit of a stock i82557b read back as 0. */
void sgi_i82557_fix_scb(PCIDevice *nic);

#endif
