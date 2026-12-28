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
#include "qapi/error.h"
#include "system/memory.h"
#include "trace.h"

#define TYPE_SGI_TIOCA_IOMMU "sgi-tioca-iommu"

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
#define CA_CONTROL2             0x010
#define CA_STATUS1              0x018
#define CA_STATUS2              0x020
#define CA_GART_APERATURE       0x028
#define CA_INTA_DEST_ADDR       0x038
#define CA_INTB_DEST_ADDR       0x040
#define CA_ERR_INT_DEST_ADDR    0x048
#define CA_INT_STATUS           0x050
#define CA_INT_STATUS_ALIAS     0x058
#define CA_MULT_ERROR           0x060
#define CA_MULT_ERROR_ALIAS     0x068
#define CA_FIRST_ERROR          0x070
#define CA_INT_MASK             0x078
#define CA_FORCE_INTA           0x0f0
#define CA_FORCE_INTB           0x0f8
#define CA_GART_PTR_TABLE       0x200
#define TIOCA_REG_WORDS         (TIOCA_REG_SIZE / 8)

#define CA_PART_NUM             0xe020
#define CA_MFGR_NUM             0x24
#define CA_ID_VALUE             (((uint64_t)CA_PART_NUM << 12) | \
                                 ((uint64_t)CA_MFGR_NUM << 1) | 1)

/* What a Prism's bridge read after a reset, before the PROM set it up. */
#define CA_CONTROL1_RESET       0x000005f000000a7fULL
#define CA_CONTROL2_RESET       0x611fff0c00000000ULL
/* The interrupt bits the chip has: the mask is all ones after a reset. */
#define CA_INT_BITS             0x3edff1ULL
#define CA_INT_PIN(pin)         BIT_ULL(17 + (pin))
/* The pins, and their second assertions, have destinations of their own. */
#define CA_INT_PIN_BITS         MAKE_64BIT_MASK(17, 4)
#define CA_INT_ERROR_BITS       (CA_INT_BITS & ~CA_INT_PIN_BITS)

/* The idle bridge: space and credit available, every buffer free. */
#define CA_STATUS1_IDLE         0x4060ULL
#define CA_STATUS1_PIN_N(pin)   BIT_ULL(2 + (pin))
#define CA_STATUS1_TLB_VALID    MAKE_64BIT_MASK(16, 8)
#define CA_STATUS2_IDLE         0x0388c08080808000ULL
#define CA_GART_FLUSH_TLB       BIT_ULL(36)

#define CA_SWAP_BITS            0x3f
#define CA_PIO_ADDR_OFFSET      MAKE_64BIT_MASK(24, 8)
#define CA_GART_PAGE_SIZE       BIT_ULL(1)
#define CA_GART_AP_SIZE_SHFT    12
#define CA_GART_AP_BASE         MAKE_64BIT_MASK(22, 42)
#define CA_GART_FETCH_ERR       BIT_ULL(4)
#define CA_GART_ENTRY_VALID     BIT_ULL(63)
#define CA_INT_DEST_ADDR        MAKE_64BIT_MASK(3, 51)
#define CA_INT_DEST_VECT_SHFT   56
#define CA_CORETALK_BITS        54
#define CA_DIRECT64_COHERENT    1

#define PCI_IDSEL_BITS          0xff
#define PCI_FUNC_SHIFT          8

struct SGITIOCAState {
    PCIHostState parent_obj;

    MemoryRegion *dma_mr;
    uint8_t corelet;
    char *bus_name;
    uint64_t reg[TIOCA_REG_WORDS];
    bool intx[2];
    bool err_irq;
    bool array_logged;

    MemoryRegion window;
    MemoryRegion undecoded;
    MemoryRegion admin;
    MemoryRegion array0;
    MemoryRegion array1;
    MemoryRegion config;
    MemoryRegion io_alias;
    MemoryRegion legacy;
    MemoryRegion io_abort;
    MemoryRegion mem_alias;
    MemoryRegion pci_mem;
    MemoryRegion pci_io;
    AddressSpace pci_mem_as;
    AddressSpace dma_mr_as;
    IOMMUMemoryRegion iommu;
    AddressSpace dma_as;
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

/* A vector goes to its coretalk address as an 8-byte store, vector on top. */
static bool tioca_store_vector(SGITIOCAState *s, uint64_t dest)
{
    uint64_t where = dest & CA_INT_DEST_ADDR;
    uint8_t bytes[8];

    stq_le_p(bytes, dest & MAKE_64BIT_MASK(CA_INT_DEST_VECT_SHFT, 8));
    return address_space_write(&s->dma_mr_as, where, MEMTXATTRS_UNSPECIFIED,
                               bytes, sizeof(bytes)) == MEMTX_OK;
}

/* Send a pin's interrupt, unless its mask bit is set. */
static void tioca_send_pin(SGITIOCAState *s, unsigned pin)
{
    uint64_t dest = REG(s, pin ? CA_INTB_DEST_ADDR : CA_INTA_DEST_ADDR);

    if (!(REG(s, CA_INT_MASK) & CA_INT_PIN(pin)) &&
        !tioca_store_vector(s, dest)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tioca: INT%c store to 0x%" PRIx64
                      " failed\n", 'A' + pin,
                      (uint64_t)(dest & CA_INT_DEST_ADDR));
    }
}

/*
 * The error line is level: any unmasked error bit of ca_int_status. A rising
 * edge stores the vector once; clearing the status drops it (*inferred*).
 */
static void tioca_update_error_irq(SGITIOCAState *s)
{
    bool level = REG(s, CA_INT_STATUS) & ~REG(s, CA_INT_MASK) &
                 CA_INT_ERROR_BITS;
    uint64_t dest = REG(s, CA_ERR_INT_DEST_ADDR);
    uint64_t where = dest & CA_INT_DEST_ADDR;

    if (level && !s->err_irq) {
        if (!where) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-tioca: error interrupt with "
                          "no destination in ca_err_int_dest_addr\n");
        } else if (!tioca_store_vector(s, dest)) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-tioca: error interrupt store "
                          "to 0x%" PRIx64 " failed\n", where);
        }
    }
    s->err_irq = level;
}

/* The credit fields never move; the pins read inverted. */
static uint64_t tioca_status1(SGITIOCAState *s)
{
    uint64_t v = REG(s, CA_STATUS1) | CA_STATUS1_IDLE | s->corelet;

    for (unsigned pin = 0; pin < 2; pin++) {
        if (!s->intx[pin]) {
            v |= CA_STATUS1_PIN_N(pin);
        }
    }
    return v;
}

static MemTxResult tioca_reg_read(void *opaque, hwaddr off, uint64_t *data,
                                  unsigned size, MemTxAttrs attrs)
{
    SGITIOCAState *s = opaque;

    *data = 0;
    if (off == CA_ID && size == 4) {
        /* The PROM's 4-byte ID load: the core keeps the low half. */
        *data = CA_ID_VALUE;
        return MEMTX_OK;
    }
    if (size != 8 || (off & 7)) {
        return tioca_refuse(off, size, false, 0,
                            "registers take 8-byte accesses", MEMTX_ERROR);
    }
    switch (off) {
    case CA_ID:
        *data = CA_ID_VALUE;
        break;
    case CA_STATUS1:
        *data = tioca_status1(s);
        break;
    case CA_STATUS2:
        *data = CA_STATUS2_IDLE;
        break;
    case CA_FORCE_INTA:
    case CA_FORCE_INTB:
        /* Write-only: what a read returns is not known. */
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
    uint64_t unmasked;

    if (size != 8 || (off & 7)) {
        return tioca_refuse(off, size, true, value,
                            "registers take 8-byte accesses", MEMTX_ERROR);
    }
    if (off == CA_ID || off == CA_STATUS1 || off == CA_STATUS2) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tioca: store to the read-only "
                      "register 0x%" HWADDR_PRIx " ignored\n", off);
        return MEMTX_OK;
    }
    trace_sgi_tioca_reg_write(off, value);
    switch (off) {
    case CA_INT_STATUS_ALIAS:
        REG(s, CA_INT_STATUS) &= ~value;
        tioca_update_error_irq(s);
        break;
    case CA_MULT_ERROR_ALIAS:
        REG(s, CA_MULT_ERROR) &= ~value;
        break;
    case CA_INT_MASK:
        unmasked = REG(s, off) & ~value;
        REG(s, off) = value & CA_INT_BITS;
        tioca_update_error_irq(s);
        /* A pin still held interrupts once its mask bit goes (inferred). */
        for (unsigned pin = 0; pin < 2; pin++) {
            if (s->intx[pin] && (unmasked & CA_INT_PIN(pin))) {
                tioca_send_pin(s, pin);
            }
        }
        break;
    case CA_FORCE_INTA:
    case CA_FORCE_INTB:
        tioca_send_pin(s, off == CA_FORCE_INTB);
        break;
    case CA_CONTROL2:
        if (value & CA_GART_FLUSH_TLB) {
            REG(s, CA_STATUS1) = 0;
        }
        REG(s, off) = value;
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

    /* The PROM reads the header type and writes the interrupt line as bytes. */
    if (size != 1 && size != 2 && size != 4) {
        return tioca_refuse(at, size, write, *value,
                            "configuration accesses are 1, 2 or 4 bytes",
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

/*
 * An I/O port no card claims ends in a master abort, which the bus reads as
 * ones. It must not be a bus error: the PROM reads one while it runs the ROM of
 * a card that real machines boot with.
 */
static uint64_t tioca_io_abort_read(void *opaque, hwaddr off, unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sgi-tioca: no card claims I/O port 0x%"
                  HWADDR_PRIx ", read as ones\n", off);
    return UINT64_MAX;
}

static void tioca_io_abort_write(void *opaque, hwaddr off, uint64_t value,
                                 unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sgi-tioca: no card claims I/O port 0x%"
                  HWADDR_PRIx ", write of 0x%" PRIx64 " dropped\n", off,
                  value);
}

static const MemoryRegionOps tioca_io_abort_ops = {
    .read = tioca_io_abort_read,
    .write = tioca_io_abort_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void tioca_gart_error(SGITIOCAState *s, hwaddr addr)
{
    bool latched = REG(s, CA_INT_STATUS) & CA_GART_FETCH_ERR;

    if (latched) {
        REG(s, CA_MULT_ERROR) |= CA_GART_FETCH_ERR;
    } else if (!(REG(s, CA_INT_STATUS) & CA_INT_ERROR_BITS)) {
        REG(s, CA_FIRST_ERROR) = CA_GART_FETCH_ERR;
    }
    REG(s, CA_INT_STATUS) |= CA_GART_FETCH_ERR;
    /* One line per latch: a draw into a bad entry fails once per pixel. */
    if (!latched) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-tioca: GART fetch error for DMA "
                      "0x%" HWADDR_PRIx ": entry invalid or unreadable, "
                      "latched in ca_int_status\n", addr);
    }
    tioca_update_error_irq(s);
}

static IOMMUTLBEntry tioca_translate(IOMMUMemoryRegion *iommu, hwaddr addr,
                                     IOMMUAccessFlags flag, int iommu_idx)
{
    SGITIOCAState *s = container_of(iommu, SGITIOCAState, iommu);
    IOMMUTLBEntry entry = {
        .target_as = &s->dma_mr_as,
        .iova = addr & ~0xfffULL,
        .addr_mask = 0xfff,
        .perm = IOMMU_NONE,
    };
    uint64_t ap = REG(s, CA_GART_APERATURE);
    uint64_t base = ap & CA_GART_AP_BASE;
    uint64_t size = (0x400 - ((ap >> CA_GART_AP_SIZE_SHFT) & 0x3ff)) << 22;
    const char *why;

    if (addr >> 60) {
        if (addr >> 60 != CA_DIRECT64_COHERENT) {
            why = "64-bit direct packet type other than coherent";
            goto refuse;
        }
        entry.translated_addr = addr & ~entry.addr_mask &
                                MAKE_64BIT_MASK(0, CA_CORETALK_BITS);
        entry.perm = IOMMU_RW;
        return entry;
    }
    if ((REG(s, CA_GART_PTR_TABLE) & 1) && addr >= base &&
        addr - base < size) {
        unsigned shift = ap & CA_GART_PAGE_SIZE ? 14 : 12;
        uint64_t table = REG(s, CA_GART_PTR_TABLE) & ~1ULL;
        MemTxResult res;
        uint64_t gart;

        gart = address_space_ldq_le(&s->dma_mr_as,
                                    table + ((addr - base) >> shift) * 8,
                                    MEMTXATTRS_UNSPECIFIED, &res);
        if (res != MEMTX_OK || !(gart & CA_GART_ENTRY_VALID)) {
            /* IOMMU_NONE asks about a mapping: no DMA, so nothing latches. */
            if (flag != IOMMU_NONE) {
                tioca_gart_error(s, addr);
            }
            return entry;
        }
        /* No TLB is modelled: say it is full, as a used bridge's reads. */
        if (flag != IOMMU_NONE) {
            REG(s, CA_STATUS1) = CA_STATUS1_TLB_VALID;
        }
        entry.addr_mask = (1ULL << shift) - 1;
        entry.iova = addr & ~entry.addr_mask;
        entry.translated_addr = ((gart & ~CA_GART_ENTRY_VALID) << 12) &
                                MAKE_64BIT_MASK(0, CA_CORETALK_BITS) &
                                ~entry.addr_mask;
        entry.perm = IOMMU_RW;
        return entry;
    }
    if (addr >= 0xc0000000ULL && addr <= UINT32_MAX) {
        why = "PCI 32-bit direct DMA";
    } else if (addr >= 0x40000000ULL && addr < (1ULL << 48)) {
        why = "AGP 48-bit direct DMA";
    } else {
        why = "address outside every DMA window";
    }
refuse:
    qemu_log_mask(LOG_UNIMP, "sgi-tioca: unsupported DMA at 0x%" HWADDR_PRIx
                  ": %s\n", addr, why);
    return entry;
}

static int tioca_notify_flags(IOMMUMemoryRegion *iommu,
                              IOMMUNotifierFlag old_flags,
                              IOMMUNotifierFlag new_flags, Error **errp)
{
    if (new_flags != IOMMU_NOTIFIER_NONE) {
        error_setg(errp, "sgi-tioca does not support cached DMA mappings");
        return -EINVAL;
    }
    return 0;
}

static void tioca_iommu_class_init(ObjectClass *klass, const void *data)
{
    IOMMUMemoryRegionClass *ic = IOMMU_MEMORY_REGION_CLASS(klass);

    ic->translate = tioca_translate;
    ic->notify_flag_changed = tioca_notify_flags;
}

static const TypeInfo tioca_iommu_info = {
    .name = TYPE_SGI_TIOCA_IOMMU,
    .parent = TYPE_IOMMU_MEMORY_REGION,
    .class_init = tioca_iommu_class_init,
};

static AddressSpace *tioca_dma_as(PCIBus *bus, void *opaque, int devfn)
{
    SGITIOCAState *s = opaque;

    return &s->dma_as;
}

static const PCIIOMMUOps tioca_iommu_ops = {
    .get_address_space = tioca_dma_as,
};

/*
 * A pin going high latches in ca_int_status and, unmasked, stores its vector,
 * in bits 63:56, at its address. The latch stays when the pin drops.
 */
static void tioca_set_irq(void *opaque, int pin, int level)
{
    SGITIOCAState *s = opaque;
    bool was = s->intx[pin];

    s->intx[pin] = level;
    if (level && !was) {
        REG(s, CA_INT_STATUS) |= CA_INT_PIN(pin);
        tioca_send_pin(s, pin);
    }
}

static int tioca_map_irq(PCIDevice *dev, int pin)
{
    return pin & 1;
}

static void tioca_reset_hold(Object *obj, ResetType type)
{
    SGITIOCAState *s = SGI_TIOCA(obj);

    memset(s->reg, 0, sizeof(s->reg));
    REG(s, CA_CONTROL1) = CA_CONTROL1_RESET;
    REG(s, CA_CONTROL2) = CA_CONTROL2_RESET;
    REG(s, CA_INT_MASK) = CA_INT_BITS;
    s->intx[0] = s->intx[1] = false;
    s->err_irq = false;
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

    if (!s->dma_mr) {
        error_setg(errp, "sgi-tioca: the dma-memory link is not set");
        return;
    }
    if (s->corelet > 2) {
        error_setg(errp, "sgi-tioca: corelet is 0 to 2");
        return;
    }
    address_space_init(&s->dma_mr_as, s->dma_mr, "sgi-tioca.dma-memory");
    memory_region_init(&s->pci_mem, OBJECT(s), "sgi-tioca.pci-mem",
                       UINT64_MAX);
    memory_region_init(&s->pci_io, OBJECT(s), "sgi-tioca.pci-io",
                       TIOCA_IO_SIZE);
    memory_region_init_io(&s->io_abort, OBJECT(s), &tioca_io_abort_ops, s,
                          "sgi-tioca.io-abort", TIOCA_IO_SIZE);
    memory_region_add_subregion_overlap(&s->pci_io, 0, &s->io_abort, -1);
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

    /* Named so a -device bus= and the catalogue's graphics slot reach it. */
    phb->bus = pci_register_root_bus(dev, s->bus_name ? s->bus_name :
                                     "tioca-pci", tioca_set_irq,
                                     tioca_map_irq, s, &s->pci_mem,
                                     &s->pci_io, 0, 2, TYPE_PCI_BUS);
    memory_region_init_iommu(&s->iommu, sizeof(s->iommu),
                             TYPE_SGI_TIOCA_IOMMU, OBJECT(s),
                             "sgi-tioca.dma", UINT64_MAX);
    address_space_init(&s->dma_as, MEMORY_REGION(&s->iommu), "sgi-tioca.dma");
    pci_setup_iommu(phb->bus, &tioca_iommu_ops, s);
}

static void tioca_unrealize(DeviceState *dev)
{
    SGITIOCAState *s = SGI_TIOCA(dev);

    address_space_destroy(&s->dma_as);
    address_space_destroy(&s->pci_mem_as);
    address_space_destroy(&s->dma_mr_as);
}

static const VMStateDescription vmstate_tioca = {
    .name = "sgi-tioca",
    .version_id = 2,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(reg, SGITIOCAState, TIOCA_REG_WORDS),
        VMSTATE_BOOL_ARRAY(intx, SGITIOCAState, 2),
        VMSTATE_BOOL_V(err_irq, SGITIOCAState, 2),
        VMSTATE_BOOL(array_logged, SGITIOCAState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property tioca_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGITIOCAState, dma_mr, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    /* The TIO corelet it sits on, which ca_status1 reads back. */
    DEFINE_PROP_UINT8("corelet", SGITIOCAState, corelet, 2),
    /* The PCI bus's name, for a machine that has several: "tioca-pci". */
    DEFINE_PROP_STRING("bus-name", SGITIOCAState, bus_name),
};

/* Two bridges' buses are both 0000:00, so a card's stream needs the name. */
static const char *tioca_root_bus_path(PCIHostState *phb, PCIBus *bus)
{
    return BUS(bus)->name;
}

static void tioca_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIHostBridgeClass *hc = PCI_HOST_BRIDGE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = tioca_realize;
    dc->unrealize = tioca_unrealize;
    dc->vmsd = &vmstate_tioca;
    dc->user_creatable = false;
    hc->root_bus_path = tioca_root_bus_path;
    rc->phases.hold = tioca_reset_hold;
    device_class_set_props(dc, tioca_properties);
}

static const TypeInfo tioca_info = {
    .name = TYPE_SGI_TIOCA,
    .parent = TYPE_PCI_HOST_BRIDGE,
    .instance_size = sizeof(SGITIOCAState),
    .class_init = tioca_class_init,
};

static void tioca_register_types(void)
{
    type_register_static(&tioca_iommu_info);
    type_register_static(&tioca_info);
}

type_init(tioca_register_types)
