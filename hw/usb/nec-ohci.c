/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * NEC uPD720101 OHCI function: a plain pci-ohci with the NEC PCI identity,
 * two root-hub ports, and the interrupt pin of the chip's function number
 * (function 0 INTA, function 1 INTB). See nec-usb-hcd.rst.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/pci/pci_device.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "qom/object.h"
#include "hcd-ohci.h"

#define TYPE_NEC_OHCI "nec-ohci"

typedef struct NECOHCIClass {
    PCIDeviceClass parent_class;
    void (*parent_realize)(PCIDevice *dev, Error **errp);
} NECOHCIClass;

DECLARE_CLASS_CHECKERS(NECOHCIClass, NEC_OHCI, TYPE_NEC_OHCI)

static void nec_ohci_instance_init(Object *obj)
{
    qdev_prop_set_uint32(DEVICE(obj), "num-ports", 2);
}

static void nec_ohci_realize(PCIDevice *dev, Error **errp)
{
    NECOHCIClass *nc = NEC_OHCI_GET_CLASS(dev);
    unsigned func = PCI_FUNC(dev->devfn);
    Error *err = NULL;
    OHCIState *ohci;

    if (func > 1) {
        error_setg(errp, "nec-ohci is function 0 or 1 of the chip, not %u",
                   func);
        return;
    }
    nc->parent_realize(dev, &err);
    if (err) {
        error_propagate(errp, err);
        return;
    }

    /*
     * The parent binds its IRQ line to INTA; rebind it to the pin we report.
     * The core is found via BAR 0's region, as in lucent-ohci.
     */
    ohci = container_of(dev->io_regions[0].memory, OHCIState, mem);
    qemu_free_irq(ohci->irq);
    pci_set_byte(dev->config + PCI_INTERRUPT_PIN, func + 1);
    pci_set_byte(dev->config + PCI_MIN_GNT, 0x01);
    pci_set_byte(dev->config + PCI_MAX_LAT, 0x2a);
    ohci->irq = pci_allocate_irq(dev);
}

static void nec_ohci_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    NECOHCIClass *nc = NEC_OHCI_CLASS(klass);

    k->vendor_id = 0x1033;
    k->device_id = 0x0035;
    k->revision = 0x43;
    k->subsystem_vendor_id = 0x1033;
    k->subsystem_id = 0x0035;
    nc->parent_realize = k->realize;
    k->realize = nec_ohci_realize;
    dc->desc = "NEC uPD720101 OHCI USB Controller";
}

static const TypeInfo nec_ohci_info = {
    .name          = TYPE_NEC_OHCI,
    .parent        = "pci-ohci",
    .instance_init = nec_ohci_instance_init,
    .class_init    = nec_ohci_class_init,
    .class_size    = sizeof(NECOHCIClass),
};

static void nec_ohci_register_types(void)
{
    type_register_static(&nec_ohci_info);
}

type_init(nec_ohci_register_types)
