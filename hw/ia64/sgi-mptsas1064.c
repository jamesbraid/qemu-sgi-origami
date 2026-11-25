/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * LSI SAS1064 as the Altix 330 carries it: the SAS1068 model under the
 * 1064's PCI identity. The manual page lists where the model departs from it.
 */

#include "qemu/osdep.h"
#include "qemu/module.h"
#include "hw/pci/pci_device.h"
#include "qom/object.h"

#define TYPE_SGI_MPTSAS1064 "mptsas1064"
#define SGI_MPTSAS1064_DEVICE_ID 0x0050
/* Not known for the 330; any value is accepted, 4 prints the plain name. */
#define SGI_MPTSAS1064_REVISION 0x04

static void sgi_mptsas1064_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(oc);

    pc->device_id = SGI_MPTSAS1064_DEVICE_ID;
    pc->revision = SGI_MPTSAS1064_REVISION;
    /* Unknown on the 330's board; an emulator placeholder, as for the OHCI. */
    pc->subsystem_vendor_id = 0xffff;
    pc->subsystem_id = 0xffff;
    dc->desc = "LSI SAS 1064";
}

static const TypeInfo sgi_mptsas1064_info = {
    .name = TYPE_SGI_MPTSAS1064,
    .parent = "mptsas1068",
    .class_init = sgi_mptsas1064_class_init,
};

static void sgi_mptsas1064_register_types(void)
{
    type_register_static(&sgi_mptsas1064_info);
}

type_init(sgi_mptsas1064_register_types)
