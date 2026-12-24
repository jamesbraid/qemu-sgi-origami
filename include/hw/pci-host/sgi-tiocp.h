/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_PCI_HOST_SGI_TIOCP_H
#define HW_PCI_HOST_SGI_TIOCP_H

#include "hw/pci/pci_host.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"

/*
 * One MMIO region, the 4 GiB widget space. DMA goes to "dma-memory".
 * "corelet" is 0 or 1, which of a TIO's two PCI-X corelets this is.
 */
#define TYPE_SGI_TIOCP "sgi-tiocp"
OBJECT_DECLARE_SIMPLE_TYPE(SGITIOCPState, SGI_TIOCP)

PCIBus *sgi_tiocp_pci_bus(SGITIOCPState *s);

#endif
