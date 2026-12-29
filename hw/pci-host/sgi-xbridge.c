/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI XBridge PCI head. */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/bitops.h"
#include "qemu/timer.h"
#include "hw/1wire/crc.h"
#include "hw/1wire/ds2505.h"
#include "hw/misc/sgi-onewire-slot.h"
#include "hw/pci-host/sgi-xbridge.h"
#include "hw/pci-host/sgi-bridge.h"
#include "hw/misc/sgi-xbridge-xbow.h"
#include "hw/misc/sgi-xio-port.h"
#include "hw/misc/sgi-xio-widget.h"
#include "hw/core/hotplug.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qemu/module.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_device.h"
#include "qemu/bswap.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "trace.h"

#define TYPE_XBRIDGE_IOMMU "sgi-xbridge-iommu"

#define RAW_PCI_IRQS SGI_XBRIDGE_HEAD_RAW_PCI_IRQS
#define REG_COUNT SGI_XBRIDGE_HEAD_REG_COUNT
#define ATE_COUNT SGI_XBRIDGE_HEAD_ATE_COUNT

/*
 * The table's write range and the lower-word read view revision B adds; the
 * upper words read back at +4 in the write range itself.
 */
#define ATE_RAM         0x10000
#define ATE_RAM_END     (ATE_RAM + ATE_COUNT * 8)
#define ATE_LOW_VIEW    ATE_RAM_END
#define ATE_LOW_VIEW_END (ATE_LOW_VIEW + ATE_COUNT * 8)
#define REG(s, off) ((s)->reg[(off) / 8])

/*
 * A pin's packet: the widget-level destination pair (hw/mips/sgi/
 * xio-widget.h), with the pin's host-address field over address bits
 * 47:38 and the pin's own interrupt number.
 */
static MemTxResult xbridge_send_interrupt(SGIXBridgeHeadState *s,
                                           SGIXioIntDest dest, uint8_t number,
                                           bool set, bool source_known)
{
    SGIXioSource source = {
        .widget_known = source_known,
        .widget = REG(s, 0x20) & 15,
    };
    uint8_t bytes[8];

    if (!s->packet_sender) {
        return sgi_xio_send_interrupt(&s->endpoint[dest.widget].as,
                                       dest.address, number, set);
    }
    /* Board aggregation loses the originating PCI device, not the head. */
    stq_be_p(bytes, number | (set ? SGI_XIO_INTERRUPT_SET : 0));
    return s->packet_sender(s->packet_opaque, s,
                            ((hwaddr)dest.widget << 48) | dest.address,
                            bytes, sizeof(bytes), true, &source,
                            (SGIXioPacketAttrs) { 0 });
}

static void xbridge_packet(SGIXBridgeHeadState *s, unsigned pin, bool set)
{
    SGIXioIntDest dest = sgi_xio_int_dest(REG(s, 0x30), REG(s, 0x38));
    uint32_t host = REG(s, 0x130 + pin * 8);
    MemTxResult result;

    dest.address = deposit64(dest.address, 38, 10, host >> 8);
    if (!s->target[dest.widget]) {
        trace_sgi_xbridge_irq_packet(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                    REG(s, 0x20) & 15, pin, set, host,
                                    dest.widget, dest.address, host & 0xff,
                                    false, MEMTX_DECODE_ERROR);
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: interrupt target %x is absent\n",
                      dest.widget);
        return;
    }
    result = xbridge_send_interrupt(s, dest, host & 0xff, set, true);
    trace_sgi_xbridge_irq_packet(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                REG(s, 0x20) & 15, pin, set, host,
                                dest.widget, dest.address, host & 0xff, true,
                                result);
    if (result != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: interrupt destination refused write\n");
    }
}

static int xbridge_map_pci_irq(PCIDevice *dev, int pin)
{
    unsigned slot = PCI_SLOT(dev->devfn);

    if (slot >= 8 || pin < 0 || pin >= PCI_NUM_PINS) {
        /*
         * Unreachable with the root slot mask; keep a safe accounting sink.
         */
        return RAW_PCI_IRQS;
    }
    return slot * PCI_NUM_PINS + pin;
}

static void xbridge_pci_irq(void *opaque, int line, int level)
{
    SGIXBridgeHeadState *s = opaque;

    if (line < 0 || line >= RAW_PCI_IRQS) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: unsupported PCI interrupt source\n");
        return;
    }
    trace_sgi_xbridge_pci_irq(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                             REG(s, 0x20) & 15, line / PCI_NUM_PINS,
                             line % PCI_NUM_PINS, level);
    s->pci_levels = (s->pci_levels & ~(1U << line)) | (level ? 1U << line : 0);
    if (level && !qemu_irq_is_connected(s->pci_irq[line])) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-xbridge: PCI source %d has no board wiring\n", line);
    }
    qemu_set_irq(s->pci_irq[line], level);
}

static void xbridge_set_pin(void *opaque, int pin, int level)
{
    SGIXBridgeHeadState *s = opaque;
    uint8_t bit = 1U << pin;
    bool old = s->pins & bit;

    s->pins = (s->pins & ~bit) | (level ? bit : 0);
    REG(s, 0x100) = (REG(s, 0x100) & ~0xffU) | s->pins;
    if (old != !!level) {
        trace_sgi_xbridge_irq_pin(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                 REG(s, 0x20) & 15, pin, old, !!level,
                                 REG(s, 0x100), REG(s, 0x108), REG(s, 0x118));
    }
    if (old == !!level || !(REG(s, 0x108) & bit)) {
        return;
    }
    if (level || (REG(s, 0x118) & bit)) {
        xbridge_packet(s, pin, level);
    }
}

static uint64_t xbridge_flush_read(void *opaque, hwaddr addr, unsigned size)
{
    return 0;
}

static void xbridge_flush_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    /* Transfers are synchronous; no buffered writes remain to drain. */
}

static const MemoryRegionOps xbridge_flush_ops = {
    .read = xbridge_flush_read,
    .write = xbridge_flush_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/* A packet-mode leg: the packet names this head and the requesting slot. */
static MemTxResult xbridge_source_send(void *opaque, hwaddr address,
                                       void *buffer, unsigned size,
                                       bool write, MemTxAttrs attrs,
                                       SGIDMAPlacement placement)
{
    struct XBridgeDMA *dma = opaque;
    SGIXBridgeHeadState *s = dma->head;
    SGIXioSource source = {
        .widget_known = true,
        .device_known = true,
        .widget = REG(s, 0x20) & 15,
        .device = dma->slot,
    };
    SGIXioPacketAttrs packet_attrs = {
        .half_write_requested = placement == SGI_DMA_PLACEMENT_HALF_WRITE &&
                                write && size == 8 && !(address & 7),
        .half_read_requested =
            (placement == SGI_DMA_PLACEMENT_HALF_WRITE ||
             placement == SGI_DMA_PLACEMENT_DOUBLEWORD_WORD_RAM) &&
                               !write && size == 8 && !(address & 7),
        .word_write_requested =
            placement == SGI_DMA_PLACEMENT_DOUBLEWORD_WORD_RAM &&
            write && size == 8 && !(address & 7),
    };
    MemTxResult result;

    result = s->packet_sender(s->packet_opaque, s, address, buffer, size,
                              write, &source, packet_attrs);
    if (trace_event_get_state_backends(TRACE_SGI_XBRIDGE_DMA_PACKET)) {
        trace_sgi_xbridge_dma_packet(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                     source.widget, source.device, address,
                                     size, write, result);
    }
    return result;
}

/* Control bit 9: the system's byte order, which picks the placement tables. */
#define CONTROL_BIG_ENDIAN (1U << 9)

static bool xbridge_big_endian(SGIXBridgeHeadState *s)
{
    return REG(s, 0x20) & CONTROL_BIG_ENDIAN;
}

/* Bytes stay in address order when a swap bit equals control bit 9. */
static bool xbridge_in_order(SGIXBridgeHeadState *s, bool swap)
{
    return swap == xbridge_big_endian(s);
}

/* Undo the big-endian region's reversal for a little-endian processor. */
static uint64_t xbridge_le_view(SGIXBridgeHeadState *s, uint64_t value,
                                unsigned size)
{
    if (xbridge_big_endian(s)) {
        return value;
    }
    switch (size) {
    case 2:
        return bswap16(value);
    case 4:
        return bswap32(value);
    case 8:
        return (uint64_t)bswap32(value >> 32) << 32 | bswap32(value);
    default:
        return value;
    }
}

/* On success the entry's target is the placement the request selects. */
static IOMMUTLBEntry xbridge_dma_translate(struct XBridgeDMA *dma, hwaddr addr,
                                           IOMMUAccessFlags flag)
{
    SGIXBridgeHeadState *s = dma->head;
    IOMMUTLBEntry entry = {
        .iova = addr & ~0xfffULL,
        .addr_mask = 0xfff,
        .perm = IOMMU_NONE,
    };
    int widget = -1;
    uint64_t destination;
    bool swap;
    bool rev2 = (REG(s, 0) >> 28) == 2;
    bool direct_window = false;
    bool page_window = false;
    bool wide_64bit = false;
    bool big;
    SGIDMAPlacement placement;

    if (addr >= 0x3fff0000 && addr < 0x40000000) {
        entry.target_as = &s->flush_as;
        entry.translated_addr = addr & 0xf000;
        entry.perm = IOMMU_RW;
        goto out;
    }
    if ((addr >= 0x40000000 && addr <= 0x407fffff) ||
        (rev2 &&
         addr >= 0x60000000 && addr <= 0x607fffff)) {
        unsigned shift = (REG(s, 0x20) & (1U << 21)) ? 14 : 12;
        unsigned index = (addr & (rev2 ? 0x1fffffff : 0x3fffffff)) >> shift;
        uint64_t ate;

        entry.addr_mask = (1ULL << shift) - 1;
        entry.iova = addr & ~entry.addr_mask;
        if (index >= SGI_XBRIDGE_HEAD_ATE_MAPPED || !(s->ate[index] & 1)) {
            /* An IOMMU_NONE lookup only asks: no DMA, so no status. */
            if (flag != IOMMU_NONE) {
                REG(s, 0x100) |= 1U << 30;
                REG(s, 0x170) |= 1U << 30;
                qemu_log_mask(LOG_GUEST_ERROR,
                              "sgi-xbridge: invalid page DMA at 0x%"
                              HWADDR_PRIx " (entry %u)\n", addr, index);
            }
            goto out;
        }
        ate = s->ate[index];
        page_window = true;
        widget = (ate >> 8) & 15;
        destination = ate & 0x0000fffffffff000ULL;
        /* The rev-2 bit-29 path follows public software, not a rev-B spec. */
        swap = (ate & (1U << 5)) || (rev2 && (addr & (1U << 29)));
    } else if (addr >= 0x1000000000000000ULL) {
        widget = addr >> 60;
        destination = addr & 0x0000ffffffffffffULL;
        swap = addr & (1ULL << 55);
        wide_64bit = true;
    } else if (addr >= 0x80000000 && addr <= UINT32_MAX) {
        uint32_t direct = REG(s, 0x80);

        widget = (direct >> 20) & 15;
        destination = ((uint64_t)(direct & 0x1ffff) << 31) |
                       (addr & 0x7fffffff);
        if (!(direct & 0x1ffff) && (direct & (1U << 17))) {
            destination += 0x20000000;
        }
        swap = REG(s, 0x200 + dma->slot * 8) & (1U << 19);
        direct_window = true;
    } else {
        qemu_log_mask(addr >= 0x40000000 && addr < 0x80000000 ?
                      LOG_UNIMP : LOG_GUEST_ERROR,
                      "sgi-xbridge: unsupported DMA address 0x%"
                      HWADDR_PRIx "\n", addr);
        goto out;
    }
    if (!s->target[widget]) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: DMA target %x is absent\n", widget);
        goto out;
    }
    /* The rules below follow a big-endian system's captures only. */
    big = xbridge_big_endian(s);
    placement = sgi_dma_placement_select(
        xbridge_in_order(s, swap), s->dma_64bit & (1U << dma->slot));
    /* Select read exchange only for the reviewed address classes. */
    bool device_swap = REG(s, 0x200 + dma->slot * 8) & (1U << 19);
    bool wide64_read = wide_64bit &&
                       (s->dma_64bit & BIT(dma->slot)) && device_swap;
    bool page_alias_read = page_window && (addr & (1U << 29));

    if (big && s->packet_sender && rev2 && swap &&
        (s->wide_slot_mask & BIT(dma->slot)) &&
        ((flag != IOMMU_RO &&
          (direct_window || page_window ||
           (wide_64bit && device_swap))) ||
         (flag == IOMMU_RO &&
          (direct_window || wide64_read || page_alias_read)))) {
        placement = SGI_DMA_PLACEMENT_HALF_WRITE;
    }
    if (s->origin300_dma_placement_experiment && s->packet_sender &&
        rev2 && big && direct_window && !device_swap &&
        (s->wide_slot_mask & BIT(dma->slot)) &&
        (s->dma_64bit & BIT(dma->slot))) {
        if (flag == IOMMU_RO) {
            placement = SGI_DMA_PLACEMENT_WORD;
        } else if (flag & IOMMU_WO) {
            placement = SGI_DMA_PLACEMENT_DOUBLEWORD_WORD_RAM;
        }
    }
    if (s->origin300_dma_placement_experiment && s->packet_sender && rev2 &&
        big && (s->wide_slot_mask & BIT(dma->slot)) &&
        (s->dma_64bit & BIT(dma->slot)) && !swap &&
        (flag == IOMMU_RO || flag == IOMMU_WO) &&
        ((wide_64bit && !device_swap) ||
         (page_window && !(addr & (1U << 29))))) {
        placement = SGI_DMA_PLACEMENT_DOUBLEWORD_WORD_RAM;
    }
    entry.translated_addr = destination & ~entry.addr_mask;
    if (s->packet_sender) {
        entry.target_as = sgi_dma_placement_as(&dma->source, placement);
        entry.translated_addr |= (hwaddr)widget << 48;
    } else {
        entry.target_as = sgi_dma_placement_as(&s->endpoint[widget].placement,
                                               placement);
    }
    entry.perm = IOMMU_RW;

out:
    /* The clock read alone is a tenth of a DMA step; skip it when unused. */
    if (trace_event_get_state_backends(TRACE_SGI_XBRIDGE_DMA_TRANSLATE)) {
        trace_sgi_xbridge_dma_translate(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                        REG(s, 0x20) & 15, dma->slot, addr,
                                        widget, entry.translated_addr,
                                        entry.addr_mask, entry.perm, flag);
    }
    return entry;
}

static IOMMUTLBEntry xbridge_translate(IOMMUMemoryRegion *iommu, hwaddr addr,
                                      IOMMUAccessFlags flag, int iommu_idx)
{
    struct XBridgeDMA *dma = container_of(iommu, struct XBridgeDMA, iommu);

    return xbridge_dma_translate(dma, addr, flag);
}

static AddressSpace *xbridge_dma_as(PCIBus *bus, void *opaque, int devfn)
{
    SGIXBridgeHeadState *s = opaque;

    if (devfn < 0 || PCI_SLOT(devfn) >= G_N_ELEMENTS(s->dma)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: unsupported requester devfn %x\n", devfn);
        return &s->denied_as;
    }
    return &s->dma[PCI_SLOT(devfn)].as;
}

static const PCIIOMMUOps xbridge_iommu_ops = {
    .get_address_space = xbridge_dma_as,
};

static int xbridge_notify_flags(IOMMUMemoryRegion *iommu,
                                IOMMUNotifierFlag old_flags,
                                IOMMUNotifierFlag new_flags, Error **errp)
{
    if (new_flags != IOMMU_NOTIFIER_NONE) {
        error_setg(errp, "XBridge does not support cached DMA mappings");
        return -EINVAL;
    }
    return 0;
}

static void xbridge_iommu_class_init(ObjectClass *oc, const void *data)
{
    IOMMUMemoryRegionClass *imrc = IOMMU_MEMORY_REGION_CLASS(oc);

    imrc->translate = xbridge_translate;
    imrc->notify_flag_changed = xbridge_notify_flags;
}

/* The chip's own error: the destination pair and the host-error field. */
static void xbridge_error_packet(SGIXBridgeHeadState *s)
{
    SGIXioIntDest dest = sgi_xio_int_dest(REG(s, 0x30), REG(s, 0x38));
    MemTxResult result;

    if (!s->target[dest.widget]) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: error interrupt target %x is absent\n",
                      dest.widget);
        return;
    }
    result = xbridge_send_interrupt(s, dest, REG(s, 0x128) & 0xff,
                                     true, true);
    if (result != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: error destination refused write\n");
    }
}

/* Deferred register ranges contain valid addresses. */
static bool xbridge_deferred(hwaddr addr)
{
    return (addr >= 0x300 && addr < 0x600) ||
           (addr >= 0x30000 && addr < 0x30008) ||
           addr >= 0xc00000;
}

/*
 * The register file's defined slots below 0x300: the Bridge's map with the
 * XBridge's additions. A slot outside them is an undefined address, which the
 * firmware's sanity diagnostic provokes on purpose.
 */
static bool xbridge_register_defined(unsigned off)
{
    switch (off) {
    case 0x00 ... 0x70:
    case 0x80:
    case 0x90:
    case 0xa0:
    case 0xb0:
    case 0xc0 ... 0xd8:
    case 0x100 ... 0x1f8:
    case 0x200 ... 0x298:
        return true;
    default:
        return false;
    }
}

/*
 * Bridge-half board identity at offset 0xb0. A populated head answers as a
 * firmware-compatibility choice; an unpopulated head stays inert. The
 * selected rev-A XBridge contract calls this offset unused, so a modeled
 * response does not establish a physical IP45 connection.
 */
#define XBRIDGE_NIC             0x0b0
#define XBRIDGE_NIC_LEVEL       (1u << 0)
#define XBRIDGE_NIC_DONE        (1u << 1)
#define XBRIDGE_NIC_SAMPLE_SHIFT 2
#define XBRIDGE_NIC_SAMPLE_MASK (0xffu << XBRIDGE_NIC_SAMPLE_SHIFT)
#define XBRIDGE_NIC_PULSE_SHIFT 10
#define XBRIDGE_NIC_PULSE_MASK  (0x3ffu << XBRIDGE_NIC_PULSE_SHIFT)

#define XBRIDGE_NIC_ROM_FAMILY   0x0b
#define XBRIDGE_NIC_PAGE_SIZE    32
#define XBRIDGE_NIC_PAGES        2
#define XBRIDGE_NIC_ROM_SIZE     (XBRIDGE_NIC_PAGE_SIZE * XBRIDGE_NIC_PAGES)
#define XBRIDGE_NIC_SERIAL_MASK  MAKE_64BIT_MASK(0, 48)

/*
 * SGI_XBRIDGE_NIC_PLACEHOLDER_PART/_SERIAL (sgi-xbridge.h): the identity
 * bytes a real IP45 IO-8 board presents have not been observed on any board.
 * Family 0x0b matches the one board-identity NIC family confirmed for this
 * chip family (the Bridge's own part, OpenBSD's family-0x0b read); carrying
 * it to the IO-8 is inferred, not observed, for this specific board.
 */

static const char xbridge_onewire_image[XBRIDGE_NIC_ROM_SIZE] = {
    [0]  = 0x01, ' ', ' ', ' ', ' ', ';',
    [6]  = 'P', 'a', 'r', 't', ':',
    [11] = ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ',
    [23] = ';', ' ', ' ', ' ', ' ', ' ', ' ',
    [32] = ' ', ' ', ' ', ' ', ' ', ' ',
};

static void xbridge_onewire_build_rom(uint8_t rom[XBRIDGE_NIC_ROM_SIZE],
                                      const char *board_part)
{
    unsigned int page;

    memcpy(rom, xbridge_onewire_image, XBRIDGE_NIC_ROM_SIZE);
    memcpy(&rom[11], board_part, 12);

    for (page = 0; page < XBRIDGE_NIC_PAGES; page++) {
        uint8_t *at = &rom[page * XBRIDGE_NIC_PAGE_SIZE];
        uint16_t crc = ~onewire_crc16(0, at, XBRIDGE_NIC_PAGE_SIZE - 2);

        at[XBRIDGE_NIC_PAGE_SIZE - 2] = crc & 0xff;
        at[XBRIDGE_NIC_PAGE_SIZE - 1] = crc >> 8;
    }
}

/* One bit slot; the guest polls the write's own readback for completion. */
static void xbridge_onewire_slot(SGIXBridgeHeadState *s, uint32_t val)
{
    uint32_t *held = &REG(s, XBRIDGE_NIC);
    uint32_t pulse = (val & XBRIDGE_NIC_PULSE_MASK) >> XBRIDGE_NIC_PULSE_SHIFT;
    uint32_t sample = (val & XBRIDGE_NIC_SAMPLE_MASK) >> XBRIDGE_NIC_SAMPLE_SHIFT;
    bool level = sgi_onewire_slot(s->onewire_bus, pulse, sample);

    *held &= ~XBRIDGE_NIC_LEVEL;
    *held |= XBRIDGE_NIC_DONE | (level ? XBRIDGE_NIC_LEVEL : 0);
}

static void xbridge_invalid(SGIXBridgeHeadState *s, hwaddr addr)
{
    bool first = !(REG(s, 0x100) & (1U << 24));

    REG(s, 0x100) |= 1U << 24;
    REG(s, 0x170) |= 1U << 24;
    if (first) {
        /* The widget-relative address; through the chip at most 44 bits. */
        REG(s, 0x10) = addr >> 32;
        REG(s, 0x18) = addr;
        if (REG(s, 0x108) & (1U << 24)) {
            xbridge_error_packet(s);
        }
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: invalid access at 0x%" HWADDR_PRIx "\n", addr);
}

static uint32_t xbridge_config_address(SGIXBridgeHeadState *s,
                                       hwaddr addr, unsigned size)
{
    uint32_t devfn;
    unsigned reg = addr & 0xff;
    unsigned bus = 0;

    if (addr < 0x28000) {
        devfn = PCI_DEVFN((addr - 0x20000) >> 12, (addr >> 8) & 7);
    } else {
        bus = (REG(s, 0xc8) >> 16) & 0xff;
        devfn = (REG(s, 0xc8) >> 8) & 0xf8;
        devfn |= (addr >> 8) & 7;
    }
    if (xbridge_big_endian(s)) {
        reg ^= 4 - size;
    }
    return (bus << 16) | (devfn << 8) | reg;
}

static void xbridge_reverse(uint8_t *bytes, unsigned size)
{
    unsigned i;

    for (i = 0; i < size / 2; i++) {
        uint8_t v = bytes[i];

        bytes[i] = bytes[size - 1 - i];
        bytes[size - 1 - i] = v;
    }
}

/*
 * The widget's space above its 16 MB face: two 1 GB aliases of PCI memory,
 * for 32-bit and 64-bit targets, and the 4 GB of PCI I/O space, the offset
 * within a range being the PCI address. Everything else is an undefined
 * address.
 */
#define WIDGET_SPACE (1ULL << 44)
#define FACE_SIZE 0x1000000
#define MEM_ALIAS_SIZE (1ULL << 30)
#define CONTROL_MEM_SWAP (1U << 22)
#define CONTROL_IO_SWAP (1U << 23)

static const struct {
    const char *name;
    hwaddr base;
    uint64_t size;
    bool io;
    unsigned width;
    uint32_t swap;
} xbridge_ranges[SGI_XBRIDGE_HEAD_RANGES] = {
    { "xbridge.pci-mem32", 0x40000000, MEM_ALIAS_SIZE, false, 4,
      CONTROL_MEM_SWAP },
    { "xbridge.pci-mem64", 0x80000000, MEM_ALIAS_SIZE, false, 8,
      CONTROL_MEM_SWAP },
    { "xbridge.pci-io-space", 0x100000000ULL, 1ULL << 32, true, 4,
      CONTROL_IO_SWAP },
};

/*
 * Placement follows the control register's swap bit for the space, not a
 * device window's. With the bit clear a narrow access lands mirrored within
 * the target's width, as a window places it without its swap bit. For a
 * mapped BAR, the 64-bit alias uses the slot's reset width as an approximation
 * of the target's PCI data-phase width; QEMU cannot observe ACK64# per phase.
 */
typedef struct XBridgePIOTarget {
    SGIXBridgeHeadState *head;
    hwaddr addr;
    unsigned size;
    unsigned matches;
    unsigned slot;
} XBridgePIOTarget;

static void xbridge_pio_match_bar(PCIBus *bus, PCIDevice *dev, void *opaque)
{
    XBridgePIOTarget *target = opaque;

    for (unsigned i = 0; i < PCI_NUM_REGIONS; i++) {
        PCIIORegion *bar = &dev->io_regions[i];
        hwaddr offset;

        if (!bar->size || bar->addr == PCI_BAR_UNMAPPED ||
            bar->address_space != &target->head->pci_mem ||
            bar->type & PCI_BASE_ADDRESS_SPACE_IO ||
            target->addr < bar->addr) {
            continue;
        }
        offset = target->addr - bar->addr;
        if (offset < bar->size && target->size <= bar->size - offset) {
            target->matches++;
            target->slot = PCI_SLOT(dev->devfn);
        }
    }
}

static void xbridge_pio_match_bus(PCIBus *bus, void *opaque)
{
    pci_for_each_device_under_bus(bus, xbridge_pio_match_bar, opaque);
}

static unsigned xbridge_range_width(struct XBridgeRange *range, hwaddr addr,
                                    unsigned size, bool write)
{
    XBridgePIOTarget target = {
        .head = range->head,
        .addr = addr,
        .size = size,
    };

    if (range->width != 8) {
        return range->width;
    }
    pci_for_each_bus(PCI_HOST_BRIDGE(range->head)->bus,
                     xbridge_pio_match_bus, &target);
    /* Keep the alias width when no single mapped memory BAR owns the access. */
    if (target.matches != 1) {
        return range->width;
    }
    if (!(range->head->dma_64bit & BIT(target.slot))) {
        return 4;
    }
    if (size == 4 && !(addr & 3) &&
        range->head->origin300_mem64_pio_width &&
        range->head->packet_sender &&
        (REG(range->head, 0) >> 28) == 2 &&
        (range->head->wide_slot_mask & BIT(target.slot)) &&
        !(REG(range->head, 0x200 + target.slot * 8) & BIT(22))) {
        return 4;
    }
    return 8;
}

static MemTxResult xbridge_range_rw(struct XBridgeRange *range, hwaddr addr,
                                    uint8_t *bytes, unsigned size, bool write)
{
    bool swap = xbridge_in_order(range->head,
                                 REG(range->head, 0x20) & range->swap);
    unsigned width = xbridge_range_width(range, addr, size, write);
    MemTxResult result;

    if (size > width) {
        result = xbridge_range_rw(range, addr, bytes, width, write);
        return result | xbridge_range_rw(range, addr + width,
                                         bytes + width, size - width, write);
    }
    if (!swap) {
        addr ^= width - size;
        if (write) {
            xbridge_reverse(bytes, size);
        }
    }
    result = address_space_rw(range->as, addr, MEMTXATTRS_UNSPECIFIED,
                              bytes, size, write);
    if (!swap && !write) {
        xbridge_reverse(bytes, size);
    }
    return result;
}

static uint64_t xbridge_range_read(void *opaque, hwaddr addr, unsigned size)
{
    uint8_t bytes[8] = { 0 };

    xbridge_range_rw(opaque, addr, bytes, size, false);
    return ldn_be_p(bytes, size);
}

static void xbridge_range_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    uint8_t bytes[8];

    stn_be_p(bytes, size, value);
    xbridge_range_rw(opaque, addr, bytes, size, true);
}

static const MemoryRegionOps xbridge_range_ops = {
    .read = xbridge_range_read,
    .write = xbridge_range_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/* Nothing decodes here: the undefined-address rule, address recorded. */
static uint64_t xbridge_undefined_read(void *opaque, hwaddr addr,
                                       unsigned size)
{
    xbridge_invalid(opaque, addr);
    return 0;
}

static void xbridge_undefined_write(void *opaque, hwaddr addr,
                                    uint64_t value, unsigned size)
{
    xbridge_invalid(opaque, addr);
}

static const MemoryRegionOps xbridge_undefined_ops = {
    .read = xbridge_undefined_read,
    .write = xbridge_undefined_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

static MemTxResult xbridge_pio(SGIXBridgeHeadState *s, hwaddr addr,
                               uint8_t *bytes, unsigned size, bool write)
{
    unsigned slot;
    hwaddr offset, base;
    uint32_t dev;
    unsigned width;
    AddressSpace *as;
    MemTxResult result;
    bool swizzle, stream;

    if (addr < 0x600000) {
        slot = (addr - 0x200000) >> 21;
        offset = addr & 0x1fffff;
    } else {
        slot = 2 + ((addr - 0x600000) >> 20);
        offset = addr & 0xfffff;
    }
    dev = REG(s, 0x200 + slot * 8);
    width = dev & (1U << 22) ? 8 : 4;
    /*
     * A doubleword to a 32-bit device is two word cycles, lower address
     * first, carrying the more significant half (Bridge Tables 68 and 76).
     * @bytes holds the access least significant byte first, so that half
     * is its upper four bytes.
     */
    if (size > width) {
        result = xbridge_pio(s, addr, bytes + 4, 4, write);
        return result | xbridge_pio(s, addr + 4, bytes, 4, write);
    }
    base = dev & (dev & (1U << 12) ? 0x3ff : 0xfff);
    if (slot < 2) {
        base &= ~1ULL;
    }
    base <<= 20;
    as = dev & (1U << 12) ? &s->pci_mem_as : &s->pci_io_as;
    /* Bit 13, against control bit 9, picks address placement or bytes. */
    stream = xbridge_in_order(s, dev & (1U << 13));
    swizzle = !stream;
    if (swizzle) {
        offset ^= width - size;
    }
    if (stream && write) {
        xbridge_reverse(bytes, size);
    }
    result = address_space_rw(as, base + offset, MEMTXATTRS_UNSPECIFIED,
                              bytes, size, write);
    if (stream && !write) {
        xbridge_reverse(bytes, size);
    }
    return result;
}

static uint64_t xbridge_config_read(SGIXBridgeHeadState *s, hwaddr addr,
                                    unsigned size)
{
    uint32_t cfg = xbridge_config_address(s, addr, size);
    PCIBus *bus = PCI_HOST_BRIDGE(s)->bus;

    if (!pci_find_device(bus, cfg >> 16, (cfg >> 8) & 0xff)) {
        REG(s, 0x170) |= 1U << 11;
    }
    return pci_data_read(bus, cfg, size);
}

/* With control bit 9 clear a register also answers at its slot's offset. */
static bool xbridge_reg_at_slot(SGIXBridgeHeadState *s, hwaddr addr,
                                unsigned size)
{
    return size == 4 && !(addr & 7) && addr < 0x300 &&
           !xbridge_big_endian(s);
}

static void xbridge_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size);

static uint64_t xbridge_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIXBridgeHeadState *s = opaque;
    uint8_t bytes[8] = { 0 };

    if (xbridge_reg_at_slot(s, addr, size)) {
        return xbridge_le_view(s, xbridge_read(s, addr + 4, size), size);
    }
    if (addr >= 0x20000 && addr < 0x29000) {
        if (size <= 4) {
            return xbridge_le_view(s, xbridge_config_read(s, addr, size),
                                   size);
        }
        /*
         * A doubleword is two configuration words, the lower address in the
         * upper half: what the Origin 300's io8bt reads a header as and
         * compares with the two word reads.
         */
        return xbridge_le_view(s, xbridge_config_read(s, addr, 4) << 32 |
                                  xbridge_config_read(s, addr + 4, 4), size);
    }
    if (addr >= 0x200000 && addr < 0xc00000) {
        xbridge_pio(s, addr, bytes, size, false);
        return ldn_le_p(bytes, size);
    }
    if (size == 4 && (addr & 7) == 4) {
        if (addr >= ATE_RAM && addr < ATE_RAM_END) {
            return s->ate[(addr - ATE_RAM) / 8] >> 32;
        }
        if (addr >= ATE_LOW_VIEW && addr < ATE_LOW_VIEW_END) {
            return (uint32_t)s->ate[(addr - ATE_LOW_VIEW) / 8];
        }
        if (addr < 0x300 && xbridge_register_defined(addr & ~7)) {
            return REG(s, addr);
        }
    }
    if (xbridge_deferred(addr)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-xbridge: read of deferred register 0x%"
                      HWADDR_PRIx "\n", addr);
        return 0;
    }
    xbridge_invalid(s, addr);
    return 0;
}

static void xbridge_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size)
{
    SGIXBridgeHeadState *s = opaque;
    unsigned off = addr & ~7;
    uint32_t mask;
    uint8_t bytes[8];

    if (xbridge_reg_at_slot(s, addr, size)) {
        xbridge_write(s, addr + 4, xbridge_le_view(s, value, size), size);
        return;
    }
    if (addr >= 0x20000 && addr < 0x29000) {
        value = xbridge_le_view(s, value, size);
        if (size <= 4) {
            pci_data_write(PCI_HOST_BRIDGE(s)->bus,
                           xbridge_config_address(s, addr, size), value,
                           size);
            return;
        }
        /* The read's split, inferred for a write; no guest issues one. */
        pci_data_write(PCI_HOST_BRIDGE(s)->bus,
                       xbridge_config_address(s, addr, 4), value >> 32, 4);
        pci_data_write(PCI_HOST_BRIDGE(s)->bus,
                       xbridge_config_address(s, addr + 4, 4),
                       (uint32_t)value, 4);
        return;
    }
    if (addr >= 0x200000 && addr < 0xc00000) {
        stn_le_p(bytes, size, value);
        xbridge_pio(s, addr, bytes, size, true);
        return;
    }
    if (size == 8 && !(addr & 7) &&
        addr >= ATE_RAM && addr < ATE_RAM_END) {
        s->ate[(addr - ATE_RAM) / 8] = value & 0x0000ffffffffffffULL;
        return;
    }
    if (xbridge_deferred(addr)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-xbridge: write to deferred register 0x%"
                      HWADDR_PRIx "\n", addr);
        return;
    }
    if (size != 4 || (addr & 7) != 4 || addr >= 0x300 ||
        !xbridge_register_defined(off)) {
        xbridge_invalid(s, addr);
        return;
    }
    if (off >= 0x180 && off <= 0x1f8) {
        unsigned pin = ((off - 0x180) / 8) & 7;

        if (!(REG(s, 0x108) & (1U << pin))) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-xbridge: masked force semantics unresolved\n");
        } else if (off < 0x1c0 || (s->pins & (1U << pin))) {
            xbridge_packet(s, pin, true);
        }
        return;
    }
    switch (off) {
    case 0x20:
        mask = 0x0fe1f20f;
        value = (value & mask) | ((uint32_t)s->speed << 4);
        break;
    case 0x30:
        value &= 0xfffff;
        break;
    case 0x38:
        break;
    case 0x40:
        /*
         * Error command word: read-only; a write posts and changes nothing.
         */
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-xbridge: write of 0x%" PRIx64 " to the read-only "
                      "error command word register\n", value);
        return;
    case 0x48:
        /* Link configuration; writable storage, inert in XBridge mode. */
        value &= 0x03ffffff;
        break;
    case 0x100:
        return;
    case 0x70:
        value &= 0x00ffffff;
        break;
    case XBRIDGE_NIC:
        if (s->onewire_bus) {
            xbridge_onewire_slot(s, (uint32_t)value);
            return;
        }
        /* No board behind this head: same unimplemented drop as before. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-xbridge: unimplemented write at 0x%x\n", off);
        return;
    case 0xa0:
        value &= 0x3ff7f;
        break;
    case 0xc0:
        value &= 0x1f03ff;
        break;
    case 0x120:
        value &= 0xffffff;
        break;
    case 0x280:
    case 0x288:
        break;
    case 0x128:
    case 0x118:
        value &= 0xff;
        break;
    case 0x28:
        value &= 0xfffff;
        break;
    case 0x80:
        value &= 0xf3ffff;
        break;
    case 0xc8:
        value &= 0x00fff800;
        break;
    case 0x110:
        if (value & (1U << 1)) {
            REG(s, 0x100) &= ~(1U << 30);
            REG(s, 0x170) &= ~(1U << 30);
        }
        if (value & (1U << 3)) {
            REG(s, 0x100) &= ~(1U << 24);
            REG(s, 0x170) &= ~(1U << 24);
        }
        if (value & (1U << 6)) {
            REG(s, 0x170) = 0;
        }
        return;
    case 0x108: {
        uint8_t newly_enabled;

        /* Rev A reserves bits 8 and 16; Rev B readback is an approximation. */
        mask = 0x7ffefeff;
        if ((REG(s, 0) >> 28) == 2) {
            mask |= (1U << 8) | (1U << 16);
        }
        value &= mask;
        /* Rev 2 approximates an enable edge on a live pin as an assertion. */
        newly_enabled = (REG(s, 0) >> 28) == 2 ?
            (value & ~REG(s, 0x108) & s->pins) : 0;
        REG(s, 0x108) = value;
        for (unsigned pin = 0; pin < 8; pin++) {
            if (newly_enabled & (1U << pin)) {
                xbridge_packet(s, pin, true);
            }
        }
        return;
    }
    default:
        if (off >= 0x130 && off <= 0x168) {
            value &= 0x3ffff;
            break;
        }
        if (off >= 0x200 && off <= 0x238) {
            value &= 0x1eefffff;
            break;
        }
        qemu_log_mask(LOG_UNIMP,
                      "sgi-xbridge: unimplemented write at 0x%x\n", off);
        return;
    }
    REG(s, off) = value;
}

static const MemoryRegionOps xbridge_ops = {
    .read = xbridge_read,
    .write = xbridge_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/*
 * The end of reset is when a card samples REQ64#; the slot width is settled
 * here and cached in place of the per-transaction handshake, as on the
 * Bridge.
 */
static void xbridge_reset_exit(Object *obj, ResetType type)
{
    SGIXBridgeHeadState *s = SGI_XBRIDGE_HEAD(obj);

    s->dma_64bit = sgi_dma_placement_reset_widths(PCI_HOST_BRIDGE(s)->bus,
                                                  s->req64_slots);
}

static void xbridge_reset_hold(Object *obj, ResetType type)
{
    SGIXBridgeHeadState *s = SGI_XBRIDGE_HEAD(obj);
    unsigned i;

    s->pins = 0;
    s->pci_levels = 0;
    for (i = 0; i < RAW_PCI_IRQS; i++) {
        qemu_set_irq(s->pci_irq[i], 0);
    }
    memset(s->reg, 0, sizeof(s->reg));
    memset(s->ate, 0, sizeof(s->ate));
    REG(s, 0) = 0x2d002049;
    REG(s, 8) = 0x20;
    REG(s, 0x20) = 0x0f00320f | ((uint32_t)s->speed << 4);
    REG(s, 0x28) = 0xfffff;
    REG(s, 0x48) = 0x03ff1810;
    REG(s, 0x80) = 0x20000;
    REG(s, 0xa0) = 0x20008;
    REG(s, 0xc0) = 0x10000;
    /*
     * Window bases the specification leaves unset: firmware-sourced, the
     * stock PROM's sanity diagnostic asserts all eight, the Bridge's layout
     * of two 2 MB windows then six of 1 MB.
     */
    for (i = 0; i < 8; i++) {
        REG(s, 0x200 + i * 8) = 0x18001000 | (i < 2 ? 2 * i : i + 2);
    }
}

static void xbridge_realize(DeviceState *dev, Error **errp)
{
    SGIXBridgeHeadState *s = SGI_XBRIDGE_HEAD(dev);
    /* Two heads in one chip cannot both be "head.0". */
    g_autofree char *bus_name = s->bus_name ? g_strdup(s->bus_name) :
        g_strdup_printf("%s.0", dev->id ? dev->id :
                        object_get_canonical_path_component(OBJECT(s)));
    unsigned i;

    if (s->speed > 3) {
        error_setg(errp, "XBridge PCI speed encoding must be at most 3");
        return;
    }
    if (s->board_part) {
        const char *board_part_error =
            sgi_bridge_board_part_error(s->board_part);
        uint8_t rom[XBRIDGE_NIC_ROM_SIZE];
        DeviceState *part;

        if (board_part_error) {
            error_setg(errp, "the XBridge head %s", board_part_error);
            return;
        }
        if (s->onewire_serial & ~XBRIDGE_NIC_SERIAL_MASK) {
            error_setg(errp, "the XBridge head one-wire serial 0x%" PRIx64
                       " does not fit in 48 bits", s->onewire_serial);
            return;
        }
        /*
         * Composed once, like sgi-bridge.c's own part: an EPROM keeps its
         * contents across a reset, and the bytes become the part's own
         * migrated state once realized.
         */
        s->onewire_bus = onewire_create_bus(dev, "onewire");
        xbridge_onewire_build_rom(rom, s->board_part);
        part = qdev_new(TYPE_ONEWIRE_DS2505);
        object_property_add_child(OBJECT(s), "onewire-part", OBJECT(part));
        qdev_prop_set_uint8(part, "family", XBRIDGE_NIC_ROM_FAMILY);
        qdev_prop_set_uint64(part, "serial", s->onewire_serial);
        ds2505_set_image(part, rom, sizeof(rom));
        if (!qdev_realize_and_unref(part, BUS(s->onewire_bus), errp)) {
            return;
        }
    }
    for (i = 0; i < 16; i++) {
        struct XBridgeTarget *endpoint = &s->endpoint[i];
        g_autofree char *name = g_strdup_printf("xbridge.target-%x", i);

        if (!s->target[i]) {
            continue;
        }
        address_space_init(&endpoint->as, s->target[i], name);
        /* Packet mode places through each slot's sender instead. */
        sgi_dma_placement_init(&endpoint->placement, OBJECT(s), name,
                               &endpoint->as, s->packet_sender ? 0 :
                               sgi_dma_placement_needed(s->req64_slots));
    }
    memory_region_init(&s->denied, OBJECT(s), "xbridge.denied", UINT64_MAX);
    address_space_init(&s->denied_as, &s->denied, "xbridge.denied");
    memory_region_init_io(&s->flush, OBJECT(s), &xbridge_flush_ops, s,
                          "xbridge.flush", 0x10000);
    s->flush.disable_reentrancy_guard = true;
    address_space_init(&s->flush_as, &s->flush, "xbridge.flush");
    for (i = 0; i < 8; i++) {
        g_autofree char *name = g_strdup_printf("xbridge.dma-%u", i);

        s->dma[i].head = s;
        s->dma[i].slot = i;
        if (s->packet_sender) {
            g_autofree char *source_name = g_strdup_printf(
                "xbridge.source-%u", i);
            unsigned needed = BIT(SGI_DMA_PLACEMENT_IDENTITY) |
                sgi_dma_placement_needed(s->req64_slots & BIT(i));

            if (s->wide_slot_mask & BIT(i)) {
                needed |= BIT(SGI_DMA_PLACEMENT_HALF_WRITE);
                if (s->origin300_dma_placement_experiment) {
                    needed |= BIT(SGI_DMA_PLACEMENT_DOUBLEWORD_WORD_RAM);
                }
            }
            sgi_dma_placement_init_send(&s->dma[i].source, OBJECT(s),
                                        source_name,
                                        SGI_XIO_WIDGETS * SGI_XIO_PACKET_SIZE,
                                        needed, xbridge_source_send,
                                        &s->dma[i]);
        }
        memory_region_init_iommu(&s->dma[i].iommu, sizeof(s->dma[i].iommu),
                                 TYPE_XBRIDGE_IOMMU, OBJECT(s), name,
                                 UINT64_MAX);
        address_space_init(&s->dma[i].as, MEMORY_REGION(&s->dma[i].iommu),
                           name);
    }
    qdev_init_gpio_in(dev, xbridge_set_pin, SGI_XBRIDGE_HEAD_PINS);
    qdev_init_gpio_out_named(dev, s->pci_irq, "pci-intx", RAW_PCI_IRQS);
    memory_region_init(&s->pci_mem, OBJECT(s), "xbridge.pci-mem", UINT64_MAX);
    memory_region_init(&s->pci_io, OBJECT(s), "xbridge.pci-io", UINT64_MAX);
    address_space_init(&s->pci_mem_as, &s->pci_mem, "xbridge.pci-mem");
    address_space_init(&s->pci_io_as, &s->pci_io, "xbridge.pci-io");
    PCI_HOST_BRIDGE(s)->bus = pci_register_root_bus(dev, bus_name,
        xbridge_pci_irq, xbridge_map_pci_irq, s, &s->pci_mem, &s->pci_io,
        0, RAW_PCI_IRQS + 1, TYPE_PCI_BUS);
    qbus_set_hotplug_handler(BUS(PCI_HOST_BRIDGE(s)->bus), OBJECT(s));
    pci_setup_iommu(PCI_HOST_BRIDGE(s)->bus, &xbridge_iommu_ops, s);
    pci_bus_set_slot_reserved_mask(PCI_HOST_BRIDGE(s)->bus, ~0xffU);

    /* The widget's space: the face, the PCI ranges, undefined elsewhere. */
    memory_region_init(&s->widget, OBJECT(s), TYPE_SGI_XBRIDGE_HEAD,
                       WIDGET_SPACE);
    memory_region_init_io(&s->face, OBJECT(s), &xbridge_ops, s,
                          "xbridge.face", FACE_SIZE);
    memory_region_add_subregion(&s->widget, 0, &s->face);
    for (i = 0; i < SGI_XBRIDGE_HEAD_RANGES; i++) {
        struct XBridgeRange *range = &s->range[i];

        range->head = s;
        range->as = xbridge_ranges[i].io ? &s->pci_io_as : &s->pci_mem_as;
        range->width = xbridge_ranges[i].width;
        range->swap = xbridge_ranges[i].swap;
        memory_region_init_io(&range->mr, OBJECT(s), &xbridge_range_ops,
                              range, xbridge_ranges[i].name,
                              xbridge_ranges[i].size);
        memory_region_add_subregion(&s->widget, xbridge_ranges[i].base,
                                    &range->mr);
    }
    memory_region_init_io(&s->undefined, OBJECT(s), &xbridge_undefined_ops,
                          s, "xbridge.undefined", WIDGET_SPACE);
    memory_region_add_subregion_overlap(&s->widget, 0, &s->undefined, -1);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->widget);

    /* Flatviews pin this head, not its chip: hold the chip till we finalize. */
    s->container = object_ref(OBJECT(s)->parent);
}

static void xbridge_unrealize(DeviceState *dev)
{
    SGIXBridgeHeadState *s = SGI_XBRIDGE_HEAD(dev);

    unsigned i;

    /* The registration put this head on the PCI core's host-bridge list. */
    pci_unregister_root_bus(PCI_HOST_BRIDGE(s)->bus);

    for (i = 0; i < 16; i++) {
        if (s->target[i]) {
            sgi_dma_placement_destroy(&s->endpoint[i].placement);
            address_space_destroy(&s->endpoint[i].as);
        }
    }
    for (i = 0; i < 8; i++) {
        address_space_destroy(&s->dma[i].as);
        if (s->packet_sender) {
            sgi_dma_placement_destroy(&s->dma[i].source);
        }
    }
    address_space_destroy(&s->denied_as);
    address_space_destroy(&s->flush_as);
    address_space_destroy(&s->pci_mem_as);
    address_space_destroy(&s->pci_io_as);
}

static void xbridge_release_chip(struct rcu_head *rcu)
{
    object_unref(container_of(rcu, SGIXBridgeHeadState,
                              release_rcu)->container);
}

static void xbridge_finalize(Object *obj)
{
    SGIXBridgeHeadState *s = SGI_XBRIDGE_HEAD(obj);

    /* The head lives in the chip: free it only after its finalizers return. */
    if (s->container) {
        call_rcu1(&s->release_rcu, xbridge_release_chip);
    }
}

static int xbridge_post_load(void *opaque, int version_id)
{
    SGIXBridgeHeadState *s = opaque;
    unsigned i;

    for (i = 0; i < RAW_PCI_IRQS; i++) {
        qemu_set_irq(s->pci_irq[i], (s->pci_levels >> i) & 1);
    }
    return 0;
}

static const VMStateDescription vmstate_xbridge = {
    .name = TYPE_SGI_XBRIDGE_HEAD,
    .version_id = 2,
    .post_load = xbridge_post_load,
    .minimum_version_id = 2,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(pci_levels, SGIXBridgeHeadState),
        VMSTATE_UINT8(pins, SGIXBridgeHeadState),
        VMSTATE_UINT32_ARRAY(reg, SGIXBridgeHeadState, REG_COUNT),
        VMSTATE_UINT64_ARRAY(ate, SGIXBridgeHeadState, ATE_COUNT),
        VMSTATE_END_OF_LIST()
    }
};

static bool xbridge_is_hotpluggable_bus(const HotplugHandler *handler, BusState *bus)
{
    return false;
}

static const Property xbridge_properties[] = {
    DEFINE_PROP_UINT8("pci-speed", SGIXBridgeHeadState, speed, 0),
    DEFINE_PROP_STRING("board-part", SGIXBridgeHeadState, board_part),
    DEFINE_PROP_STRING("bus-name", SGIXBridgeHeadState, bus_name),
    /* As on the Bridge: slots whose REQ64# the board drives at reset. */
    DEFINE_PROP_UINT8("req64-slots", SGIXBridgeHeadState, req64_slots, 0),
    DEFINE_PROP_UINT8("wide-slot-mask", SGIXBridgeHeadState, wide_slot_mask, 0),
    DEFINE_PROP_UINT64("onewire-serial", SGIXBridgeHeadState, onewire_serial,
                       SGI_XBRIDGE_NIC_PLACEHOLDER_SERIAL),
};

static void xbridge_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    HotplugHandlerClass *hc = HOTPLUG_HANDLER_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI XBridge PCI head";
    dc->user_creatable = true;
    dc->realize = xbridge_realize;
    dc->unrealize = xbridge_unrealize;
    dc->vmsd = &vmstate_xbridge;
    hc->is_hotpluggable_bus = xbridge_is_hotpluggable_bus;
    rc->phases.hold = xbridge_reset_hold;
    rc->phases.exit = xbridge_reset_exit;
    device_class_set_props(dc, xbridge_properties);
}

static void xbridge_init(Object *obj)
{
    SGIXBridgeHeadState *s = SGI_XBRIDGE_HEAD(obj);
    unsigned i;

    for (i = 0; i < 16; i++) {
        g_autofree char *name = g_strdup_printf("target-%x", i);

        object_property_add_link(obj, name, TYPE_MEMORY_REGION,
                                 (Object **)&s->target[i],
                                 qdev_prop_allow_set_link_before_realize, 0);
    }
}

static const TypeInfo xbridge_type = {
    .name = TYPE_SGI_XBRIDGE_HEAD,
    .parent = TYPE_PCI_HOST_BRIDGE,
    .instance_size = sizeof(SGIXBridgeHeadState),
    .class_init = xbridge_class_init,
    .instance_init = xbridge_init,
    .instance_finalize = xbridge_finalize,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_HOTPLUG_HANDLER },
        { },
    },
};

/* XBridge crossbar mode and strap-selected independent Super Bridge heads. */

#define CHIP_WIDGET_SHIFT 44
#define CHIP_WIDGET_SPACE (1ULL << CHIP_WIDGET_SHIFT)
#define CHIP_HEAD_E 0xe
#define CHIP_HEAD_F 0xf
#define CHIP_LINK_FIRST 8
#define CHIP_LINK_LAST 0xd

/* The widgets a machine gets a view of, in SysBus MMIO region order. */
static const unsigned chip_view_widget[] = { 0, CHIP_HEAD_E, CHIP_HEAD_F };

typedef struct SGIXBridgePort {
    MemoryRegion face;
    MemoryRegion packets;
    MemoryRegion cpu_alias;
    MemoryRegion packet_alias;
    MemoryRegion view;
    MemoryRegion routes;
    MemoryRegion route_none;
    MemoryRegion route_widget[SGI_XIO_WIDGETS];
    bool present;
    SGIXioPeer peer;
} SGIXBridgePort;

typedef struct SGIXBridgePacketFrame {
    const SGIXioSource *source;
    struct SGIXBridgePacketFrame *previous;
} SGIXBridgePacketFrame;

struct SGIXBridgeState {
    SysBusDevice parent_obj;
    SGIXBridgeXbowState xbow;
    SGIXBridgeHeadState head[2];
    MemoryRegion xio;
    MemoryRegion unmapped;
    MemoryRegion view[ARRAY_SIZE(chip_view_widget)];
    SGIXBridgePort external[SGI_XBRIDGE_EXTERNAL_PORTS];
    MemoryRegion xio_projection[2];
    bool xio_projection_built;
    MemoryRegion *xio_widget;
    MemoryRegion *xio_widget_packets;
    MemoryRegion *head_fabric[2];
    MemoryRegion head_target[2][SGI_XIO_WIDGETS];
    bool superbridge;
    uint8_t packet_context;
    bool origin300_mem64_pio_width;
    bool origin300_dma_placement_experiment;
    SGIXBridgePacketFrame *active_packet;
    SGIXioPeer host_peer;
    SGIXioPeer head_peer[2];
    MemoryRegion head_context_root[2];
    AddressSpace head_context_as[2];
    uint8_t mode;
    MemoryRegion *fabric;
    qemu_irq head_reset[2];
    /*
     * The chip's own lines, and the sinks that re-drive a child's onto them.
     */
    qemu_irq head_intx[2][SGI_XBRIDGE_HEAD_RAW_PCI_IRQS];
    qemu_irq head_intx_sink[2][SGI_XBRIDGE_HEAD_RAW_PCI_IRQS];
    qemu_irq warm_reset_out[SGI_XBRIDGE_EXTERNAL_PORTS];
    qemu_irq warm_reset_sink[SGI_XBRIDGE_EXTERNAL_PORTS];
    /*
     * Held: the chip answers nothing and sends nothing. Its two causes are
     * wires, not device state, so a reset leaves them alone: the board's
     * main power (default present) and the reset hold its controller
     * asserts (default released). While held, a region over the chip's whole
     * XIO space and one over each external port's routes refuse every
     * access.
     */
    bool main_power;
    bool reset_hold;
    bool held;
    MemoryRegion refuse;
    MemoryRegion route_refuse[SGI_XBRIDGE_EXTERNAL_PORTS];
    qemu_irq host_link;
    uint8_t host_port;
    uint8_t xio_port;
    uint8_t pci_speed[2];
    uint8_t req64_slots[2];
    uint8_t wide_slot_mask_e;
    char *board_part[2];
    /*
     * Prefixed to each head's bus name, so a second chip in one machine (a
     * two-chassis Origin 300's second IO-8) names its buses apart.
     */
    char *bus_prefix;
    uint64_t onewire_serial[2];
};

/* NULL for a widget this chip does not answer for, rather than asserting. */
static MemoryRegion *chip_widget_view(SGIXBridgeState *s, unsigned widget)
{
    unsigned i;

    if (s->superbridge && widget == 0) {
        return NULL;
    }
    for (i = 0; i < ARRAY_SIZE(chip_view_widget); i++) {
        if (chip_view_widget[i] == widget) {
            return &s->view[i];
        }
    }
    /* Populated or not, the external port is a position the chip decodes. */
    if (!s->superbridge && widget >= CHIP_LINK_FIRST &&
        widget <= CHIP_LINK_LAST && widget != s->host_port) {
        return &s->external[widget - CHIP_LINK_FIRST].view;
    }
    return NULL;
}

void sgi_xbridge_reevaluate_assertions(SGIXBridgeState *s)
{
    if (!s->superbridge) {
        sgi_xbridge_xbow_reevaluate_assertion(&s->xbow);
    }
    for (unsigned head = 0; head < 2; head++) {
        SGIXBridgeHeadState *h = &s->head[head];
        uint8_t enabled = h->pins & REG(h, 0x108);

        if (REG(h, 0x100) & REG(h, 0x108) & (1U << 24)) {
            xbridge_error_packet(h);
        }

        for (unsigned pin = 0; pin < SGI_XBRIDGE_HEAD_PINS; pin++) {
            if (enabled & (1U << pin)) {
                xbridge_packet(h, pin, true);
            }
        }
    }
}

MemoryRegion *sgi_xbridge_widget_view(SGIXBridgeState *s, unsigned widget)
{
    MemoryRegion *view = chip_widget_view(s, widget);

    g_assert(view);
    return view;
}

PCIBus *sgi_xbridge_pci_bus(SGIXBridgeState *s, unsigned widget)
{
    assert(widget == CHIP_HEAD_E || widget == CHIP_HEAD_F);
    return PCI_HOST_BRIDGE(&s->head[widget - CHIP_HEAD_E])->bus;
}

/* Ports without a widget; a head answers for the whole of its own slot. */
static uint64_t chip_unmapped_read(void *opaque, hwaddr addr, unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: %u-byte read of widget %x offset 0x%"
                  PRIx64 " reaches nothing\n",
                  size, (unsigned)(addr >> CHIP_WIDGET_SHIFT),
                  (uint64_t)(addr & (CHIP_WIDGET_SPACE - 1)));
    return 0;
}

static void chip_unmapped_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: %u-byte write to widget %x offset 0x%"
                  PRIx64 " reaches nothing\n",
                  size, (unsigned)(addr >> CHIP_WIDGET_SHIFT),
                  (uint64_t)(addr & (CHIP_WIDGET_SPACE - 1)));
}

static const MemoryRegionOps chip_unmapped_ops = {
    .read = chip_unmapped_read,
    .write = chip_unmapped_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/*
 * A held chip refuses every access, as a chip that is off or in reset does
 * (inferred: no capture shows a bridge behind a dead link, and which XBridge
 * input each of the board's three reset bits drives is unknown). The refusal
 * is an access error rather than a read of zeros, so the host's interface
 * sees a failed request.
 */
static MemTxResult chip_refuse_read(void *opaque, hwaddr addr, uint64_t *data,
                                  unsigned size, MemTxAttrs attrs)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: %u-byte read at 0x%" PRIx64 " refused while "
                  "the chip is held\n", size, (uint64_t)addr);
    *data = 0;
    return MEMTX_ACCESS_ERROR;
}

static MemTxResult chip_refuse_write(void *opaque, hwaddr addr, uint64_t data,
                                   unsigned size, MemTxAttrs attrs)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: %u-byte write at 0x%" PRIx64 " refused while "
                  "the chip is held\n", size, (uint64_t)addr);
    return MEMTX_ACCESS_ERROR;
}

static const MemoryRegionOps chip_refuse_ops = {
    .read_with_attrs = chip_refuse_read,
    .write_with_attrs = chip_refuse_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

/*
 * A packet from the external widget for a destination the crossbar does
 * not deliver: the widget's own port (a link cannot send to itself) or an
 * external port with no widget behind it. What the chip does with one is
 * not modelled; the request fails and is logged rather than vanishing.
 */
static MemTxResult chip_route_none_read(void *opaque, hwaddr addr,
                                        uint64_t *data, unsigned size,
                                        MemTxAttrs attrs)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: external widget read of %u bytes for widget "
                  "%x, which the crossbar does not deliver to\n", size,
                  (unsigned)(addr >> SGI_XIO_PACKET_ADDRESS_BITS));
    *data = 0;
    return MEMTX_ERROR;
}

static MemTxResult chip_route_none_write(void *opaque, hwaddr addr,
                                         uint64_t data, unsigned size,
                                         MemTxAttrs attrs)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-xbridge: external widget write of %u bytes for widget "
                  "%x, which the crossbar does not deliver to\n", size,
                  (unsigned)(addr >> SGI_XIO_PACKET_ADDRESS_BITS));
    return MEMTX_ERROR;
}

static const MemoryRegionOps chip_route_none_ops = {
    .read_with_attrs = chip_route_none_read,
    .write_with_attrs = chip_route_none_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

static void chip_route_one(SGIXBridgeState *s, SGIXBridgePort *port,
                           MemoryRegion *target, unsigned widget)
{
    g_autofree char *name = g_strdup_printf("sgi-xbridge.route-%x", widget);
    MemoryRegion *route = &port->route_widget[widget];

    memory_region_init_alias(route, OBJECT(s), name, target, 0,
                             MIN(memory_region_size(target),
                                 SGI_XIO_PACKET_SIZE));
    memory_region_add_subregion(&port->routes,
                                (uint64_t)widget << SGI_XIO_PACKET_ADDRESS_BITS,
                                route);
}

static void chip_route_external(SGIXBridgeState *s, unsigned ingress)
{
    SGIXBridgePort *port = &s->external[ingress - CHIP_LINK_FIRST];
    unsigned widget;

    memory_region_init_io(&port->route_none, OBJECT(s), &chip_route_none_ops,
                          s, "sgi-xbridge.route-none",
                          SGI_XIO_WIDGETS * SGI_XIO_PACKET_SIZE);
    memory_region_add_subregion_overlap(&port->routes, 0,
                                        &port->route_none, -1);
    /* Packets an external widget sends in cross no other refusing region. */
    memory_region_add_subregion_overlap(
        &port->routes, 0, &s->route_refuse[ingress - CHIP_LINK_FIRST], 1);
    chip_route_one(s, port,
                   sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->xbow),
                                          ingress - CHIP_LINK_FIRST), 0);
    chip_route_one(s, port, s->fabric, s->host_port);
    for (widget = CHIP_LINK_FIRST; widget <= CHIP_HEAD_F; widget++) {
        MemoryRegion *target;

        if (widget == ingress || widget == s->host_port) {
            continue;
        }
        target = widget >= CHIP_HEAD_E ?
            sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->head[widget -
                                                         CHIP_HEAD_E]), 0) :
            &s->external[widget - CHIP_LINK_FIRST].packets;
        chip_route_one(s, port, target, widget);
    }
}

/* What packets a child addresses to this port reach, by widget number. */
static bool chip_link_target(Object *child, unsigned port, MemoryRegion *face,
                             Error **errp)
{
    g_autofree char *name = g_strdup_printf("target-%x", port);

    return object_property_set_link(child, name, OBJECT(face), errp);
}

/* A warm reset the crossbar forwards to an internal port resets that head. */
static void chip_head_reset(void *opaque, int line, int level)
{
    if (level) {
        device_cold_reset(DEVICE(opaque));
    }
}

/* A child's line re-driven as the chip's, under the chip's group name. */
static void chip_forward(void *opaque, int line, int level)
{
    qemu_irq *out = opaque;

    qemu_set_irq(out[line], level);
}

/* Cold start of the chip's own parts: the crossbar, both heads, their PCI. */
static void chip_cold_reset(SGIXBridgeState *s)
{
    if (!s->superbridge) {
        device_cold_reset(DEVICE(&s->xbow));
    }
    device_cold_reset(DEVICE(&s->head[0]));
    device_cold_reset(DEVICE(&s->head[1]));
}

/*
 * Make the held state @held: the refusing regions, the host link and, on
 * entering it, a cold start of the parts first so what the heads send in
 * doing so still reaches the host. Nothing can change them while held, so
 * release needs no second reset (approximated: only the chip's own
 * registers and its PCI devices are cleared). @cold is false after a
 * migration load, whose parts arrive already cold.
 */
static void chip_set_held(SGIXBridgeState *s, bool held, bool cold)
{
    if (held && !s->held && cold) {
        chip_cold_reset(s);
    }
    s->held = held;
    memory_region_transaction_begin();
    memory_region_set_enabled(&s->refuse, held);
    for (unsigned i = 0; i < SGI_XBRIDGE_EXTERNAL_PORTS; i++) {
        memory_region_set_enabled(&s->route_refuse[i], held);
    }
    memory_region_transaction_commit();
    qemu_set_irq(s->host_link, !held);
}

static void chip_apply_hold(SGIXBridgeState *s)
{
    bool held = !s->main_power || s->reset_hold;

    if (held != s->held) {
        chip_set_held(s, held, true);
    }
}

static void chip_main_power(void *opaque, int line, int level)
{
    SGIXBridgeState *s = opaque;

    s->main_power = level;
    if (DEVICE(s)->realized) {
        chip_apply_hold(s);
    }
}

static void chip_reset_hold(void *opaque, int line, int level)
{
    SGIXBridgeState *s = opaque;

    s->reset_hold = level;
    if (DEVICE(s)->realized) {
        chip_apply_hold(s);
    }
}

/* A reset pulse restarts a running chip cold; a held one is in reset. */
static void chip_reset_pulse(void *opaque, int line, int level)
{
    SGIXBridgeState *s = opaque;

    if (level && DEVICE(s)->realized && !s->held) {
        chip_cold_reset(s);
    }
}

static void chip_head_pin(void *opaque, int pin, int level)
{
    qemu_set_irq(qdev_get_gpio_in(DEVICE(opaque), pin), level);
}

static void chip_warm_reset(void *opaque, int port, int level)
{
    SGIXBridgeState *s = opaque;

    if (!s->superbridge) {
        qemu_irq input = qdev_get_gpio_in_named(DEVICE(&s->xbow),
                                                 "warm-reset", port);

        qemu_set_irq(input, level);
    }
}

bool sgi_xbridge_enable_packet_context(SGIXBridgeState *s, Error **errp)
{
    if (DEVICE(s)->realized) {
        error_setg(errp, "XBridge packet transport must be selected before "
                   "realization");
        return false;
    }
    s->packet_context = true;
    return true;
}

bool sgi_xbridge_enable_origin300_dma_placement_experiment(
    SGIXBridgeState *s, Error **errp)
{
    if (DEVICE(s)->realized || !s->packet_context) {
        error_setg(errp, "Origin 300 DMA placement needs packet "
                   "transport before XBridge realization");
        return false;
    }
    s->origin300_dma_placement_experiment = true;
    return true;
}

bool sgi_xbridge_enable_origin300_mem64_pio_width(SGIXBridgeState *s,
                                                   Error **errp)
{
    if (DEVICE(s)->realized || !s->packet_context) {
        error_setg(errp, "Origin 300 PCI memory width needs packet transport "
                   "before XBridge realization");
        return false;
    }
    s->origin300_mem64_pio_width = true;
    return true;
}

static MemTxResult chip_peer_rw(SGIXBridgeState *s, const SGIXioPeer *peer,
                                 hwaddr address, void *buffer, size_t size,
                                 bool write, const SGIXioSource *source,
                                 SGIXioPacketAttrs packet_attrs)
{
    SGIXBridgePacketFrame frame = { source, s->active_packet };
    MemTxResult result;

    if (s->held) {
        return MEMTX_ACCESS_ERROR;
    }
    /* A card may start a distinct DMA transaction during head MMIO dispatch. */
    for (SGIXBridgePacketFrame *p = s->active_packet; p; p = p->previous) {
        if (p->source == source) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-xbridge: cyclic explicit packet refused\n");
            return MEMTX_ACCESS_ERROR;
        }
    }
    s->active_packet = &frame;
    result = sgi_xio_peer_packet_rw(peer, address, buffer, size, write,
                                    source, packet_attrs);
    s->active_packet = frame.previous;
    return result;
}

static MemTxResult chip_source_send(void *opaque, SGIXBridgeHeadState *head,
                                     hwaddr address, void *buffer, size_t size,
                                     bool write, const SGIXioSource *source,
                                     SGIXioPacketAttrs packet_attrs)
{
    SGIXBridgeState *s = opaque;
    unsigned widget = address >> 48;
    const SGIXioPeer *peer;

    if (s->superbridge) {
        peer = &s->head_peer[head == &s->head[1]];
    } else if (widget == s->host_port) {
        peer = &s->host_peer;
    } else if (widget >= CHIP_LINK_FIRST && widget <= CHIP_LINK_LAST) {
        peer = &s->external[widget - CHIP_LINK_FIRST].peer;
    } else {
        return MEMTX_DECODE_ERROR;
    }
    return chip_peer_rw(s, peer, address, buffer, size, write, source,
                        packet_attrs);
}

static void chip_build(DeviceState *dev, Error **errp)
{
    SGIXBridgeState *s = SGI_XBRIDGE(dev);
    unsigned i, n;

    if (!s->superbridge && !s->fabric) {
        error_setg(errp, "XBridge needs the fabric link to its host");
        return;
    }
    if (!s->superbridge &&
        (s->host_port < CHIP_LINK_FIRST || s->host_port > CHIP_LINK_LAST)) {
        error_setg(errp, "XBridge host port must be 8 to 0xd");
        return;
    }
    if (!s->superbridge &&
        (s->xio_port < CHIP_LINK_FIRST || s->xio_port > CHIP_LINK_LAST)) {
        error_setg(errp, "XBridge external port must be 8 to 0xd");
        return;
    }
    if (!s->superbridge && s->xio_port == s->host_port) {
        error_setg(errp, "XBridge external port %x is the host's own port",
                   s->xio_port);
        return;
    }

    s->mode = s->superbridge;
    if (s->superbridge && s->xio_widget) {
        error_setg(errp, "Super Bridge has no external crossbar widget");
        return;
    }
    if (s->superbridge && s->board_part[0]) {
        error_setg(errp, "Super Bridge head E has no NIC");
        return;
    }
    if (!s->superbridge) {
        /*
         * The host and the two heads are present; the external ports are
         * empty until a widget is attached, which is the state the crossbar
         * reports and firmware reads before it addresses a port at all.
         */
        qdev_prop_set_uint8(DEVICE(&s->xbow), "links-present",
                            (1U << (s->host_port - CHIP_LINK_FIRST)) |
                            (1U << (CHIP_HEAD_E - CHIP_LINK_FIRST)) |
                            (1U << (CHIP_HEAD_F - CHIP_LINK_FIRST)));
        for (n = CHIP_LINK_FIRST; n <= CHIP_LINK_LAST; n++) {
            if (n != s->host_port &&
                s->external[n - CHIP_LINK_FIRST].present) {
                sgi_xbridge_xbow_set_link_present(&s->xbow, n, true);
            }
            if (n != s->host_port &&
                !chip_link_target(OBJECT(&s->xbow), n,
                                  &s->external[n - CHIP_LINK_FIRST].packets,
                                  errp)) {
                return;
            }
        }
        if (!chip_link_target(OBJECT(&s->xbow), s->host_port, s->fabric,
                              errp) ||
            !sysbus_realize(SYS_BUS_DEVICE(&s->xbow), errp)) {
            return;
        }
        memory_region_add_subregion(&s->xio, 0,
            sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->xbow),
                                   s->host_port - CHIP_LINK_FIRST));
        /* The external ports' forwards go out; the heads' are wired below. */
        for (n = 0; n < SGI_XBRIDGE_EXTERNAL_PORTS; n++) {
            s->warm_reset_sink[n] = qemu_allocate_irq(chip_forward,
                                                      s->warm_reset_out, n);
            qdev_connect_gpio_out_named(DEVICE(&s->xbow), "warm-reset-out", n,
                                        s->warm_reset_sink[n]);
        }

        /* Preserve the selected external view at SysBus region 4. */
        sysbus_init_mmio(SYS_BUS_DEVICE(s),
                         &s->external[s->xio_port - CHIP_LINK_FIRST].view);
        /*
         * The same region sgi_xbridge_xio_host_face() answers with, published
         * so a widget's own outbound property can be pointed at it without a
         * machine passing the region along by hand.
         */
        object_property_add_const_link(OBJECT(s), "xio-host-face",
                                       OBJECT(s->fabric));
        /*
         * A widget attached before realize -- the "xio-widget" link, which a
         * machine or a `-device` command line can set -- goes in now that the
         * crossbar it reports itself present on has realized. One that
         * arrives later calls the same function.
         */
        if (s->xio_widget &&
            !sgi_xbridge_attach_xio(s, s->xio_widget,
                                    s->xio_widget_packets ?: s->xio_widget,
                                    errp)) {
            return;
        }

    }

    /* QEMU requires every Device child realized, even an inaccessible one. */
    if (s->superbridge && !sysbus_realize(SYS_BUS_DEVICE(&s->xbow), errp)) {
        return;
    }

    for (i = 0; i < 2; i++) {
        unsigned widget = i ? CHIP_HEAD_F : CHIP_HEAD_E;

        if (s->packet_context) {
            s->head[i].packet_sender = chip_source_send;
            s->head[i].packet_opaque = s;
        }
        qdev_prop_set_uint8(DEVICE(&s->head[i]), "pci-speed", s->pci_speed[i]);
        qdev_prop_set_uint8(DEVICE(&s->head[i]), "req64-slots",
                            s->req64_slots[i]);
        if (!i) {
            qdev_prop_set_uint8(DEVICE(&s->head[i]), "wide-slot-mask",
                                s->wide_slot_mask_e);
            s->head[i].origin300_mem64_pio_width =
                s->origin300_mem64_pio_width;
            s->head[i].origin300_dma_placement_experiment =
                s->origin300_dma_placement_experiment;
        }
        if (s->board_part[i]) {
            qdev_prop_set_string(DEVICE(&s->head[i]), "board-part",
                                 s->board_part[i]);
        }
        qdev_prop_set_uint64(DEVICE(&s->head[i]), "onewire-serial",
                             s->onewire_serial[i]);
        if (s->bus_prefix) {
            g_autofree char *bus_name = g_strdup_printf(
                "%shead-%c.0", s->bus_prefix, i ? 'f' : 'e');

            qdev_prop_set_string(DEVICE(&s->head[i]), "bus-name", bus_name);
        }
        if (s->superbridge) {
            if (s->head_fabric[i]) {
                for (n = 0; n < SGI_XIO_WIDGETS; n++) {
                    g_autofree char *name = g_strdup_printf(
                        "sgi-xbridge.head-%u-target-%x", i, n);
                    MemoryRegion *target = &s->head_target[i][n];

                    memory_region_init_alias(target, OBJECT(s), name,
                        s->head_fabric[i],
                        (uint64_t)n << SGI_XIO_PACKET_ADDRESS_BITS,
                        SGI_XIO_PACKET_SIZE);
                    if (!chip_link_target(OBJECT(&s->head[i]), n, target,
                                          errp)) {
                        return;
                    }
                }
            }
        } else {
            if (!chip_link_target(OBJECT(&s->head[i]), s->host_port,
                                  s->fabric, errp)) {
                return;
            }
            for (n = CHIP_LINK_FIRST; n <= CHIP_LINK_LAST; n++) {
                if (n != s->host_port &&
                    !chip_link_target(OBJECT(&s->head[i]), n,
                                      &s->external[n - CHIP_LINK_FIRST].packets,
                                      errp)) {
                    return;
                }
            }
        }
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->head[i]), errp)) {
            return;
        }
        memory_region_init_alias(&s->head_context_root[i], OBJECT(s),
                                 "xbridge.head-context-root",
                                 &s->xio, (uint64_t)widget << CHIP_WIDGET_SHIFT,
                                 CHIP_WIDGET_SPACE);
        address_space_init(&s->head_context_as[i], &s->head_context_root[i],
                            "xbridge.head-context");
        if (!s->superbridge) {
            s->head_reset[i] = qemu_allocate_irq(chip_head_reset,
                                                 &s->head[i], 0);
            qdev_connect_gpio_out_named(DEVICE(&s->xbow), "warm-reset-out",
                                        widget - CHIP_LINK_FIRST,
                                        s->head_reset[i]);
        }
        for (n = 0; n < SGI_XBRIDGE_HEAD_RAW_PCI_IRQS; n++) {
            s->head_intx_sink[i][n] = qemu_allocate_irq(chip_forward,
                                                        s->head_intx[i], n);
            qdev_connect_gpio_out_named(DEVICE(&s->head[i]), "pci-intx", n,
                                        s->head_intx_sink[i][n]);
        }
        memory_region_add_subregion(&s->xio,
                                    (uint64_t)widget << CHIP_WIDGET_SHIFT,
                                    sysbus_mmio_get_region(
                                    SYS_BUS_DEVICE(&s->head[i]), 0));
    }
    if (!s->superbridge) {
        for (n = CHIP_LINK_FIRST; n <= CHIP_LINK_LAST; n++) {
            if (n != s->host_port) {
                chip_route_external(s, n);
            }
        }
    }
    /*
     * The sixth region: where a widget on the external port sends, for a
     * machine to hand that widget as its outbound space, the routed
     * counterpart of "xio-host-face".
     */
    if (!s->superbridge) {
        sysbus_init_mmio(SYS_BUS_DEVICE(s),
                         &s->external[s->xio_port - CHIP_LINK_FIRST].routes);
    }
}

/*
 * A chip added with -device realizes outside a board's build, so each of
 * the dozens of regions it maps would commit on its own. Build it in one
 * transaction. The build realizes the crossbar and heads, maps and links
 * regions and wires IRQs; nothing in it accesses an address space.
 */
static void chip_realize(DeviceState *dev, Error **errp)
{
    memory_region_transaction_begin();
    chip_build(dev, errp);
    memory_region_transaction_commit();
}

bool sgi_xbridge_attach_xio_port(SGIXBridgeState *s, unsigned index,
                                 MemoryRegion *cpu_face,
                                 MemoryRegion *packet_face, Error **errp)
{
    SGIXBridgePort *port;

    if (s->superbridge || index < CHIP_LINK_FIRST || index > CHIP_LINK_LAST ||
        index == s->host_port) {
        error_setg(errp, "XBridge port %x is not an external crossbar port",
                   index);
        return false;
    }
    if (!cpu_face || !packet_face) {
        error_setg(errp, "an XBridge external widget needs both faces");
        return false;
    }
    port = &s->external[index - CHIP_LINK_FIRST];
    if (port->present) {
        error_setg(errp, "XBridge external port %x already carries a widget",
                   index);
        return false;
    }
    memory_region_init_alias(&port->cpu_alias, OBJECT(s),
                             "sgi-xbridge.cpu-alias", cpu_face, 0,
                             MIN(memory_region_size(cpu_face),
                                 CHIP_WIDGET_SPACE));
    memory_region_add_subregion(&port->face, 0, &port->cpu_alias);
    memory_region_init_alias(&port->packet_alias, OBJECT(s),
                             "sgi-xbridge.packet-alias", packet_face, 0,
                             MIN(memory_region_size(packet_face),
                                 SGI_XIO_PACKET_SIZE));
    memory_region_add_subregion(&port->packets, 0, &port->packet_alias);
    port->present = true;
    sgi_xbridge_xbow_set_link_present(&s->xbow, index, true);
    return true;
}

bool sgi_xbridge_attach_xio(SGIXBridgeState *s, MemoryRegion *cpu_face,
                            MemoryRegion *packet_face, Error **errp)
{
    return sgi_xbridge_attach_xio_port(s, s->xio_port, cpu_face, packet_face,
                                      errp);
}

MemoryRegion *sgi_xbridge_xio_host_face(SGIXBridgeState *s)
{
    return s->fabric;
}

void sgi_xbridge_project_vbrick_pio(SGIXBridgeState *s,
                                    MemoryRegion *v12_view,
                                    MemoryRegion *crossbar_view,
                                    uint64_t half_size)
{
    SGIXBridgePort *port = &s->external[s->xio_port - CHIP_LINK_FIRST];

    g_assert(DEVICE(s)->realized);
    g_assert(port->present);
    g_assert(!s->xio_projection_built);
    g_assert(half_size && half_size <=
             memory_region_size(&port->face) / 2);
    g_assert(half_size <= memory_region_size(v12_view));
    g_assert(half_size <= memory_region_size(crossbar_view));

    memory_region_init_alias(&s->xio_projection[0], OBJECT(s),
                             "sgi-xbridge.experimental-vbrick-v12",
                             v12_view, 0, half_size);
    memory_region_add_subregion_overlap(&port->face, 0,
                                        &s->xio_projection[0], 1);
    memory_region_init_alias(&s->xio_projection[1], OBJECT(s),
                             "sgi-xbridge.experimental-vbrick-crossbar",
                             crossbar_view, 0, half_size);
    memory_region_add_subregion_overlap(&port->face, half_size,
                                        &s->xio_projection[1], 1);
    s->xio_projection_built = true;
}

unsigned int sgi_xbridge_xio_port(SGIXBridgeState *s)
{
    return s->xio_port;
}

static void chip_unrealize(DeviceState *dev)
{
    SGIXBridgeState *s = SGI_XBRIDGE(dev);
    unsigned i, n;

    /* Embedded and on the system bus: see bedrock_unrealize(). */
    object_unparent(OBJECT(&s->xbow));
    for (n = 0; n < SGI_XBRIDGE_EXTERNAL_PORTS; n++) {
        qemu_free_irq(s->warm_reset_sink[n]);
    }
    for (i = 0; i < 2; i++) {
        /* xio's subregion refs the head, which refs us: unmap or never free. */
        memory_region_del_subregion(&s->xio, sysbus_mmio_get_region(
                                    SYS_BUS_DEVICE(&s->head[i]), 0));
        object_unparent(OBJECT(&s->head[i]));
        for (n = 0; n < SGI_XBRIDGE_HEAD_RAW_PCI_IRQS; n++) {
            qemu_free_irq(s->head_intx_sink[i][n]);
        }
        qemu_free_irq(s->head_reset[i]);
        address_space_destroy(&s->head_context_as[i]);
    }
}

/* Bus speeds as OpenBSD reads them on an IP45: 66 MHz at 0xe, 33 at 0xf. */
static const Property chip_properties[] = {
    DEFINE_PROP_BOOL("superbridge", SGIXBridgeState, superbridge, false),
    DEFINE_PROP_UINT8("host-port", SGIXBridgeState, host_port, 0),
    /* See SGI_XBRIDGE_XIO_PORT_DEFAULT for what does and does not fix it. */
    DEFINE_PROP_UINT8("xio-port", SGIXBridgeState, xio_port,
                      SGI_XBRIDGE_XIO_PORT_DEFAULT),
    DEFINE_PROP_UINT8("pci-speed-e", SGIXBridgeState, pci_speed[0], 1),
    DEFINE_PROP_UINT8("pci-speed-f", SGIXBridgeState, pci_speed[1], 0),
    DEFINE_PROP_UINT8("req64-slots-e", SGIXBridgeState, req64_slots[0], 0),
    DEFINE_PROP_UINT8("req64-slots-f", SGIXBridgeState, req64_slots[1], 0),
    DEFINE_PROP_UINT8("wide-slot-mask-e", SGIXBridgeState, wide_slot_mask_e,
                      0),
    /*
     * A head's own MicroLAN board-identity NIC (BRIDGE_NIC, offset 0xb0):
     * unset leaves that head's register inert, matching a widget with no
     * board behind it (the empty option slot at widget 14, by default).
     */
    DEFINE_PROP_STRING("bus-prefix", SGIXBridgeState, bus_prefix),
    DEFINE_PROP_STRING("board-part-e", SGIXBridgeState, board_part[0]),
    DEFINE_PROP_STRING("board-part-f", SGIXBridgeState, board_part[1]),
    DEFINE_PROP_UINT64("onewire-serial-e", SGIXBridgeState,
                       onewire_serial[0], SGI_XBRIDGE_NIC_PLACEHOLDER_SERIAL),
    DEFINE_PROP_UINT64("onewire-serial-f", SGIXBridgeState,
                       onewire_serial[1], SGI_XBRIDGE_NIC_PLACEHOLDER_SERIAL),
};

static bool chip_hold_needed(void *opaque)
{
    SGIXBridgeState *s = opaque;

    return !s->main_power || s->reset_hold;
}

/*
 * The two causes of a hold are wire levels the board drives, so they travel
 * only while one is active, in a subsection of their own.
 */
static const VMStateDescription vmstate_chip_hold = {
    .name = TYPE_SGI_XBRIDGE "/hold",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = chip_hold_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(main_power, SGIXBridgeState),
        VMSTATE_BOOL(reset_hold, SGIXBridgeState),
        VMSTATE_END_OF_LIST()
    }
};

static int chip_pre_load(void *opaque)
{
    SGIXBridgeState *s = opaque;

    /* A stream without the subsection means the defaults: powered, free. */
    s->main_power = true;
    s->reset_hold = false;
    return 0;
}

/*
 * Held state, the refusing regions and the host link are derived from the
 * two wires.
 * The parts of a held chip were restarted cold when the hold began and
 * nothing has changed them since, so the stream already carries them cold.
 */
static int chip_post_load(void *opaque, int version_id)
{
    SGIXBridgeState *s = opaque;

    chip_set_held(s, chip_hold_needed(s), false);
    return 0;
}

/* The mode is immutable; the children carry programmed state. */
static const VMStateDescription vmstate_chip = {
    .name = TYPE_SGI_XBRIDGE,
    .version_id = 3,
    .minimum_version_id = 3,
    .pre_load = chip_pre_load,
    .post_load = chip_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(packet_context, SGIXBridgeState),
        VMSTATE_UINT8_EQUAL(mode, SGIXBridgeState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_chip_hold,
        NULL
    }
};

/*
 * ---- The XIO port interface ----
 *
 * A peer connected to the host port sees widget 0 at that port's processor
 * face. This is the proposed two-chip address projection, not a measured
 * board route. Its packet face uses the existing destination router. Other
 * widget indices retain their own windowed views; the external port also
 * exposes that router to a widget plugged into it.
 */

static const char *chip_xio_port_describe(Object *port, unsigned int index)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);

    if (index == s->host_port) {
        return "the XBridge's host port";
    }
    if (index == s->xio_port) {
        return "the XBridge's external XIO port";
    }
    switch (index) {
    case 0: return "the XBridge's own crossbar widget";
    case CHIP_HEAD_E: return "the XBridge's head E";
    case CHIP_HEAD_F: return "the XBridge's head F";
    default: return "an XBridge widget";
    }
}

static MemoryRegion *chip_xio_port_cpu_face(Object *port,
                                            unsigned int index)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);

    if (s->superbridge && index != CHIP_HEAD_E && index != CHIP_HEAD_F) {
        return NULL;
    }
    if (index == s->host_port) {
        return chip_widget_view(s, 0);
    }
    return chip_widget_view(s, index);
}

/*
 * The host and external ports are switched: packets carry their destination
 * widget and xio_routes delivers them. Other indices keep windowed views.
 */
static MemoryRegion *chip_xio_port_packet_face(Object *port,
                                               unsigned int index)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);

    if (s->superbridge) {
        return index == CHIP_HEAD_E || index == CHIP_HEAD_F ?
            chip_widget_view(s, index) : NULL;
    }
    if (index == s->host_port) {
        return &s->external[s->xio_port - CHIP_LINK_FIRST].routes;
    }
    if (index >= CHIP_LINK_FIRST && index <= CHIP_LINK_LAST) {
        return &s->external[index - CHIP_LINK_FIRST].routes;
    }
    return chip_widget_view(s, index);
}

static bool chip_xio_port_switched(Object *port, unsigned int index)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);

    return !s->superbridge && index >= CHIP_LINK_FIRST &&
        index <= CHIP_LINK_LAST;
}

/*
 * What the crossbar sends down an external link: its link reset one-shot
 * and a propagated warm reset both leave on that port's "warm-reset-out"
 * line, so a widget linked there is reset the way a Crossbow resets the
 * widget on one of its ports. The host's port and the heads take their
 * resets inside the chip.
 */
static void chip_xio_port_reset_output(Object *port, unsigned int index,
                                       qemu_irq target)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);

    if (s->superbridge || index < CHIP_LINK_FIRST || index > CHIP_LINK_LAST ||
        index == s->host_port) {
        return;
    }
    qdev_connect_gpio_out_named(DEVICE(s), "warm-reset-out",
                                index - CHIP_LINK_FIRST, target);
}

/* Super Bridge leaf links must precede realization of the PCI heads. */
static bool chip_xio_port_connect(Object *port, unsigned int index,
                                  const SGIXioPeer *peer, Error **errp)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);

    if (s->superbridge) {
        unsigned head = index - CHIP_HEAD_E;

        if (index < CHIP_HEAD_E || index > CHIP_HEAD_F ||
            DEVICE(s)->realized || !peer->packet_fabric ||
            s->head_fabric[head]) {
            error_setg(errp, "Super Bridge takes each head's link before "
                       "realization, once");
            return false;
        }
        s->head_fabric[head] = peer->packet_fabric;
        s->head_peer[head] = *peer;
        return true;
    }
    if (index >= CHIP_LINK_FIRST && index <= CHIP_LINK_LAST &&
        index != s->host_port) {
        if (!sgi_xbridge_attach_xio_port(s, index, peer->cpu_face,
                                        peer->packet_face ?: peer->cpu_face,
                                        errp)) {
            return false;
        }
        s->external[index - CHIP_LINK_FIRST].peer = *peer;
        return true;
    }
    if (index != s->host_port) {
        error_setg(errp, "the XBridge links only its host port, 0x%x, and "
                   "its external port, 0x%x", s->host_port, s->xio_port);
        return false;
    }
    if (DEVICE(s)->realized || !peer->packet_face) {
        error_setg(errp, "the XBridge takes its host's packet face before it "
                   "realizes");
        return false;
    }
    s->fabric = peer->packet_face;
    s->host_peer = *peer;
    return true;
}

static MemTxResult chip_xio_packet_rw(Object *port, unsigned int index,
                                       hwaddr address, void *buffer,
                                       size_t size, bool write,
                                       const SGIXioSource *source,
                                       SGIXioPacketAttrs packet_attrs)
{
    SGIXBridgeState *s = SGI_XBRIDGE(port);
    unsigned widget = address >> 48;
    const SGIXioPeer *peer;

    if (s->superbridge) {
        widget = index;
    } else if (widget == index || widget > CHIP_HEAD_F) {
        return MEMTX_DECODE_ERROR;
    }
    if (widget == CHIP_HEAD_E || widget == CHIP_HEAD_F) {
        AddressSpace *as = &s->head_context_as[widget - CHIP_HEAD_E];

        if (!DEVICE(s)->realized) {
            return MEMTX_DECODE_ERROR;
        }
        address &= SGI_XIO_PACKET_SIZE - 1;
        return write ? address_space_write(as, address, MEMTXATTRS_UNSPECIFIED,
                                           buffer, size) :
                       address_space_read(as, address, MEMTXATTRS_UNSPECIFIED,
                                          buffer, size);
    }
    if (widget == s->host_port) {
        peer = &s->host_peer;
    } else if (widget >= CHIP_LINK_FIRST && widget <= CHIP_LINK_LAST) {
        peer = &s->external[widget - CHIP_LINK_FIRST].peer;
    } else {
        return MEMTX_DECODE_ERROR;
    }
    return chip_peer_rw(s, peer, address, buffer, size, write, source,
                        packet_attrs);
}

static void chip_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    SGIXioPortClass *pc = SGI_XIO_PORT_CLASS(oc);

    dc->desc = "SGI XBridge XIO-to-PCI bridge";
    dc->user_creatable = true;
    dc->realize = chip_realize;
    dc->unrealize = chip_unrealize;
    dc->vmsd = &vmstate_chip;
    device_class_set_props(dc, chip_properties);
    pc->describe = chip_xio_port_describe;
    pc->cpu_face = chip_xio_port_cpu_face;
    pc->packet_face = chip_xio_port_packet_face;
    pc->packet_rw = chip_xio_packet_rw;
    pc->switched = chip_xio_port_switched;
    pc->reset_output = chip_xio_port_reset_output;
    pc->connect = chip_xio_port_connect;
}

static void chip_init(Object *obj)
{
    SGIXBridgeState *s = SGI_XBRIDGE(obj);
    DeviceState *dev = DEVICE(obj);
    unsigned i;

    object_initialize_child(obj, "xbow", &s->xbow, TYPE_SGI_XBRIDGE_XBOW);
    object_initialize_child(obj, "head-e", &s->head[0], TYPE_SGI_XBRIDGE_HEAD);
    object_initialize_child(obj, "head-f", &s->head[1], TYPE_SGI_XBRIDGE_HEAD);
    object_property_add_link(obj, "fabric", TYPE_MEMORY_REGION,
                             (Object **)&s->fabric,
                             qdev_prop_allow_set_link_before_realize, 0);
    /*
     * A widget on the external port, for a machine or a command line that
     * has one before the chip realizes; sgi_xbridge_attach_xio() is the
     * same attachment for one that does not. The packet link is optional:
     * unset, a leaf widget's processor face serves both.
     */
    object_property_add_link(obj, "xio-widget", TYPE_MEMORY_REGION,
                             (Object **)&s->xio_widget,
                             qdev_prop_allow_set_link_before_realize, 0);
    object_property_add_link(obj, "xio-widget-packets", TYPE_MEMORY_REGION,
                             (Object **)&s->xio_widget_packets,
                             qdev_prop_allow_set_link_before_realize, 0);

    /*
     * The space and its views exist before realize: a host links the views
     * while the chip links the host's region, so neither can go first.
     * Mapping each port's face would commit once per port; one
     * transaction commits them together.
     */
    memory_region_transaction_begin();
    memory_region_init(&s->xio, obj, "sgi-xbridge.xio",
                       16 * CHIP_WIDGET_SPACE);
    memory_region_init_io(&s->unmapped, obj, &chip_unmapped_ops, s,
                          "sgi-xbridge.unmapped", 16 * CHIP_WIDGET_SPACE);
    memory_region_add_subregion_overlap(&s->xio, 0, &s->unmapped, -1);
    memory_region_init_io(&s->refuse, obj, &chip_refuse_ops, s,
                          "sgi-xbridge.refuse", 16 * CHIP_WIDGET_SPACE);
    memory_region_add_subregion_overlap(&s->xio, 0, &s->refuse, 1);
    memory_region_set_enabled(&s->refuse, false);
    s->main_power = true;
    for (i = 0; i < SGI_XBRIDGE_EXTERNAL_PORTS; i++) {
        SGIXBridgePort *port = &s->external[i];
        g_autofree char *name = g_strdup_printf("sgi-xbridge.port-%x", i + 8);

        memory_region_init(&port->face, obj, name, CHIP_WIDGET_SPACE);
        memory_region_init(&port->packets, obj, name, SGI_XIO_PACKET_SIZE);
        memory_region_init(&port->routes, obj, name,
                           SGI_XIO_WIDGETS * SGI_XIO_PACKET_SIZE);
        memory_region_init_io(&s->route_refuse[i], obj, &chip_refuse_ops, s,
                              "sgi-xbridge.route-refuse",
                              SGI_XIO_WIDGETS * SGI_XIO_PACKET_SIZE);
        memory_region_set_enabled(&s->route_refuse[i], false);
        memory_region_init_alias(&port->view, obj, name, &s->xio,
                                 (uint64_t)(i + 8) << CHIP_WIDGET_SHIFT,
                                 CHIP_WIDGET_SPACE);
        memory_region_add_subregion(&s->xio,
                                    (uint64_t)(i + 8) << CHIP_WIDGET_SHIFT,
                                    &port->face);
    }
    memory_region_transaction_commit();
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->xio);
    for (i = 0; i < ARRAY_SIZE(chip_view_widget); i++) {
        g_autofree char *name = g_strdup_printf("sgi-xbridge.widget-%x",
                                                chip_view_widget[i]);

        memory_region_init_alias(&s->view[i], obj, name, &s->xio,
                                 (uint64_t)chip_view_widget[i]
                                 << CHIP_WIDGET_SHIFT, CHIP_WIDGET_SPACE);
        sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->view[i]);
    }

    qdev_init_gpio_in_named_with_opaque(dev, chip_head_pin, &s->head[0],
                                        "head-e-pin", SGI_XBRIDGE_HEAD_PINS);
    qdev_init_gpio_in_named_with_opaque(dev, chip_head_pin, &s->head[1],
                                        "head-f-pin", SGI_XBRIDGE_HEAD_PINS);
    qdev_init_gpio_out_named(dev, s->head_intx[0], "head-e-pci-intx",
                             SGI_XBRIDGE_HEAD_RAW_PCI_IRQS);
    qdev_init_gpio_out_named(dev, s->head_intx[1], "head-f-pci-intx",
                             SGI_XBRIDGE_HEAD_RAW_PCI_IRQS);
    qdev_init_gpio_in_named_with_opaque(dev, chip_warm_reset, s,
                                        "warm-reset",
                                        SGI_XBRIDGE_EXTERNAL_PORTS);
    qdev_init_gpio_in_named_with_opaque(dev, chip_main_power, s, "main-power",
                                        1);
    qdev_init_gpio_in_named_with_opaque(dev, chip_reset_hold, s, "reset-hold",
                                        1);
    qdev_init_gpio_in_named_with_opaque(dev, chip_reset_pulse, s, "reset", 1);
    qdev_init_gpio_out_named(dev, &s->host_link, "host-link", 1);
    qdev_init_gpio_out_named(dev, s->warm_reset_out, "warm-reset-out",
                             SGI_XBRIDGE_EXTERNAL_PORTS);
}

static const TypeInfo chip_type = {
    .name = TYPE_SGI_XBRIDGE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIXBridgeState),
    .class_init = chip_class_init,
    .instance_init = chip_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_XIO_PORT },
        { }
    },
};

static void xbridge_register_types(void)
{
    static const TypeInfo iommu_type = {
        .name = TYPE_XBRIDGE_IOMMU,
        .parent = TYPE_IOMMU_MEMORY_REGION,
        .class_init = xbridge_iommu_class_init,
    };

    type_register_static(&iommu_type);
    type_register_static(&xbridge_type);
    type_register_static(&chip_type);
}

type_init(xbridge_register_types)
