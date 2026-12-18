/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * NEC uPD720101 EHCI function: a plain PCI EHCI with the NEC PCI identity,
 * four root-hub ports and interrupt pin INTC. See nec-usb-hcd.rst.
 */

#include "qemu/osdep.h"
#include "hw/core/irq.h"
#include "hw/usb/hcd-ehci.h"
#include "system/memory.h"
#include "qom/object.h"

#define TYPE_NEC_EHCI "nec-ehci"

typedef struct NECEHCIClass {
    PCIDeviceClass parent_class;
    void (*parent_realize)(PCIDevice *dev, Error **errp);
} NECEHCIClass;

DECLARE_CLASS_CHECKERS(NECEHCIClass, NEC_EHCI, TYPE_NEC_EHCI)

/*
 * The parent's init sized the port registers and N_PORTS for six ports. It
 * allows companions only when not hotpluggable; nec-ohci registers with us.
 */
static void nec_ehci_instance_init(Object *obj)
{
    EHCIState *s = &PCI_EHCI(obj)->ehci;

    s->portnr = 4;
    /* N_PORTS, port power control (bit 4) and port routing rules (bit 7). */
    s->caps[0x04] = s->portnr | 0x10 | 0x80;
    memory_region_set_size(&s->mem_ports, 4 * s->portnr);
    s->companion_enable = true;
}

static void nec_ehci_realize(PCIDevice *dev, Error **errp)
{
    NECEHCIClass *nc = NEC_EHCI_GET_CLASS(dev);
    EHCIState *s = &PCI_EHCI(dev)->ehci;
    Error *err = NULL;

    nc->parent_realize(dev, &err);
    if (err) {
        error_propagate(errp, err);
        return;
    }

    /* The parent hard-sets INTD and binds its line to it; move both. */
    qemu_free_irq(s->irq);
    pci_set_byte(dev->config + PCI_INTERRUPT_PIN, 3);
    pci_set_byte(dev->config + PCI_MIN_GNT, 0x10);
    pci_set_byte(dev->config + PCI_MAX_LAT, 0x22);
    s->irq = pci_allocate_irq(dev);
}

static void nec_ehci_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    NECEHCIClass *nc = NEC_EHCI_CLASS(klass);

    k->vendor_id = 0x1033;
    k->device_id = 0x00e0;
    k->revision = 0x04;
    k->subsystem_vendor_id = 0x1033;
    k->subsystem_id = 0x00e0;
    nc->parent_realize = k->realize;
    k->realize = nec_ehci_realize;
    set_bit(DEVICE_CATEGORY_USB, dc->categories);
    dc->desc = "NEC uPD720101 EHCI USB Controller";
}

static const TypeInfo nec_ehci_info = {
    .name          = TYPE_NEC_EHCI,
    .parent        = TYPE_PCI_EHCI,
    .instance_init = nec_ehci_instance_init,
    .class_init    = nec_ehci_class_init,
    .class_size    = sizeof(NECEHCIClass),
};

static void nec_ehci_register_types(void)
{
    type_register_static(&nec_ehci_info);
}

type_init(nec_ehci_register_types)
