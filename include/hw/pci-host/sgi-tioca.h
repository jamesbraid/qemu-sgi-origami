/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_PCI_HOST_SGI_TIOCA_H
#define HW_PCI_HOST_SGI_TIOCA_H

#include "hw/pci/pci_host.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"

/* One MMIO region, the 4 GiB widget space. DMA goes to "dma-memory". */
#define TYPE_SGI_TIOCA "sgi-tioca"
OBJECT_DECLARE_SIMPLE_TYPE(SGITIOCAState, SGI_TIOCA)

PCIBus *sgi_tioca_pci_bus(SGITIOCAState *s);

#endif
