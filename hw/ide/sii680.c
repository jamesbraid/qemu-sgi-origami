/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Silicon Image SiI680 PCI to ATA/133 controller: both channels' task files
 * and control blocks (BARs 0 to 3), bus-master DMA (BAR 4) and the interrupt
 * on INTA.
 * See docs/system/mips/sgi/hardware/sii680.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/ide/pci.h"
#include "ide-internal.h"

#define TYPE_SII680 "sii680"
/* Bit 3 of config 0xa1 and 0xb1 follows a channel's interrupt line. */
#define SII680_IRQ_BYTE(ch) (0xa1 + 0x10 * (ch))
#define SII680_IRQ_PENDING 0x08
#define SII680_IRQ_STORED 0x62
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
    qemu_log_mask(LOG_UNIMP, "sii680: unsupported %u-byte read at task "
                  "file offset 0x%" HWADDR_PRIx "\n", size, addr);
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
        qemu_log_mask(LOG_UNIMP, "sii680: unsupported %u-byte write at task "
                      "file offset 0x%" HWADDR_PRIx "\n", size, addr);
    }
}

static const MemoryRegionOps sii680_task_ops = {
    .read = sii680_task_read,
    .write = sii680_task_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/*
 * BAR 4 (SiI-DS-0069-C 9.6): outside DMA, status bit 2 is the interrupt line,
 * not a latch (9.7.1). Bytes 1 and 3 of each channel are not modelled.
 */
static uint64_t sii680_bmdma_read(void *opaque, hwaddr addr, unsigned size)
{
    PCIIDEState *d = opaque;
    BMDMAState *bm = &d->bmdma[addr >> 3];

    switch (addr & 7) {
    case 0:
        return bm->cmd;
    case 2:
        return bm->cmd & BM_CMD_START ? bm->status :
            deposit32(bm->status, 2, 1,
                      !!(PCI_DEVICE(d)->config[SII680_IRQ_BYTE(addr >> 3)] &
                         SII680_IRQ_PENDING));
    case 4 ... 7:
        return bmdma_addr_ioport_ops.read(bm, addr & 3, size);
    }
    qemu_log_mask(LOG_UNIMP, "sii680: read of unmodelled BAR 4 offset 0x%"
                  HWADDR_PRIx "\n", addr);
    return 0;
}

static void sii680_bmdma_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    PCIIDEState *d = opaque;
    BMDMAState *bm = &d->bmdma[addr >> 3];

    switch (addr & 7) {
    case 0:
        bmdma_cmd_writeb(bm, val);
        break;
    case 2:
        bmdma_status_writeb(bm, val);
        break;
    case 4 ... 7:
        bmdma_addr_ioport_ops.write(bm, addr & 3, val, size);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "sii680: write of unmodelled BAR 4 offset "
                      "0x%" HWADDR_PRIx "\n", addr);
    }
}

static const MemoryRegionOps sii680_bmdma_ops = {
    .read = sii680_bmdma_read,
    .write = sii680_bmdma_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

/* One INTA for both channels, so the line is the OR of the two bits. */
static void sii680_set_irq(void *opaque, int channel, int level)
{
    PCIDevice *pd = PCI_DEVICE(opaque);

    pd->config[SII680_IRQ_BYTE(channel)] =
        deposit32(pd->config[SII680_IRQ_BYTE(channel)], 3, 1, !!level);
    pci_set_irq(pd, !!((pd->config[SII680_IRQ_BYTE(0)] |
                        pd->config[SII680_IRQ_BYTE(1)]) &
                       SII680_IRQ_PENDING));
}

/* The data sheet's resets (9.1.23, 9.1.31 to 9.1.38), per channel at +0x10. */
static void sii680_reset_config(uint8_t *config)
{
    pci_set_long(config + 0x80, 0x22);
    pci_set_long(config + 0x84, 0x22);
    pci_set_long(config + 0x88, 0);
    for (int i = 0; i < 2; i++) {
        uint8_t *ch = config + 0x10 * i;

        pci_set_long(ch + 0xa0, 0x65150000);
        pci_set_long(ch + 0xa4, 0x62dd62dd);
        pci_set_long(ch + 0xa8, 0x43924392);
        pci_set_long(ch + 0xac, 0x40094009);
    }
}

static void sii680_reset(DeviceState *dev)
{
    PCIIDEState *d = PCI_IDE(dev);

    sii680_reset_config(PCI_DEVICE(dev)->config);
    for (int i = 0; i < 2; i++) {
        ide_bus_reset(&d->bus[i], IDE_RESET_HARDWARE);
        PCI_DEVICE(dev)->config[SII680_IRQ_BYTE(i)] &= ~SII680_IRQ_PENDING;
    }
}

static void sii680_realize(PCIDevice *dev, Error **errp)
{
    SiI680State *s = SII680(dev);
    PCIIDEState *d = PCI_IDE(dev);
    DeviceState *ds = DEVICE(dev);
    static const uint8_t sizes[5] = { 8, 4, 8, 4, 16 };
    static const char *const names[5] = {
        "sii680.task-file", "sii680.control", "sii680.task-file-1",
        "sii680.control-1", "sii680.bus-master",
    };

    dev->config[PCI_CLASS_PROG] = 0x85;
    pci_config_set_interrupt_pin(dev->config, 1);
    /* The data sheet's reset subsystem ids, not QEMU's default. */
    pci_set_long(dev->config + PCI_SUBSYSTEM_VENDOR_ID, 0x06801095);

    for (int i = 0; i < 5; i++) {
        const MemoryRegionOps *ops = i == 4 ? &sii680_bmdma_ops :
            i & 1 ? &pci_ide_cmd_le_ops : &sii680_task_ops;

        memory_region_init_io(&s->bar[i], OBJECT(s), ops,
                              i < 4 ? (void *)&d->bus[i / 2] : d,
                              names[i], sizes[i]);
        pci_register_bar(dev, i, PCI_BASE_ADDRESS_SPACE_IO, &s->bar[i]);
    }

    qdev_init_gpio_in(ds, sii680_set_irq, 2);
    for (int i = 0; i < 2; i++) {
        /* Only the enables of the interrupt byte store (9.7.33). */
        dev->wmask[SII680_IRQ_BYTE(i)] = SII680_IRQ_STORED;
        ide_bus_init(&d->bus[i], sizeof(d->bus[i]), ds, i, 2);
        ide_bus_init_output_irq(&d->bus[i], qdev_get_gpio_in(ds, i));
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
