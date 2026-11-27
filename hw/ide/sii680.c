/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Silicon Image SiI680 PCI to ATA/133 controller, the part a firmware needs
 * to see and read one ATAPI drive: the task file of channel 0 at BAR 0.
 * See docs/system/mips/sgi/hardware/sii680.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/ide/pci.h"
#include "ide-internal.h"

#define TYPE_SII680 "sii680"
OBJECT_DECLARE_SIMPLE_TYPE(SiI680State, SII680)

struct SiI680State {
    PCIIDEState parent_obj;
    MemoryRegion bar[5];
};

static uint64_t sii680_task_read(void *opaque, hwaddr addr, unsigned size)
{
    IDEBus *bus = opaque;

    if (size == 1 && addr != 0) {
        return ide_ioport_read(bus, addr);
    }
    if (size == 2 && addr == 0) {
        return ide_data_readw(bus, 0);
    }
    qemu_log_mask(LOG_UNIMP, "sii680: unsupported %u-byte read at BAR 0 "
                  "offset 0x%" HWADDR_PRIx "\n", size, addr);
    return MAKE_64BIT_MASK(0, size * 8);
}

static void sii680_task_write(void *opaque, hwaddr addr, uint64_t val,
                              unsigned size)
{
    IDEBus *bus = opaque;

    if (size == 1 && addr != 0) {
        ide_ioport_write(bus, addr, val);
    } else if (size == 2 && addr == 0) {
        ide_data_writew(bus, 0, val);
    } else {
        qemu_log_mask(LOG_UNIMP, "sii680: unsupported %u-byte write at BAR 0 "
                      "offset 0x%" HWADDR_PRIx "\n", size, addr);
    }
}

static const MemoryRegionOps sii680_task_ops = {
    .read = sii680_task_read,
    .write = sii680_task_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/* BARs 1 to 4 hold registers stage 1 does not model. */
static uint64_t sii680_stub_read(void *opaque, hwaddr addr, unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sii680: read of unmodelled BAR 1-4 offset 0x%"
                  HWADDR_PRIx "\n", addr);
    return 0;
}

static void sii680_stub_write(void *opaque, hwaddr addr, uint64_t val,
                              unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sii680: write of unmodelled BAR 1-4 offset 0x%"
                  HWADDR_PRIx "\n", addr);
}

static const MemoryRegionOps sii680_stub_ops = {
    .read = sii680_stub_read,
    .write = sii680_stub_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void sii680_reset(DeviceState *dev)
{
    PCIIDEState *d = PCI_IDE(dev);

    for (int i = 0; i < 2; i++) {
        ide_bus_reset(&d->bus[i], IDE_RESET_HARDWARE);
    }
}

static void sii680_realize(PCIDevice *dev, Error **errp)
{
    SiI680State *s = SII680(dev);
    PCIIDEState *d = PCI_IDE(dev);
    DeviceState *ds = DEVICE(dev);
    static const uint8_t sizes[5] = { 8, 4, 8, 4, 16 };

    dev->config[PCI_CLASS_PROG] = 0x85;
    pci_config_set_interrupt_pin(dev->config, 1);
    /* The subsystem ids are 0, not QEMU's default. */
    pci_set_long(dev->config + PCI_SUBSYSTEM_VENDOR_ID, 0);

    memory_region_init_io(&s->bar[0], OBJECT(s), &sii680_task_ops, &d->bus[0],
                          "sii680.task-file", sizes[0]);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_IO, &s->bar[0]);
    for (int i = 1; i < 5; i++) {
        memory_region_init_io(&s->bar[i], OBJECT(s), &sii680_stub_ops,
                              NULL, "sii680.stub", sizes[i]);
        pci_register_bar(dev, i, PCI_BASE_ADDRESS_SPACE_IO, &s->bar[i]);
    }

    /* Stage 1 raises no interrupt: the buses get no output IRQ. */
    for (int i = 0; i < 2; i++) {
        ide_bus_init(&d->bus[i], sizeof(d->bus[i]), ds, i, 2);
        ide_bus_init_output_irq(&d->bus[i], NULL);
        bmdma_init(&d->bus[i], &d->bmdma[i], d);
        ide_bus_register_restart_cb(&d->bus[i]);
    }
}

static void sii680_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    k->realize = sii680_realize;
    k->vendor_id = PCI_VENDOR_ID_CMD;
    k->device_id = 0x0680;
    k->revision = 0x02;
    k->class_id = PCI_CLASS_STORAGE_IDE;
    device_class_set_legacy_reset(dc, sii680_reset);
    dc->vmsd = &vmstate_ide_pci;
    dc->desc = "SiI680 PCI ATA/133 controller";
    set_bit(DEVICE_CATEGORY_STORAGE, dc->categories);
}

static const TypeInfo sii680_info = {
    .name = TYPE_SII680,
    .parent = TYPE_PCI_IDE,
    .instance_size = sizeof(SiI680State),
    .class_init = sii680_class_init,
};

static void sii680_register_types(void)
{
    type_register_static(&sii680_info);
}

type_init(sii680_register_types)
