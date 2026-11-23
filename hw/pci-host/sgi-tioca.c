/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The TIOCA, the AGP and PCI host bridge on a TIO corelet. Register names are
 * Linux's struct tioca. docs/system/ia64/tioca.rst rates each behaviour.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "hw/pci-host/sgi-tioca.h"
#include "hw/core/qdev-properties.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "trace.h"

/* The corelet's widget space and the windows in it, as offsets into it. */
#define TIOCA_WINDOW_SIZE   0x100000000ULL
#define TIOCA_REG_SIZE      0x248
#define TIOCA_ARRAY0_BASE   0x20000
#define TIOCA_ARRAY0_SIZE   0x4000
#define TIOCA_ARRAY1_BASE   0x30000
#define TIOCA_ARRAY1_SIZE   0x2000
#define TIOCA_CONFIG_BASE   0x1000000
#define TIOCA_CONFIG_SIZE   0x1000000
#define TIOCA_IO_BASE       0x3000000
#define TIOCA_IO_SIZE       0x5000000
#define TIOCA_LEGACY_BASE   0x8000000
#define TIOCA_LEGACY_SIZE   0x8000000
#define TIOCA_MEM_BASE      0x40000000
#define TIOCA_MEM_SIZE      0xc0000000ULL

/* The struct tioca members the model acts on; the rest is storage. */
#define CA_ID                   0x000
#define CA_CONTROL1             0x008
#define CA_INT_STATUS           0x050
#define CA_INT_STATUS_ALIAS     0x058
#define CA_MULT_ERROR           0x060
#define CA_MULT_ERROR_ALIAS     0x068
#define TIOCA_REG_WORDS         (TIOCA_REG_SIZE / 8)

#define CA_PART_NUM             0xe020
#define CA_MFGR_NUM             0x24
#define CA_ID_VALUE             (((uint64_t)CA_PART_NUM << 12) | \
                                 ((uint64_t)CA_MFGR_NUM << 1))

#define CA_SWAP_BITS            0x3f
#define CA_PIO_ADDR_OFFSET      MAKE_64BIT_MASK(24, 8)

#define PCI_IDSEL_BITS          0xff
#define PCI_FUNC_SHIFT          8

struct SGITIOCAState {
    PCIHostState parent_obj;

    uint64_t reg[TIOCA_REG_WORDS];
    bool array_logged;

    MemoryRegion window;
    MemoryRegion undecoded;
    MemoryRegion admin;
    MemoryRegion array0;
    MemoryRegion array1;
    MemoryRegion config;
    MemoryRegion io_alias;
    MemoryRegion legacy;
    MemoryRegion mem_alias;
    MemoryRegion pci_mem;
    MemoryRegion pci_io;
    AddressSpace pci_mem_as;
};

#define REG(s, off) ((s)->reg[(off) / 8])

/* Log and fail an access the model does not take. */
static MemTxResult tioca_refuse(hwaddr off, unsigned size, bool write,
                                uint64_t value, const char *why,
                                MemTxResult result)
{
    qemu_log_mask(LOG_UNIMP, "sgi-tioca: unsupported %s at 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 ": %s\n",
                  write ? "write" : "read", off, size, value, why);
    return result;
}

static MemTxResult tioca_reg_read(void *opaque, hwaddr off, uint64_t *data,
                                  unsigned size, MemTxAttrs attrs)
{
    SGITIOCAState *s = opaque;

    *data = 0;
    if (size != 8 || (off & 7)) {
        return tioca_refuse(off, size, false, 0,
                            "registers take 8-byte accesses", MEMTX_ERROR);
    }
    switch (off) {
    case CA_ID:
        *data = CA_ID_VALUE;
        break;
    case CA_INT_STATUS_ALIAS:
        *data = REG(s, CA_INT_STATUS);
        break;
    case CA_MULT_ERROR_ALIAS:
        *data = REG(s, CA_MULT_ERROR);
        break;
    default:
        *data = REG(s, off);
    }
    return MEMTX_OK;
}

static MemTxResult tioca_reg_write(void *opaque, hwaddr off, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    SGITIOCAState *s = opaque;

    if (size != 8 || (off & 7)) {
        return tioca_refuse(off, size, true, value,
                            "registers take 8-byte accesses", MEMTX_ERROR);
    }
    if (off == CA_ID) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tioca: store to ca_id ignored\n");
        return MEMTX_OK;
    }
    trace_sgi_tioca_reg_write(off, value);
    switch (off) {
    case CA_INT_STATUS_ALIAS:
        REG(s, CA_INT_STATUS) &= ~value;
        break;
    case CA_MULT_ERROR_ALIAS:
        REG(s, CA_MULT_ERROR) &= ~value;
        break;
    case CA_CONTROL1:
        if (value & CA_SWAP_BITS) {
            qemu_log_mask(LOG_UNIMP, "sgi-tioca: ca_control1 byte-swap bits "
                          "0x%" PRIx64 " set: no effect\n",
                          value & CA_SWAP_BITS);
        }
        REG(s, off) = value;
        break;
    default:
        REG(s, off) = value;
    }
    return MEMTX_OK;
}

static const MemoryRegionOps tioca_reg_ops = {
    .read_with_attrs = tioca_reg_read,
    .write_with_attrs = tioca_reg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static MemTxResult tioca_array_read(void *opaque, hwaddr off, uint64_t *data,
                                    unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return tioca_refuse(off, size, false, 0,
                        "the internal arrays are write-only here",
                        MEMTX_ERROR);
}

static MemTxResult tioca_array_write(void *opaque, hwaddr off, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    SGITIOCAState *s = opaque;

    if (size != 8 || (off & 7)) {
        return tioca_refuse(off, size, true, value,
                            "the internal arrays take aligned 8-byte stores",
                            MEMTX_ERROR);
    }
    if (!s->array_logged) {
        s->array_logged = true;
        qemu_log_mask(LOG_UNIMP, "sgi-tioca: stores to the internal arrays "
                      "are accepted and discarded\n");
    }
    return MEMTX_OK;
}

static const MemoryRegionOps tioca_array_ops = {
    .read_with_attrs = tioca_array_read,
    .write_with_attrs = tioca_array_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* Type 0 cycle: bits 23:16 one-hot device, 10:8 function, 7:0 register. */
static MemTxResult tioca_config_access(SGITIOCAState *s, hwaddr off,
                                       uint64_t *value, unsigned size,
                                       bool write)
{
    hwaddr at = TIOCA_CONFIG_BASE + off;
    unsigned idsel = (off >> 16) & PCI_IDSEL_BITS;
    unsigned reg = off & 0xff;
    PCIDevice *dev;

    if (size != 2 && size != 4) {
        return tioca_refuse(at, size, write, *value,
                            "configuration accesses are 2 or 4 bytes",
                            MEMTX_ERROR);
    }
    if ((off & 0xf800) || !idsel || (idsel & (idsel - 1))) {
        return tioca_refuse(at, size, write, *value,
                            "not a type 0 cycle for one device",
                            MEMTX_DECODE_ERROR);
    }
    if (reg & (size - 1)) {
        return tioca_refuse(at, size, write, *value, "unaligned", MEMTX_ERROR);
    }
    dev = pci_find_device(PCI_HOST_BRIDGE(s)->bus, 0,
                          PCI_DEVFN(ctz32(idsel),
                                    (off >> PCI_FUNC_SHIFT) & 7));
    if (!dev) {
        if (!write) {
            *value = MAKE_64BIT_MASK(0, size * 8);
        }
    } else if (write) {
        pci_host_config_write_common(dev, reg, pci_config_size(dev), *value,
                                     size);
    } else {
        *value = pci_host_config_read_common(dev, reg, pci_config_size(dev),
                                             size);
    }
    return MEMTX_OK;
}

static MemTxResult tioca_config_read(void *opaque, hwaddr off, uint64_t *data,
                                     unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return tioca_config_access(opaque, off, data, size, false);
}

static MemTxResult tioca_config_write(void *opaque, hwaddr off,
                                      uint64_t value, unsigned size,
                                      MemTxAttrs attrs)
{
    return tioca_config_access(opaque, off, &value, size, true);
}

static const MemoryRegionOps tioca_config_ops = {
    .read_with_attrs = tioca_config_read,
    .write_with_attrs = tioca_config_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* PCI memory below 128 MiB, at the offset ca_control1's field gives. */
static MemTxResult tioca_legacy_access(SGITIOCAState *s, hwaddr off,
                                       uint64_t *value, unsigned size,
                                       bool write)
{
    uint8_t bytes[8] = { 0 };
    MemTxResult result;

    if (REG(s, CA_CONTROL1) & CA_PIO_ADDR_OFFSET) {
        return tioca_refuse(TIOCA_LEGACY_BASE + off, size, write, *value,
                            "ca_control1 PIO address offset is not zero",
                            MEMTX_ERROR);
    }
    if (write) {
        stn_le_p(bytes, size, *value);
    }
    result = address_space_rw(&s->pci_mem_as, off, MEMTXATTRS_UNSPECIFIED,
                              bytes, size, write);
    if (!write) {
        *value = ldn_le_p(bytes, size);
    }
    return result;
}

static MemTxResult tioca_legacy_read(void *opaque, hwaddr off, uint64_t *data,
                                     unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return tioca_legacy_access(opaque, off, data, size, false);
}

static MemTxResult tioca_legacy_write(void *opaque, hwaddr off,
                                      uint64_t value, unsigned size,
                                      MemTxAttrs attrs)
{
    return tioca_legacy_access(opaque, off, &value, size, true);
}

static const MemoryRegionOps tioca_legacy_ops = {
    .read_with_attrs = tioca_legacy_read,
    .write_with_attrs = tioca_legacy_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static MemTxResult tioca_undecoded_read(void *opaque, hwaddr off,
                                        uint64_t *data, unsigned size,
                                        MemTxAttrs attrs)
{
    *data = 0;
    return tioca_refuse(off, size, false, 0, "no register or window",
                        MEMTX_DECODE_ERROR);
}

static MemTxResult tioca_undecoded_write(void *opaque, hwaddr off,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    return tioca_refuse(off, size, true, value, "no register or window",
                        MEMTX_DECODE_ERROR);
}

static const MemoryRegionOps tioca_undecoded_ops = {
    .read_with_attrs = tioca_undecoded_read,
    .write_with_attrs = tioca_undecoded_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* Nothing takes an interrupt yet: log the pin. */
static void tioca_set_irq(void *opaque, int pin, int level)
{
    qemu_log_mask(LOG_UNIMP, "sgi-tioca: INT%c level %d is not delivered\n",
                  'A' + pin, level);
}

static int tioca_map_irq(PCIDevice *dev, int pin)
{
    return pin & 1;
}

static void tioca_reset_hold(Object *obj, ResetType type)
{
    SGITIOCAState *s = SGI_TIOCA(obj);

    memset(s->reg, 0, sizeof(s->reg));
}

PCIBus *sgi_tioca_pci_bus(SGITIOCAState *s)
{
    return PCI_HOST_BRIDGE(s)->bus;
}

static void tioca_init_window(SGITIOCAState *s, MemoryRegion *mr,
                              const MemoryRegionOps *ops, const char *name,
                              hwaddr base, uint64_t size)
{
    memory_region_init_io(mr, OBJECT(s), ops, s, name, size);
    memory_region_add_subregion(&s->window, base, mr);
}

static void tioca_realize(DeviceState *dev, Error **errp)
{
    SGITIOCAState *s = SGI_TIOCA(dev);
    PCIHostState *phb = PCI_HOST_BRIDGE(dev);

    memory_region_init(&s->pci_mem, OBJECT(s), "sgi-tioca.pci-mem",
                       UINT64_MAX);
    memory_region_init(&s->pci_io, OBJECT(s), "sgi-tioca.pci-io",
                       TIOCA_IO_SIZE);
    address_space_init(&s->pci_mem_as, &s->pci_mem, "sgi-tioca.pci-mem");

    memory_region_init(&s->window, OBJECT(s), "sgi-tioca.window",
                       TIOCA_WINDOW_SIZE);
    memory_region_init_io(&s->undecoded, OBJECT(s), &tioca_undecoded_ops, s,
                          "sgi-tioca.undecoded", TIOCA_WINDOW_SIZE);
    memory_region_add_subregion_overlap(&s->window, 0, &s->undecoded, -1);
    tioca_init_window(s, &s->admin, &tioca_reg_ops, "sgi-tioca.registers", 0,
                      TIOCA_REG_SIZE);
    tioca_init_window(s, &s->array0, &tioca_array_ops, "sgi-tioca.array0",
                      TIOCA_ARRAY0_BASE, TIOCA_ARRAY0_SIZE);
    tioca_init_window(s, &s->array1, &tioca_array_ops, "sgi-tioca.array1",
                      TIOCA_ARRAY1_BASE, TIOCA_ARRAY1_SIZE);
    tioca_init_window(s, &s->config, &tioca_config_ops, "sgi-tioca.config",
                      TIOCA_CONFIG_BASE, TIOCA_CONFIG_SIZE);
    memory_region_init_alias(&s->io_alias, OBJECT(s), "sgi-tioca.io",
                             &s->pci_io, 0, TIOCA_IO_SIZE);
    memory_region_add_subregion(&s->window, TIOCA_IO_BASE, &s->io_alias);
    tioca_init_window(s, &s->legacy, &tioca_legacy_ops, "sgi-tioca.legacy",
                      TIOCA_LEGACY_BASE, TIOCA_LEGACY_SIZE);
    memory_region_init_alias(&s->mem_alias, OBJECT(s), "sgi-tioca.mem",
                             &s->pci_mem, 0, TIOCA_MEM_SIZE);
    memory_region_add_subregion(&s->window, TIOCA_MEM_BASE, &s->mem_alias);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->window);

    phb->bus = pci_register_root_bus(dev, NULL, tioca_set_irq, tioca_map_irq,
                                     s, &s->pci_mem, &s->pci_io, 0, 2,
                                     TYPE_PCI_BUS);
}

static void tioca_unrealize(DeviceState *dev)
{
    SGITIOCAState *s = SGI_TIOCA(dev);

    address_space_destroy(&s->pci_mem_as);
}

static const VMStateDescription vmstate_tioca = {
    .name = "sgi-tioca",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(reg, SGITIOCAState, TIOCA_REG_WORDS),
        VMSTATE_BOOL(array_logged, SGITIOCAState),
        VMSTATE_END_OF_LIST()
    }
};

static void tioca_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = tioca_realize;
    dc->unrealize = tioca_unrealize;
    dc->vmsd = &vmstate_tioca;
    dc->user_creatable = false;
    rc->phases.hold = tioca_reset_hold;
}

static const TypeInfo tioca_info = {
    .name = TYPE_SGI_TIOCA,
    .parent = TYPE_PCI_HOST_BRIDGE,
    .instance_size = sizeof(SGITIOCAState),
    .class_init = tioca_class_init,
};

static void tioca_register_types(void)
{
    type_register_static(&tioca_info);
}

type_init(tioca_register_types)
