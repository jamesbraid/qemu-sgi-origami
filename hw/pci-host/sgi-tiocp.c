/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The TIOCP, the PCI-X host bridge on corelets 0 and 1 of a TIO. Its registers
 * are the PIC's (Linux's struct tiocp), with 54-bit coretalk addresses.
 * docs/system/ia64/tiocp.rst rates each behaviour.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "hw/pci-host/sgi-tiocp.h"
#include "hw/core/qdev-properties.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "system/memory.h"
#include "trace.h"

#define TYPE_SGI_TIOCP_IOMMU "sgi-tiocp-iommu"

/* The corelet's widget space and the windows in it, as offsets into it. */
#define TIOCP_WINDOW_SIZE   0x100000000ULL
#define TIOCP_REG_SIZE      0xc00
#define TIOCP_REG_WORDS     (TIOCP_REG_SIZE / 8)
/*
 * The internal RAMs: the map entries, the same entries again with their parity
 * given by hand, then the write request and read response buffers.
 */
#define TIOCP_RAM_BASE      0x10000
#define TIOCP_RAM_SIZE      0xf000
#define TIOCP_ATES          1024
#define TIOCP_ATE_MP        0x4000
#define TIOCP_CONFIG_BASE   0x21000
#define TIOCP_CONFIG_SIZE   0x8000
#define TIOCP_TYPE1_BASE    0x28000
#define TIOCP_DEVIO_BASE    0x200000
#define TIOCP_DEVIO_FLUSH   0xa00000
#define TIOCP_DEVIO_SIZE    0x600000
#define TIOCP_MEM_BASE      0x40000000
#define TIOCP_MEM_SIZE      0x40000000

/* Interim: chips' generated TIOCP header replaces these offsets. */
#define CP_ID               0x000
#define CP_STATUS           0x008
#define CP_CONTROL          0x020
#define CP_TARGET_FLUSH     0x050
#define CP_DIR_MAP          0x080
#define CP_PCI_CFG          0x0c8
#define CP_INT_STATUS       0x100
#define CP_INT_ENABLE       0x108
#define CP_INT_RESET        0x110
#define CP_INT_ADDR         0x130
#define CP_FORCE_ALWAYS     0x180
#define CP_FORCE_PIN        0x1c0
#define CP_DEVICE           0x200
#define CP_WRITE_FLUSH      0x240

/* The PROM takes 0xe000 and 0xe010 for a TIOCP; which is which is assumed. */
#define CP_PART_NUM         0xe000
#define CP_PART_CORELET     0x10
#define CP_MFGR_NUM         0x24
#define CP_CONTROL_PAGE     BIT_ULL(21)
#define CP_CONTROL_RO       0x33ULL
#define CP_PINS             8
#define CP_ID_REV_SHIFT     28
#define CP_PIN_MASK         0xffULL
#define CP_INT_DEST_ADDR    MAKE_64BIT_MASK(3, 51)
#define CP_INT_VECTOR       MAKE_64BIT_MASK(56, 8)
#define CP_CORETALK_BITS    54
#define CP_DEVICE_MEM       BIT_ULL(12)
#define CP_DIR_ADD512       BIT_ULL(17)
#define CP_ATE_VALID        BIT_ULL(0)
#define CP_MAPPED_BASE      0x40000000ULL
#define CP_MAPPED_SWAP      BIT_ULL(29)
#define CP_DIRECT_BASE      0x80000000ULL
/* Bits 63:60 of a 64-bit address: a memory cycle, or an MSI store. */
#define CP_CMD_MEM          1
#define CP_CMD_MSI          3
#define CP_DIRECT64_SWAP    BIT_ULL(55)

struct SGITIOCPState {
    PCIHostState parent_obj;

    uint32_t corelet;
    uint8_t revision;
    MemoryRegion *dma_mr;
    uint64_t reg[TIOCP_REG_WORDS];
    uint64_t ram[TIOCP_RAM_SIZE / 8];   /* map entries first */
    uint8_t pins;

    MemoryRegion window;
    MemoryRegion undecoded;
    MemoryRegion admin;
    MemoryRegion ram_window;
    MemoryRegion config;
    MemoryRegion devio;
    MemoryRegion devio_flush;
    MemoryRegion mem_alias;
    MemoryRegion pci_mem;
    MemoryRegion pci_io;
    AddressSpace pci_mem_as;
    AddressSpace pci_io_as;
    AddressSpace dma_mr_as;
    IOMMUMemoryRegion iommu;
    AddressSpace dma_as;
};

#define REG(s, off) ((s)->reg[(off) / 8])

/* Log and fail an access the model does not take. */
static MemTxResult tiocp_refuse(SGITIOCPState *s, hwaddr off, unsigned size,
                                bool write, uint64_t value, const char *why,
                                MemTxResult result)
{
    qemu_log_mask(LOG_UNIMP, "sgi-tiocp%u: unsupported %s at 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 ": %s\n", s->corelet,
                  write ? "write" : "read", off, size, value, why);
    return result;
}

/* A pin's vector (cp_int_addr bits 63:56) is stored in bits 7:0 of the word. */
static void tiocp_send(SGITIOCPState *s, unsigned pin)
{
    uint64_t dest = REG(s, CP_INT_ADDR + pin * 8);
    uint8_t bytes[8];

    if (!(dest & CP_INT_DEST_ADDR)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tiocp%u: interrupt pin %u has no "
                      "destination in cp_int_addr\n", s->corelet, pin);
        return;
    }
    stq_le_p(bytes, (dest & CP_INT_VECTOR) >> 56);
    if (address_space_write(&s->dma_mr_as, dest & CP_INT_DEST_ADDR,
                            MEMTXATTRS_UNSPECIFIED, bytes, sizeof(bytes))
        != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tiocp%u: interrupt pin %u store "
                      "to 0x%" PRIx64 " failed\n", s->corelet, pin,
                      (uint64_t)(dest & CP_INT_DEST_ADDR));
    }
}

static void tiocp_set_irq(void *opaque, int pin, int level)
{
    SGITIOCPState *s = opaque;
    uint8_t bit = BIT(pin);
    bool rise = level && !(s->pins & bit);

    trace_sgi_tiocp_pin(s->corelet, pin, level, REG(s, CP_INT_ENABLE));
    s->pins = level ? s->pins | bit : s->pins & ~bit;
    if (rise && (REG(s, CP_INT_ENABLE) & bit)) {
        tiocp_send(s, pin);
    }
}

/* INTA and INTC of device d reach pin d - 1, INTB and INTD pin d + 3. */
static int tiocp_map_irq(PCIDevice *dev, int pin)
{
    return (PCI_SLOT(dev->devfn) + (pin & 1 ? 3 : 7)) % CP_PINS;
}

static MemTxResult tiocp_reg_read(void *opaque, hwaddr off, uint64_t *data,
                                  unsigned size, MemTxAttrs attrs)
{
    SGITIOCPState *s = opaque;
    uint64_t value;

    *data = 0;
    if ((size != 8 && size != 4) || (off & (size - 1))) {
        return tiocp_refuse(s, off, size, false, 0,
                            "registers take 4- and 8-byte loads",
                            MEMTX_ERROR);
    }
    switch (off & ~7ULL) {
    case CP_ID:
        value = (uint64_t)(CP_PART_NUM + s->corelet * CP_PART_CORELET) << 12 |
                CP_MFGR_NUM << 1 | 1 |
                (uint64_t)s->revision << CP_ID_REV_SHIFT;
        break;
    case CP_INT_STATUS:
        value = (REG(s, CP_INT_STATUS) & ~CP_PIN_MASK) | s->pins;
        break;
    case CP_CONTROL:
        value = (REG(s, CP_CONTROL) & ~CP_CONTROL_RO) | s->corelet;
        break;
    case CP_STATUS:         /* conventional PCI, the mode modelled */
    case CP_TARGET_FLUSH:
    case CP_INT_RESET:
    case CP_WRITE_FLUSH ... CP_WRITE_FLUSH + 0x1f:
        value = 0;
        break;
    default:
        value = REG(s, off & ~7ULL);
    }
    *data = size == 8 ? value : extract64(value, (off & 4) * 8, 32);
    return MEMTX_OK;
}

static MemTxResult tiocp_reg_write(void *opaque, hwaddr off, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    SGITIOCPState *s = opaque;
    uint64_t rise;

    if (size != 8 || (off & 7)) {
        return tiocp_refuse(s, off, size, true, value,
                            "registers take 8-byte stores", MEMTX_ERROR);
    }
    trace_sgi_tiocp_reg_write(s->corelet, off, value);
    switch (off) {
    case CP_ID:
    case CP_STATUS:
    case CP_INT_STATUS:
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tiocp%u: store to read-only "
                      "register 0x%" HWADDR_PRIx " ignored\n", s->corelet, off);
        break;
    case CP_TARGET_FLUSH:
    case CP_WRITE_FLUSH ... CP_WRITE_FLUSH + 0x1f:
        break;
    case CP_INT_RESET:
        REG(s, CP_INT_STATUS) &= ~value;
        break;
    case CP_INT_ENABLE:
        /* A pin already high interrupts when it is enabled (inferred). */
        rise = value & ~REG(s, off) & s->pins;
        REG(s, off) = value;
        for (unsigned pin = 0; pin < CP_PINS; pin++) {
            if (rise & BIT(pin)) {
                tiocp_send(s, pin);
            }
        }
        break;
    case CP_FORCE_ALWAYS ... CP_FORCE_ALWAYS + 0x3f:
        tiocp_send(s, (off - CP_FORCE_ALWAYS) / 8);
        break;
    case CP_FORCE_PIN ... CP_FORCE_PIN + 0x3f:
        /* Only while the pin is high and enabled, as on the PIC. */
        if (s->pins & REG(s, CP_INT_ENABLE) & BIT((off - CP_FORCE_PIN) / 8)) {
            tiocp_send(s, (off - CP_FORCE_PIN) / 8);
        }
        break;
    default:
        REG(s, off) = value;
    }
    return MEMTX_OK;
}

/* The word of internal RAM at @off, the gaps between the RAMs included. */
static uint64_t *tiocp_ram_word(SGITIOCPState *s, hwaddr off)
{
    if (off >= TIOCP_ATE_MP && off < TIOCP_ATE_MP + TIOCP_ATES * 8) {
        off -= TIOCP_ATE_MP;
    }
    return &s->ram[off / 8];
}

static MemTxResult tiocp_ram_read(void *opaque, hwaddr off, uint64_t *data,
                                  unsigned size, MemTxAttrs attrs)
{
    SGITIOCPState *s = opaque;

    *data = 0;
    if (size != 8 || (off & 7)) {
        return tiocp_refuse(s, TIOCP_RAM_BASE + off, size, false, 0,
                            "the internal RAMs take 8-byte accesses",
                            MEMTX_ERROR);
    }
    *data = *tiocp_ram_word(s, off);
    return MEMTX_OK;
}

static MemTxResult tiocp_ram_write(void *opaque, hwaddr off, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    SGITIOCPState *s = opaque;

    if (size != 8 || (off & 7)) {
        return tiocp_refuse(s, TIOCP_RAM_BASE + off, size, true, value,
                            "the internal RAMs take 8-byte accesses",
                            MEMTX_ERROR);
    }
    *tiocp_ram_word(s, off) = value;
    return MEMTX_OK;
}

/*
 * Type 0 cycles, 4 KiB for each of devices 1 to 7, then the type 1 window,
 * whose bus and device come from cp_pci_cfg.
 */
static MemTxResult tiocp_config(SGITIOCPState *s, hwaddr off, uint64_t *value,
                                unsigned size, bool write)
{
    hwaddr at = TIOCP_CONFIG_BASE + off;
    unsigned bus = pci_bus_num(PCI_HOST_BRIDGE(s)->bus);
    unsigned dev = (off >> 12) + 1;
    unsigned reg = off & 0xff;
    PCIDevice *pdev;

    if (size > 4 || (off & (size - 1)) || (off & 0x800)) {
        return tiocp_refuse(s, at, size, write, *value,
                            "not a configuration access of 1, 2 or 4 bytes",
                            MEMTX_ERROR);
    }
    if (at >= TIOCP_TYPE1_BASE) {
        bus = extract64(REG(s, CP_PCI_CFG), 16, 8);
        dev = extract64(REG(s, CP_PCI_CFG), 11, 5);
    }
    pdev = pci_find_device(PCI_HOST_BRIDGE(s)->bus, bus,
                           PCI_DEVFN(dev, (off >> 8) & 7));
    if (!pdev) {
        /* What an empty slot does here is not established. */
        if (!write) {
            *value = MAKE_64BIT_MASK(0, size * 8);
        }
    } else if (write) {
        pci_host_config_write_common(pdev, reg, pci_config_size(pdev), *value,
                                     size);
    } else {
        *value = pci_host_config_read_common(pdev, reg, pci_config_size(pdev),
                                             size);
    }
    trace_sgi_tiocp_config(s->corelet, write ? "write" : "read", bus, dev,
                           (off >> 8) & 7, reg, size, *value);
    return MEMTX_OK;
}

static MemTxResult tiocp_config_read(void *opaque, hwaddr off, uint64_t *data,
                                     unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return tiocp_config(opaque, off, data, size, false);
}

static MemTxResult tiocp_config_write(void *opaque, hwaddr off, uint64_t value,
                                      unsigned size, MemTxAttrs attrs)
{
    return tiocp_config(opaque, off, &value, size, true);
}

/*
 * The four device windows: 2 MiB for devices 0 and 1, 1 MiB for 2 and 3, each
 * at the PCI address and in the space its Device(x) register gives.
 */
static MemTxResult tiocp_devio(SGITIOCPState *s, hwaddr off, uint64_t *value,
                               unsigned size, bool write)
{
    unsigned n = off < 0x400000 ? off >> 21 : (off >> 20) - 2;
    hwaddr in = off & (n < 2 ? 0x1fffff : 0xfffff);
    uint64_t device = REG(s, CP_DEVICE + n * 8);
    uint64_t base = (device & (n < 2 ? 0xffe : 0xfff)) << 20;
    AddressSpace *as = device & CP_DEVICE_MEM ? &s->pci_mem_as :
                                                &s->pci_io_as;
    uint8_t bytes[8];
    MemTxResult r;

    stn_le_p(bytes, size, *value);
    r = address_space_rw(as, base + in, MEMTXATTRS_UNSPECIFIED, bytes, size,
                         write);
    if (r != MEMTX_OK) {
        return tiocp_refuse(s, TIOCP_DEVIO_BASE + off, size, write, *value,
                            "no PCI device answers in this window", r);
    }
    if (!write) {
        *value = ldn_le_p(bytes, size);
    }
    return MEMTX_OK;
}

static MemTxResult tiocp_devio_read(void *opaque, hwaddr off, uint64_t *data,
                                    unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return tiocp_devio(opaque, off, data, size, false);
}

static MemTxResult tiocp_devio_write(void *opaque, hwaddr off, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    return tiocp_devio(opaque, off, &value, size, true);
}

static MemTxResult tiocp_undecoded_read(void *opaque, hwaddr off,
                                        uint64_t *data, unsigned size,
                                        MemTxAttrs attrs)
{
    *data = 0;
    return tiocp_refuse(opaque, off, size, false, 0, "no register or window",
                        MEMTX_DECODE_ERROR);
}

static MemTxResult tiocp_undecoded_write(void *opaque, hwaddr off,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    return tiocp_refuse(opaque, off, size, true, value,
                        "no register or window", MEMTX_DECODE_ERROR);
}

#define TIOCP_OPS(name)                                                     \
    static const MemoryRegionOps tiocp_##name##_ops = {                     \
        .read_with_attrs = tiocp_##name##_read,                             \
        .write_with_attrs = tiocp_##name##_write,                           \
        .endianness = DEVICE_LITTLE_ENDIAN,                                 \
        .valid = { .min_access_size = 1, .max_access_size = 8,              \
                   .unaligned = true },                                     \
        .impl = { .min_access_size = 1, .max_access_size = 8,               \
                  .unaligned = true },                                      \
    }

TIOCP_OPS(reg);
TIOCP_OPS(ram);
TIOCP_OPS(config);
TIOCP_OPS(devio);
TIOCP_OPS(undecoded);

static IOMMUTLBEntry tiocp_translate(IOMMUMemoryRegion *iommu, hwaddr addr,
                                     IOMMUAccessFlags flag, int iommu_idx)
{
    SGITIOCPState *s = container_of(iommu, SGITIOCPState, iommu);
    IOMMUTLBEntry entry = {
        .target_as = &s->dma_mr_as,
        .iova = addr & ~0xfffULL,
        .addr_mask = 0xfff,
        .perm = IOMMU_NONE,
    };
    const char *why = "address outside every DMA window";
    uint64_t to;

    if (addr >> 60 == CP_CMD_MEM || addr >> 60 == CP_CMD_MSI) {
        if (addr & CP_DIRECT64_SWAP) {
            why = "64-bit direct with byte swap";
            goto refuse;
        }
        to = addr;
    } else if (addr >= CP_DIRECT_BASE && addr <= UINT32_MAX) {
        uint64_t map = REG(s, CP_DIR_MAP);

        to = extract64(map, 20, 6) << 48 | extract64(map, 0, 17) << 31;
        to += (map & CP_DIR_ADD512 ? 1ULL << 29 : 0) + (addr - CP_DIRECT_BASE);
    } else if (addr >= CP_MAPPED_BASE && addr < CP_DIRECT_BASE) {
        unsigned shift = REG(s, CP_CONTROL) & CP_CONTROL_PAGE ? 14 : 12;
        uint64_t page = (addr & (CP_MAPPED_SWAP - 1)) >> shift;

        if (addr & CP_MAPPED_SWAP) {
            why = "mapped DMA with byte swap";
            goto refuse;
        }
        if (page >= TIOCP_ATES || !(s->ram[page] & CP_ATE_VALID)) {
            why = "no valid map entry";
            goto refuse;
        }
        to = (s->ram[page] & ~MAKE_64BIT_MASK(0, shift)) |
             (addr & MAKE_64BIT_MASK(0, shift));
    } else {
        goto refuse;
    }
    entry.translated_addr = to & MAKE_64BIT_MASK(0, CP_CORETALK_BITS) &
                            ~entry.addr_mask;
    entry.perm = IOMMU_RW;
    return entry;
refuse:
    qemu_log_mask(LOG_UNIMP, "sgi-tiocp%u: unsupported DMA at 0x%" HWADDR_PRIx
                  ": %s\n", s->corelet, addr, why);
    return entry;
}

static int tiocp_notify_flags(IOMMUMemoryRegion *iommu,
                              IOMMUNotifierFlag old_flags,
                              IOMMUNotifierFlag new_flags, Error **errp)
{
    if (new_flags != IOMMU_NOTIFIER_NONE) {
        error_setg(errp, "sgi-tiocp does not support cached DMA mappings");
        return -EINVAL;
    }
    return 0;
}

static void tiocp_iommu_class_init(ObjectClass *klass, const void *data)
{
    IOMMUMemoryRegionClass *ic = IOMMU_MEMORY_REGION_CLASS(klass);

    ic->translate = tiocp_translate;
    ic->notify_flag_changed = tiocp_notify_flags;
}

static const TypeInfo tiocp_iommu_info = {
    .name = TYPE_SGI_TIOCP_IOMMU,
    .parent = TYPE_IOMMU_MEMORY_REGION,
    .class_init = tiocp_iommu_class_init,
};

static AddressSpace *tiocp_dma_as(PCIBus *bus, void *opaque, int devfn)
{
    SGITIOCPState *s = opaque;

    return &s->dma_as;
}

static const PCIIOMMUOps tiocp_iommu_ops = {
    .get_address_space = tiocp_dma_as,
};

static void tiocp_reset_hold(Object *obj, ResetType type)
{
    SGITIOCPState *s = SGI_TIOCP(obj);

    /* Pin levels are the devices' to drop as they reset. */
    memset(s->reg, 0, sizeof(s->reg));
    memset(s->ram, 0, sizeof(s->ram));
}

PCIBus *sgi_tiocp_pci_bus(SGITIOCPState *s)
{
    return PCI_HOST_BRIDGE(s)->bus;
}

static void tiocp_init_window(SGITIOCPState *s, MemoryRegion *mr,
                              const MemoryRegionOps *ops, const char *name,
                              hwaddr base, uint64_t size)
{
    memory_region_init_io(mr, OBJECT(s), ops, s, name, size);
    memory_region_add_subregion(&s->window, base, mr);
}

static void tiocp_realize(DeviceState *dev, Error **errp)
{
    SGITIOCPState *s = SGI_TIOCP(dev);
    PCIHostState *phb = PCI_HOST_BRIDGE(dev);
    g_autofree char *bus_name = NULL;

    if (!s->dma_mr) {
        error_setg(errp, "sgi-tiocp: the dma-memory link is not set");
        return;
    }
    if (s->corelet > 1) {
        error_setg(errp, "sgi-tiocp: corelet must be 0 or 1");
        return;
    }
    if (s->revision > 15) {
        error_setg(errp, "sgi-tiocp: revision must be 0 to 15");
        return;
    }
    address_space_init(&s->dma_mr_as, s->dma_mr, "sgi-tiocp.dma-memory");
    memory_region_init(&s->pci_mem, OBJECT(s), "sgi-tiocp.pci-mem",
                       UINT64_MAX);
    memory_region_init(&s->pci_io, OBJECT(s), "sgi-tiocp.pci-io", 1ULL << 32);
    address_space_init(&s->pci_mem_as, &s->pci_mem, "sgi-tiocp.pci-mem");
    address_space_init(&s->pci_io_as, &s->pci_io, "sgi-tiocp.pci-io");

    memory_region_init(&s->window, OBJECT(s), "sgi-tiocp.window",
                       TIOCP_WINDOW_SIZE);
    memory_region_init_io(&s->undecoded, OBJECT(s), &tiocp_undecoded_ops, s,
                          "sgi-tiocp.undecoded", TIOCP_WINDOW_SIZE);
    memory_region_add_subregion_overlap(&s->window, 0, &s->undecoded, -1);
    tiocp_init_window(s, &s->admin, &tiocp_reg_ops, "sgi-tiocp.registers", 0,
                      TIOCP_REG_SIZE);
    tiocp_init_window(s, &s->ram_window, &tiocp_ram_ops, "sgi-tiocp.ram",
                      TIOCP_RAM_BASE, TIOCP_RAM_SIZE);
    tiocp_init_window(s, &s->config, &tiocp_config_ops, "sgi-tiocp.config",
                      TIOCP_CONFIG_BASE, TIOCP_CONFIG_SIZE);
    tiocp_init_window(s, &s->devio, &tiocp_devio_ops, "sgi-tiocp.devio",
                      TIOCP_DEVIO_BASE, TIOCP_DEVIO_SIZE);
    /* The same windows with a write flush, which has nothing to flush. */
    tiocp_init_window(s, &s->devio_flush, &tiocp_devio_ops,
                      "sgi-tiocp.devio-flush", TIOCP_DEVIO_FLUSH,
                      TIOCP_DEVIO_SIZE);
    memory_region_init_alias(&s->mem_alias, OBJECT(s), "sgi-tiocp.mem",
                             &s->pci_mem, 0, TIOCP_MEM_SIZE);
    memory_region_add_subregion(&s->window, TIOCP_MEM_BASE, &s->mem_alias);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->window);

    bus_name = g_strdup_printf("tiocp%u-pci", s->corelet);
    phb->bus = pci_register_root_bus(dev, bus_name, tiocp_set_irq,
                                     tiocp_map_irq, s, &s->pci_mem,
                                     &s->pci_io, PCI_DEVFN(1, 0), CP_PINS,
                                     TYPE_PCI_BUS);
    memory_region_init_iommu(&s->iommu, sizeof(s->iommu),
                             TYPE_SGI_TIOCP_IOMMU, OBJECT(s),
                             "sgi-tiocp.dma", UINT64_MAX);
    address_space_init(&s->dma_as, MEMORY_REGION(&s->iommu), "sgi-tiocp.dma");
    pci_setup_iommu(phb->bus, &tiocp_iommu_ops, s);
}

static void tiocp_unrealize(DeviceState *dev)
{
    SGITIOCPState *s = SGI_TIOCP(dev);

    address_space_destroy(&s->dma_as);
    address_space_destroy(&s->pci_io_as);
    address_space_destroy(&s->pci_mem_as);
    address_space_destroy(&s->dma_mr_as);
}

static const VMStateDescription vmstate_tiocp = {
    .name = "sgi-tiocp",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(reg, SGITIOCPState, TIOCP_REG_WORDS),
        VMSTATE_UINT64_ARRAY(ram, SGITIOCPState, TIOCP_RAM_SIZE / 8),
        VMSTATE_UINT8(pins, SGITIOCPState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property tiocp_properties[] = {
    DEFINE_PROP_UINT32("corelet", SGITIOCPState, corelet, 0),
    DEFINE_PROP_UINT8("revision", SGITIOCPState, revision, 0),
    DEFINE_PROP_LINK("dma-memory", SGITIOCPState, dma_mr, TYPE_MEMORY_REGION,
                     MemoryRegion *),
};

static void tiocp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = tiocp_realize;
    dc->unrealize = tiocp_unrealize;
    dc->vmsd = &vmstate_tiocp;
    dc->user_creatable = false;
    rc->phases.hold = tiocp_reset_hold;
    device_class_set_props(dc, tiocp_properties);
}

static const TypeInfo tiocp_info = {
    .name = TYPE_SGI_TIOCP,
    .parent = TYPE_PCI_HOST_BRIDGE,
    .instance_size = sizeof(SGITIOCPState),
    .class_init = tiocp_class_init,
};

static void tiocp_register_types(void)
{
    type_register_static(&tiocp_iommu_info);
    type_register_static(&tiocp_info);
}

type_init(tiocp_register_types)
