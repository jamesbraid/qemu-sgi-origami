/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Lithium, the Visual Workstation I/O chip: two PCI host bridges.
 *
 * Every register is rated in docs/system/i386/sgi/lithium.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci_host.h"
#include "migration/vmstate.h"
#include "hw/core/registerfields.h"
#include "sgi-lithium.h"
#include "lithium.h"

#define TYPE_SGI_LITHIUM_PCI_BUS "sgi-lithium-pci"

/* Not in the generated file. */
#define STAMP_WINDOW_SIZE 0x1000
#define STATUS_MASTER_ABORT_HI (LITHIUM_STATUS_MASTER_ABORT >> 8)

#define R_DW(n) (A_LITHIUM_DMA_CTL + LITHIUM_DMA_CTL_STRIDE * (n))
#define REG_SPAN R_DW(LITHIUM_DMA_CTL_COUNT)

/* Interrupt pin to Cobalt entry, by device number; NO_LINE is not wired. */
#define NO_LINE SGI_LITHIUM_LINES
static const uint8_t irq_map[2][5][PCI_NUM_PINS] = {
    {
        { 0, 5, 6, 5 },
        { 1, 6, 5, 6 },
        { 2, NO_LINE, NO_LINE, NO_LINE },
        { 3, NO_LINE, NO_LINE, NO_LINE },
        { NO_LINE, NO_LINE, NO_LINE, NO_LINE },
    }, {
        { 8, 13, 14, 15 },
        { 9, 15, 13, 14 },
        { 10, 14, 15, 13 },
        { 11, 13, 14, 15 },
        { NO_LINE, NO_LINE, NO_LINE, 7 },
    },
};

#define BRIDGE_A SGI_LITHIUM_BRIDGE_A
#define BRIDGE_B SGI_LITHIUM_BRIDGE_B

#define TYPE_SGI_LITHIUM_BRIDGE "sgi-lithium-bridge"
OBJECT_DECLARE_SIMPLE_TYPE(LithiumBridge, SGI_LITHIUM_BRIDGE)

/* One PCI host bridge; the PCI core wants a host device for each root bus. */
struct LithiumBridge {
    PCIHostState parent_obj;

    SGILithiumState *s;
    unsigned index;
    MemoryRegion *dma_mr;
    MemoryRegion window;
    MemoryRegion pci_mem;
    MemoryRegion pci_abort;
    MemoryRegion cpu_mem;
    MemoryRegion pci_io;
    MemoryRegion cpu_io;
    MemoryRegion dma_root;
    MemoryRegion dma_ram;
    AddressSpace dma_as;
    uint8_t reg[REG_SPAN];
    uint32_t cfg_addr;
};

struct SGILithiumState {
    SysBusDevice parent_obj;

    MemoryRegion *dma_mr;
    LithiumBridge bridge[2];
    MemoryRegion port_addr_mr;
    MemoryRegion port_data_mr;
    MemoryRegion generation_mr;
    qemu_irq out[SGI_LITHIUM_LINES];
    uint32_t port_cfg;
    uint16_t source;    /* wires from non-PCI sources, by entry */
    uint16_t level;     /* the output wires, by entry */
};

static void lithium_unimp(const char *what, hwaddr addr, unsigned size,
                          bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-lithium: %s %s of %u bytes at 0x%"
                  HWADDR_PRIx " is not modelled\n", what,
                  write ? "write" : "read", size, addr);
}

/* Entry n is gated by bit n & 7 of bridge A (entries 0 to 7) or B. */
static void lithium_update_lines(SGILithiumState *s)
{
    LithiumBridge *a = &s->bridge[BRIDGE_A], *b = &s->bridge[BRIDGE_B];
    uint16_t level = 0;

    if (!PCI_HOST_BRIDGE(a)->bus || !PCI_HOST_BRIDGE(b)->bus) {
        return;
    }
    for (unsigned n = 0; n < SGI_LITHIUM_LINES; n++) {
        LithiumBridge *owner = n < 8 ? a : b;
        bool on = extract16(s->source, n, 1) ||
                  pci_bus_get_irq_level(PCI_HOST_BRIDGE(a)->bus, n) ||
                  pci_bus_get_irq_level(PCI_HOST_BRIDGE(b)->bus, n);

        if (on && extract8(owner->reg[A_LITHIUM_INT_ENABLE], n & 7, 1)) {
            level |= BIT(n);
        }
    }
    for (unsigned n = 0; n < SGI_LITHIUM_LINES; n++) {
        if (extract16(level ^ s->level, n, 1)) {
            qemu_set_irq(s->out[n], extract16(level, n, 1));
        }
    }
    s->level = level;
}

static void lithium_set_source(void *opaque, int n, int level)
{
    SGILithiumState *s = opaque;

    s->source = deposit32(s->source, n, 1, level);
    lithium_update_lines(s);
}

static void lithium_pci_set_irq(void *opaque, int irq_num, int level)
{
    LithiumBridge *b = opaque;

    if (irq_num < SGI_LITHIUM_LINES) {
        lithium_update_lines(b->s);
    }
}

static int lithium_map_irq(unsigned bridge, PCIDevice *dev, int pin)
{
    unsigned slot = PCI_SLOT(dev->devfn);

    return slot < 5 ? irq_map[bridge][slot][pin] : NO_LINE;
}

static int lithium_map_irq_a(PCIDevice *dev, int pin)
{
    return lithium_map_irq(BRIDGE_A, dev, pin);
}

static int lithium_map_irq_b(PCIDevice *dev, int pin)
{
    return lithium_map_irq(BRIDGE_B, dev, pin);
}

static int lithium_bus_num(PCIBus *bus)
{
    DeviceState *host = BUS(bus)->parent;

    return host ? SGI_LITHIUM_BRIDGE(host)->reg[A_LITHIUM_BUS_NUMBER] : 0;
}

/* The bridge's own bus number is a register, so a root bus reads it. */
static void lithium_pci_bus_class_init(ObjectClass *oc, const void *data)
{
    PCI_BUS_CLASS(oc)->bus_num = lithium_bus_num;
}

static AddressSpace *lithium_dma_as(PCIBus *bus, void *opaque, int devfn)
{
    LithiumBridge *b = opaque;

    return &b->dma_as;
}

static const PCIIOMMUOps lithium_iommu_ops = {
    .get_address_space = lithium_dma_as,
};

/* Do one configuration cycle; the first bus that owns the number answers. */
static void lithium_cfg_cycle(LithiumBridge *const *tries, unsigned ntries,
                              LithiumBridge *always, uint32_t addr,
                              unsigned size, bool write, uint32_t *val)
{
    unsigned nr = extract32(addr, 16, 8), devfn = extract32(addr, 8, 8);
    LithiumBridge *owner = always;
    PCIDevice *dev = NULL;

    for (unsigned i = 0; i < ntries; i++) {
        if (!owner && tries[i]->reg[A_LITHIUM_BUS_NUMBER] == nr) {
            owner = tries[i];
        }
        dev = pci_find_device(PCI_HOST_BRIDGE(tries[i])->bus, nr, devfn);
        if (dev) {
            owner = tries[i];
            break;
        }
    }
    if (dev) {
        if (write) {
            pci_host_config_write_common(dev, addr & 0xff,
                                         PCI_CONFIG_SPACE_SIZE, *val, size);
        } else {
            *val = pci_host_config_read_common(dev, addr & 0xff,
                                               PCI_CONFIG_SPACE_SIZE, size);
        }
        return;
    }
    if (write && owner && devfn == 0xff && !(addr & 0xfc)) {
        /* Device 31, function 7, register 0: the stop-grant special cycle. */
        qemu_log_mask(LOG_UNIMP, "sgi-lithium: special cycle 0x%x accepted "
                      "and not delivered\n", *val);
        return;
    }
    if (owner) {
        owner->reg[A_LITHIUM_BRIDGE_STATUS + 1] |= STATUS_MASTER_ABORT_HI;
    }
    if (!write) {
        *val = ~0;
    }
}

/* +0x40 is a plain word that resets to 0; its real meaning is unknown. */
static bool bridge_plain(unsigned off)
{
    return (off >= A_LITHIUM_BRIDGE_CMD && off < A_LITHIUM_BRIDGE_REV) ||
           (off >= A_LITHIUM_BRIDGE_40 && off < A_LITHIUM_BRIDGE_40 + 4) ||
           (off >= A_LITHIUM_BUS_NUMBER && off < A_LITHIUM_ERR_STATUS + 4) ||
           (off >= A_LITHIUM_BRIDGE_58 && off < A_LITHIUM_BRIDGE_58 + 4) ||
           (off >= R_DW(0) && off < REG_SPAN);
}

static bool bridge_known(unsigned off)
{
    return off < 4 || off == A_LITHIUM_BRIDGE_REV || bridge_plain(off);
}

static uint8_t bridge_read8(LithiumBridge *b, unsigned off)
{
    static const uint8_t id[4] = {
        LITHIUM_VENDOR_ID & 0xff, LITHIUM_VENDOR_ID >> 8,
        LITHIUM_DEVICE_ID & 0xff, LITHIUM_DEVICE_ID >> 8,
    };

    if (off < 4) {
        return id[off];
    }
    if (off == A_LITHIUM_BRIDGE_REV) {
        return 1;   /* An approximation; not in the generated file. */
    }
    return bridge_plain(off) ? b->reg[off] : 0;
}

static bool bridge_readonly(unsigned off)
{
    return off < 4 || off == A_LITHIUM_BRIDGE_REV;
}

static void bridge_write8(LithiumBridge *b, unsigned off, uint8_t val)
{
    if (off == A_LITHIUM_BRIDGE_STATUS || off == A_LITHIUM_BRIDGE_STATUS + 1) {
        b->reg[off] &= ~val;            /* write one to clear */
    } else if (off >= A_LITHIUM_ERR_STATUS && off < A_LITHIUM_ERR_STATUS + 4) {
        b->reg[off] &= ~val;            /* inferred from the all-ones stores */
    } else if (bridge_plain(off)) {
        b->reg[off] = val;
        if (off == A_LITHIUM_INT_ENABLE || off == A_LITHIUM_INT_ENABLE + 1) {
            lithium_update_lines(b->s);
        }
    }
}

static uint64_t window_read(void *opaque, hwaddr addr, unsigned size)
{
    LithiumBridge *b = opaque;
    uint64_t val = 0;

    if (addr >= A_LITHIUM_CFG_DATA && addr < A_LITHIUM_CFG_DATA + 4) {
        uint32_t data = 0;

        if (b->cfg_addr & LITHIUM_CFG_ENABLE) {
            lithium_cfg_cycle(&b, 1, b, (b->cfg_addr & ~3u) | (addr & 3),
                              size, false, &data);
        } else {
            data = ~0;
        }
        return data & MAKE_64BIT_MASK(0, size * 8);
    }
    if (addr >= A_LITHIUM_CFG_ADDR && addr < A_LITHIUM_CFG_ADDR + 4) {
        return extract32(b->cfg_addr, (addr & 3) * 8, size * 8);
    }
    for (unsigned i = 0; i < size; i++) {
        if (!bridge_known(addr + i)) {
            lithium_unimp("window register", addr, size, false);
            return 0;
        }
        val |= (uint64_t)bridge_read8(b, addr + i) << (8 * i);
    }
    return val;
}

static void window_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    LithiumBridge *b = opaque;

    if (addr >= A_LITHIUM_CFG_DATA && addr < A_LITHIUM_CFG_DATA + 4) {
        uint32_t data = val;

        if (b->cfg_addr & LITHIUM_CFG_ENABLE) {
            lithium_cfg_cycle(&b, 1, b, (b->cfg_addr & ~3u) | (addr & 3),
                              size, true, &data);
        }
        return;
    }
    if (addr >= A_LITHIUM_CFG_ADDR && addr < A_LITHIUM_CFG_ADDR + 4) {
        b->cfg_addr = deposit32(b->cfg_addr, (addr & 3) * 8, size * 8, val);
        return;
    }
    for (unsigned i = 0; i < size; i++) {
        if (!bridge_known(addr + i)) {
            lithium_unimp("window register", addr, size, true);
            return;
        }
        if (bridge_readonly(addr + i)) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-lithium: write to read-only "
                          "register 0x%" HWADDR_PRIx "\n", addr);
            return;
        }
    }
    for (unsigned i = 0; i < size; i++) {
        bridge_write8(b, addr + i, val >> (8 * i));
    }
}

static const MemoryRegionOps window_ops = {
    .read = window_read,
    .write = window_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static uint64_t port_addr_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumState *s = opaque;

    return extract32(s->port_cfg, (addr & 3) * 8, size * 8);
}

static void port_addr_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    SGILithiumState *s = opaque;

    s->port_cfg = deposit32(s->port_cfg, (addr & 3) * 8, size * 8, val);
}

/* The ports reach bus 0 (bridge B) first, then bus 1 (bridge A). */
static uint64_t port_data_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumState *s = opaque;
    LithiumBridge *tries[] = { &s->bridge[BRIDGE_B], &s->bridge[BRIDGE_A] };
    uint32_t data = ~0;

    if (s->port_cfg & LITHIUM_CFG_ENABLE) {
        lithium_cfg_cycle(tries, 2, NULL, (s->port_cfg & ~3u) | (addr & 3),
                          size, false, &data);
    }
    return data & MAKE_64BIT_MASK(0, size * 8);
}

static void port_data_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    SGILithiumState *s = opaque;
    LithiumBridge *tries[] = { &s->bridge[BRIDGE_B], &s->bridge[BRIDGE_A] };
    uint32_t data = val;

    if (s->port_cfg & LITHIUM_CFG_ENABLE) {
        lithium_cfg_cycle(tries, 2, NULL, (s->port_cfg & ~3u) | (addr & 3),
                          size, true, &data);
    }
}

static const MemoryRegionOps port_addr_ops = {
    .read = port_addr_read,
    .write = port_addr_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static const MemoryRegionOps port_data_ops = {
    .read = port_data_read,
    .write = port_data_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/* The word at +4 stamps the chip generation; nothing else is modelled. */
static uint64_t generation_read(void *opaque, hwaddr addr, unsigned size)
{
    if (addr >= A_LITHIUM_BUILD_STAMP &&
        addr + size <= A_LITHIUM_BUILD_STAMP + 4) {
        return extract32(LITHIUM_BUILD_STAMP_GENERATION_5,
                         (addr - A_LITHIUM_BUILD_STAMP) * 8,
                         size * 8);
    }
    lithium_unimp("generation block", addr, size, false);
    return 0;
}

static void generation_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    lithium_unimp("generation block", addr, size, true);
}

static const MemoryRegionOps generation_ops = {
    .read = generation_read,
    .write = generation_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/* PCI memory no device claims is a master abort: reads return all ones. */
static uint64_t abort_read(void *opaque, hwaddr addr, unsigned size)
{
    lithium_unimp("unclaimed PCI memory", addr, size, false);
    return MAKE_64BIT_MASK(0, size * 8);
}

static void abort_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    lithium_unimp("unclaimed PCI memory", addr, size, true);
}

static const MemoryRegionOps abort_ops = {
    .read = abort_read,
    .write = abort_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

static void bridge_reset_hold(Object *obj, ResetType type)
{
    LithiumBridge *b = SGI_LITHIUM_BRIDGE(obj);

    memset(b->reg, 0, sizeof(b->reg));
    /* Reset bus numbers are a model choice; not in the generated file. */
    b->reg[A_LITHIUM_BUS_NUMBER] = b->index == BRIDGE_A ? 1 : 0;
    b->reg[A_LITHIUM_BUS_NUMBER + 1] = 0xff;
    b->cfg_addr = 0;
    lithium_update_lines(b->s);
}

static void bridge_init(Object *obj)
{
    LithiumBridge *b = SGI_LITHIUM_BRIDGE(obj);

    memory_region_init_io(&b->window, obj, &window_ops, b,
                          "sgi-lithium-bridge.window",
                          LITHIUM_BRIDGE_WINDOW_MAP_SIZE);
    memory_region_init(&b->pci_mem, obj, "sgi-lithium-bridge.pci-mem",
                       4 * GiB);
    memory_region_init_io(&b->pci_abort, obj, &abort_ops, b,
                          "sgi-lithium-bridge.master-abort", 4 * GiB);
    memory_region_add_subregion_overlap(&b->pci_mem, 0, &b->pci_abort, -1);
    memory_region_init_alias(&b->cpu_mem, obj, "sgi-lithium-bridge.cpu-mem",
                             &b->pci_mem, LITHIUM_PCI_MEM_BUS_BASE,
                             LITHIUM_PCI_MEM_SIZE);
    memory_region_init(&b->pci_io, obj, "sgi-lithium-bridge.pci-io",
                       LITHIUM_PCI_IO_SIZE);
    memory_region_init(&b->dma_root, obj, "sgi-lithium-bridge.dma", 4 * GiB);
}

static void bridge_realize(DeviceState *dev, Error **errp)
{
    LithiumBridge *b = SGI_LITHIUM_BRIDGE(dev);
    PCIHostState *phb = PCI_HOST_BRIDGE(dev);

    if (!b->dma_mr) {
        error_setg(errp, "sgi-lithium-bridge: the dma-memory link is not set");
        return;
    }
    memory_region_init_alias(&b->cpu_io, OBJECT(dev),
                             "sgi-lithium-bridge.cpu-io", &b->pci_io,
                             b->index == BRIDGE_A ? LITHIUM_PCI_IO_SPLIT : 0,
                             LITHIUM_PCI_IO_SPLIT);
    /* Bus masters see RAM at its physical address below 2 GiB only. */
    memory_region_init_alias(&b->dma_ram, OBJECT(dev),
                             "sgi-lithium-bridge.dma-ram", b->dma_mr, 0,
                             LITHIUM_DMA_LIMIT);
    memory_region_add_subregion(&b->dma_root, 0, &b->dma_ram);
    address_space_init(&b->dma_as, &b->dma_root, "sgi-lithium-bridge.dma");

    phb->bus = pci_register_root_bus(dev,
                                     b->index == BRIDGE_A ? "pci.1" : "pci.0",
                                     lithium_pci_set_irq,
                                     b->index == BRIDGE_A ?
                                     lithium_map_irq_a : lithium_map_irq_b,
                                     b, &b->pci_mem, &b->pci_io, 0,
                                     SGI_LITHIUM_LINES + 1,
                                     TYPE_SGI_LITHIUM_PCI_BUS);
    pci_setup_iommu(phb->bus, &lithium_iommu_ops, b);
}

static void bridge_finalize(Object *obj)
{
    LithiumBridge *b = SGI_LITHIUM_BRIDGE(obj);

    if (b->dma_as.root) {
        address_space_destroy(&b->dma_as);
    }
}

static const VMStateDescription bridge_vmstate = {
    .name = "sgi-lithium-bridge",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER(reg, LithiumBridge),
        VMSTATE_UINT32(cfg_addr, LithiumBridge),
        VMSTATE_END_OF_LIST()
    }
};

static const Property bridge_properties[] = {
    DEFINE_PROP_LINK("dma-memory", LithiumBridge, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
};

static void bridge_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Lithium PCI host bridge";
    dc->realize = bridge_realize;
    dc->vmsd = &bridge_vmstate;
    device_class_set_props(dc, bridge_properties);
    rc->phases.hold = bridge_reset_hold;
}

PCIBus *sgi_lithium_pci_bus(SGILithiumState *s, unsigned bridge)
{
    return PCI_HOST_BRIDGE(&s->bridge[bridge])->bus;
}

static void lithium_reset_hold(Object *obj, ResetType type)
{
    SGILithiumState *s = SGI_LITHIUM(obj);

    s->port_cfg = 0;
}

static void lithium_init(Object *obj)
{
    SGILithiumState *s = SGI_LITHIUM(obj);

    for (unsigned i = 0; i < 2; i++) {
        object_initialize_child(obj, i == BRIDGE_A ? "bridge-a" : "bridge-b",
                                &s->bridge[i], TYPE_SGI_LITHIUM_BRIDGE);
        s->bridge[i].s = s;
        s->bridge[i].index = i;
    }
    memory_region_init_io(&s->port_addr_mr, obj, &port_addr_ops, s,
                          "sgi-lithium.cfg-addr", 4);
    memory_region_init_io(&s->port_data_mr, obj, &port_data_ops, s,
                          "sgi-lithium.cfg-data", 4);
    memory_region_init_io(&s->generation_mr, obj, &generation_ops, s,
                          "sgi-lithium.generation", STAMP_WINDOW_SIZE);
    qdev_init_gpio_out(DEVICE(obj), s->out, SGI_LITHIUM_LINES);
    qdev_init_gpio_in(DEVICE(obj), lithium_set_source, SGI_LITHIUM_LINES);
}

static void lithium_realize(DeviceState *dev, Error **errp)
{
    SGILithiumState *s = SGI_LITHIUM(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    if (!s->dma_mr) {
        error_setg(errp, "sgi-lithium: the dma-memory link is not set");
        return;
    }
    for (unsigned i = 0; i < 2; i++) {
        Object *bridge = OBJECT(&s->bridge[i]);

        object_property_set_link(bridge, "dma-memory", OBJECT(s->dma_mr),
                                 &error_abort);
        if (!sysbus_realize(SYS_BUS_DEVICE(bridge), errp)) {
            return;
        }
    }
    sysbus_init_mmio(sbd, &s->bridge[BRIDGE_A].window);
    sysbus_init_mmio(sbd, &s->bridge[BRIDGE_B].window);
    sysbus_init_mmio(sbd, &s->bridge[BRIDGE_A].cpu_mem);
    sysbus_init_mmio(sbd, &s->bridge[BRIDGE_B].cpu_mem);
    sysbus_init_mmio(sbd, &s->bridge[BRIDGE_A].cpu_io);
    sysbus_init_mmio(sbd, &s->bridge[BRIDGE_B].cpu_io);
    sysbus_init_mmio(sbd, &s->port_addr_mr);
    sysbus_init_mmio(sbd, &s->port_data_mr);
    sysbus_init_mmio(sbd, &s->generation_mr);
}

static int lithium_post_load(void *opaque, int version_id)
{
    SGILithiumState *s = opaque;

    for (unsigned n = 0; n < SGI_LITHIUM_LINES; n++) {
        qemu_set_irq(s->out[n], extract16(s->level, n, 1));
    }
    return 0;
}

static const VMStateDescription lithium_vmstate = {
    .name = "sgi-lithium",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = lithium_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(port_cfg, SGILithiumState),
        VMSTATE_UINT16(source, SGILithiumState),
        VMSTATE_UINT16(level, SGILithiumState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property lithium_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGILithiumState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
};

static void lithium_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Lithium I/O chip";
    dc->realize = lithium_realize;
    dc->vmsd = &lithium_vmstate;
    device_class_set_props(dc, lithium_properties);
    rc->phases.hold = lithium_reset_hold;
}

static const TypeInfo lithium_types[] = {
    {
        .name = TYPE_SGI_LITHIUM,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(SGILithiumState),
        .instance_init = lithium_init,
        .class_init = lithium_class_init,
    }, {
        .name = TYPE_SGI_LITHIUM_BRIDGE,
        .parent = TYPE_PCI_HOST_BRIDGE,
        .instance_size = sizeof(LithiumBridge),
        .instance_init = bridge_init,
        .instance_finalize = bridge_finalize,
        .class_init = bridge_class_init,
    }, {
        .name = TYPE_SGI_LITHIUM_PCI_BUS,
        .parent = TYPE_PCI_BUS,
        .class_init = lithium_pci_bus_class_init,
    },
};

DEFINE_TYPES(lithium_types)
