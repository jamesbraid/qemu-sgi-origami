/* SPDX-License-Identifier: BSD-3-Clause */
/* TI PCI2050 PCI-to-PCI bridge (104c:ac28) of the Tezro's IO9 head. */

#include "qemu/osdep.h"
#include "hw/pci/pci_bridge.h"
#include "hw/pci/pci_bus.h"
#include "migration/vmstate.h"
#include "qemu/log.h"
#include "qemu/module.h"

#define TYPE_TI_PCI2050 "ti-pci2050"

/* The datasheet gives IDSEL lines for secondary devices 0 to 15 only. */
#define TI_PCI2050_SECONDARY_DEVICES 16

/* The TI extension registers start here; none is modelled. */
#define TI_PCI2050_EXTENSION_BASE 0x40

/* DEVSEL medium and fast back-to-back, both hardwired; 66 MHz stays clear. */
#define TI_PCI2050_STATUS (PCI_STATUS_DEVSEL_MEDIUM | PCI_STATUS_FAST_BACK)

typedef struct TIPCI2050 {
    /*< private >*/
    PCIBridge parent_obj;
} TIPCI2050;

typedef struct TIPCI2050Class {
    /*< private >*/
    PCIDeviceClass parent_class;
    ResettablePhases parent_phases;
} TIPCI2050Class;

DECLARE_CLASS_CHECKERS(TIPCI2050Class, TI_PCI2050, TYPE_TI_PCI2050)

static AddressSpace *ti_pci2050_dma_as(PCIBus *bus, void *opaque, int devfn)
{
    return &PCI_DEVICE(opaque)->bus_master_as;
}

static const PCIIOMMUOps ti_pci2050_iommu_ops = {
    .get_address_space = ti_pci2050_dma_as,
};

static void ti_pci2050_realize(PCIDevice *d, Error **errp)
{
    pci_bridge_initfn(d, TYPE_PCI_BUS);
    /* The part decodes 32-bit I/O addresses (I/O base reads 01h). */
    d->config[PCI_IO_BASE] |= PCI_IO_RANGE_TYPE_32;
    d->config[PCI_IO_LIMIT] |= PCI_IO_RANGE_TYPE_32;
    memset(d->wmask + PCI_IO_BASE_UPPER16, 0xff, 4);
    pci_bus_set_slot_reserved_mask(pci_bridge_get_sec_bus(PCI_BRIDGE(d)),
                                   ~0U << TI_PCI2050_SECONDARY_DEVICES);
    /* QEMU makes everything above the header writable; this part's reads 0. */
    memset(d->wmask + TI_PCI2050_EXTENSION_BASE, 0,
           PCI_CONFIG_SPACE_SIZE - TI_PCI2050_EXTENSION_BASE);
    pci_set_word(d->config + PCI_STATUS, TI_PCI2050_STATUS);
    pci_set_word(d->config + PCI_SEC_STATUS, TI_PCI2050_STATUS);
    /* A secondary device's DMA goes out as the bridge's, so its master bit. */
    pci_setup_iommu(pci_bridge_get_sec_bus(PCI_BRIDGE(d)),
                    &ti_pci2050_iommu_ops, d);
}

static void ti_pci2050_reset_hold(Object *obj, ResetType type)
{
    TIPCI2050Class *c = TI_PCI2050_GET_CLASS(obj);
    DeviceState *qdev = DEVICE(obj);

    if (c->parent_phases.hold) {
        c->parent_phases.hold(obj, type);
    }
    pci_bridge_reset(qdev);
    /* pci_bridge_reset() leaves the I/O upper halves, a 16-bit-I/O bridge's. */
    memset(PCI_DEVICE(qdev)->config + PCI_IO_BASE_UPPER16, 0, 4);
}

static uint32_t ti_pci2050_read_config(PCIDevice *d, uint32_t address, int len)
{
    if (address + len > TI_PCI2050_EXTENSION_BASE) {
        qemu_log_mask(LOG_UNIMP, "ti-pci2050: extension register read at 0x%x "
                      "not modelled\n", address);
    }
    return pci_default_read_config(d, address, len);
}

static void ti_pci2050_write_config(PCIDevice *d, uint32_t address,
                                    uint32_t val, int len)
{
    if (address + len > TI_PCI2050_EXTENSION_BASE) {
        qemu_log_mask(LOG_UNIMP, "ti-pci2050: extension register write at "
                      "0x%x not modelled\n", address);
    }
    pci_bridge_write_config(d, address, val, len);
}

static const VMStateDescription vmstate_ti_pci2050 = {
    .name = "ti-pci2050",
    .priority = MIG_PRI_PCI_BUS,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, PCIBridge),
        VMSTATE_END_OF_LIST()
    }
};

static void ti_pci2050_class_init(ObjectClass *klass, const void *data)
{
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    k->vendor_id = 0x104c;
    k->device_id = 0xac28;
    /* Inferred from the IO9 head's PROM listing; the datasheet says 00h. */
    k->revision = 0x01;
    k->realize = ti_pci2050_realize;
    k->exit = pci_bridge_exitfn;
    k->config_read = ti_pci2050_read_config;
    k->config_write = ti_pci2050_write_config;
    dc->desc = "TI PCI2050 PCI-to-PCI bridge";
    dc->vmsd = &vmstate_ti_pci2050;
    resettable_class_set_parent_phases(rc, NULL, ti_pci2050_reset_hold, NULL,
                                       &TI_PCI2050_CLASS(klass)->parent_phases);
    set_bit(DEVICE_CATEGORY_BRIDGE, dc->categories);
}

static const TypeInfo ti_pci2050_info = {
    .name          = TYPE_TI_PCI2050,
    .parent        = TYPE_PCI_BRIDGE,
    .instance_size = sizeof(TIPCI2050),
    .class_size    = sizeof(TIPCI2050Class),
    .class_init    = ti_pci2050_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void ti_pci2050_register_types(void)
{
    type_register_static(&ti_pci2050_info);
}

type_init(ti_pci2050_register_types)
