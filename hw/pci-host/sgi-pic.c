/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * PIC revision 3 compatibility model for an explicitly selected IP53 profile.
 * Reset, DMA, and interrupt effects are emulator rules, not measured silicon.
 * Translated DMA, PCI-X errors, and the PIC's own PCI function are unsupported.
 */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/bitmap.h"
#include "hw/pci-host/sgi-pic.h"
#include "hw/pci-host/sgi-dma-placement.h"
#include "hw/misc/sgi-xbow.h"
#include "hw/misc/sgi-xio-port.h"
#include "hw/misc/sgi-xio-widget.h"
#include "hw/misc/sgi-ioc4.h"
#include "hw/scsi/qlogic-isp.h"
#include "hw/core/or-irq.h"
#include "net/net.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/irq.h"
#include "qapi/error.h"
#include "qapi/qapi-type-infos-sgi-machines.h"
#include "qapi/qapi-types-sgi-machines.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "migration/vmstate.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "system/qtest.h"
#include "trace.h"

#define TYPE_SGI_PIC_HEAD "sgi-pic-head"
OBJECT_DECLARE_SIMPLE_TYPE(SGIPICHead, SGI_PIC_HEAD)

#define PIC_HEAD_OFFSET 0x800000
#define PIC_FACE_SIZE 0x800000
#define PIC_CPU_FACE_SIZE (2 * PIC_HEAD_OFFSET + 8)
#define PIC_WIDGET_SIZE 0x100000000ULL
#define PIC_REG_COUNT (0x640 / 8)
#define PIC_ATE_COUNT 1024
#define PIC_ATE_BASE 0x10000
#define PIC_MAPPED_BASE 0x40000000
#define PIC_MAPPED_SWAP BIT(29)
#define PIC_REQ_COUNT 256
#define PIC_PIN_COUNT 8
#define PIC_INTERNAL_SLOTS 4
#define PIC_ACCESS_LOG_LIMIT 32
#define PIC_SEEN_WORDS (PIC_ATE_BASE / 4)
#define PIC_SHORT_DEVICE_BASE 0x200
#define PIC_INT_PCI_MASTER_TIMEOUT BIT_ULL(11)
#define PIC_PXBOW_IDENTITY_REVISION 3
#define PIC_HOST_B_WIDGET 11
#define TYPE_SGI_PIC_IOMMU "sgi-pic-iommu"
#define TYPE_SGI_PIC_FIXTURE "sgi-pic-fixture"
#define TYPE_SGI_PIC_V1_TEST "sgi-pic-v1-test"
#define TYPE_SGI_PIC_V6_TEST "sgi-pic-v6-test"
OBJECT_DECLARE_SIMPLE_TYPE(SGIPICFixture, SGI_PIC_FIXTURE)

struct SGIPICFixture {
    PCIDevice parent_obj;
    uint16_t device_id;
    MemoryRegion bar;
};

static void pic_fixture_realize(PCIDevice *dev, Error **errp)
{
    SGIPICFixture *s = SGI_PIC_FIXTURE(dev);

    pci_config_set_vendor_id(dev->config, 0xfeed);
    pci_config_set_device_id(dev->config, s->device_id);
    memory_region_init(&s->bar, OBJECT(s), "pic.fixture-bar", 0x1000);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->bar);
}

static const VMStateDescription vmstate_pic_fixture = {
    .name = TYPE_SGI_PIC_FIXTURE,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, SGIPICFixture),
        VMSTATE_END_OF_LIST()
    }
};

static const Property pic_fixture_properties[] = {
    DEFINE_PROP_UINT16("fixture-id", SGIPICFixture, device_id, 0x3502),
};

static void pic_fixture_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(klass);

    pc->realize = pic_fixture_realize;
    pc->vendor_id = 0xfeed;
    pc->device_id = 0x3502;
    pc->class_id = PCI_CLASS_BRIDGE_HOST;
    dc->vmsd = &vmstate_pic_fixture;
    dc->user_creatable = false;
    device_class_set_props(dc, pic_fixture_properties);
}

static const TypeInfo pic_fixture_info = {
    .name = TYPE_SGI_PIC_FIXTURE,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(SGIPICFixture),
    .class_init = pic_fixture_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

typedef struct SGIPICDMA {
    IOMMUMemoryRegion iommu;
    AddressSpace as;
    MemoryRegion linked;
    AddressSpace linked_as;
    MemoryRegion linked_swap;
    AddressSpace linked_swap_as;
    MemoryRegion direct64;
    AddressSpace direct64_as;
    SGIPICHead *head;
    unsigned slot;
    bool linked_initialized;
    bool direct64_initialized;
    bool self_ordered_known;
    bool self_ordered;
} SGIPICDMA;

typedef struct SGIPICTarget {
    AddressSpace as;
    MemoryRegion swap;
    AddressSpace swap_as;
} SGIPICTarget;

struct SGIPICHead {
    PCIHostState parent_obj;
    MemoryRegion face;
    MemoryRegion pci_mem;
    MemoryRegion pci_io;
    AddressSpace pci_mem_as;
    AddressSpace pci_io_as;
    uint64_t reg[PIC_REG_COUNT];
    uint64_t req[3][PIC_REQ_COUNT];
    /* Plain words and the translation table, for the SHub profile. */
    uint64_t ate[PIC_ATE_COUNT];
    uint64_t dma_regs[3];
    uint8_t pins;
    uint8_t head;
    /* Forces waiting out the packet's flight time (PIC_FORCE_DELAY_NS). */
    uint8_t force_always_due;
    uint8_t force_pin_due;
    int64_t force_expire_ns;
    QEMUTimer *force_timer;
    uint8_t dma_64bit;
    uint32_t unsupported_logs;
    DECLARE_BITMAP(unsupported_seen, PIC_SEEN_WORDS);
    uint32_t set_requests[PIC_PIN_COUNT];
    uint32_t clear_requests[PIC_PIN_COUNT];
    qemu_irq pci_irq[32];
    SGIPICState *pic;
    SGIPICDMA dma[PIC_INTERNAL_SLOTS + 1];
    MemoryRegion denied;
    AddressSpace denied_as;
};

/* One crossbar port the enclosure's host cable meets: 10, or 11 if wired. */
typedef struct SGIPICHostPort {
    MemoryRegion face;
    SGIXioPeer peer;
    bool enabled;
    bool connected;
} SGIPICHostPort;

struct SGIPICState {
    SysBusDevice parent_obj;
    SGIPICHead head[2];
    MemoryRegion widget;
    MemoryRegion cpu_widget;
    MemoryRegion cpu_face;
    SGIXbowState pxbow;
    MemoryRegion pxbow_widget_zero;
    MemoryRegion pxbow_routed_widgets[SGI_XBOW_WIDGETS];
    uint16_t pxbow_routed_widgets_initialized;
    MemoryRegion pci_range[2];
    MemoryRegion cpu_pci_range[2];
    MemoryRegion *target[16];
    SGIPICTarget endpoint[16];
    bool test_fixture;
    bool linked;
    bool bedrock_interrupts;
    bool pxbow_enabled;
    bool pxbow_initialized;
    bool pxbow_status_source_field;
    uint8_t pxbow_host_widget;
    uint8_t pxbow_pic_widget;
    uint8_t pxbow_revision;
    /* A PIC on another PIC's crossbar (sgi_pic_join_pxbow()). */
    SGIPICState *crossbar_owner;
    uint8_t req64_slots[2];
    /* Where level sources go, one sink per processor interface. */
    Object *level_sink[2];
    uint32_t level_source_base;
    SGIModelPicCompatibilityProfile compatibility_profile;
    bool peer_connected;
    bool widget_as_initialized;
    bool migration_linked;
    bool migration_bedrock_interrupts;
    bool migration_pxbow_enabled;
    bool migration_pxbow_status_source_field;
    bool migration_cpu_pio_lanes;
    bool migration_direct64_policy;
    uint32_t migration_direct64_attribute_policy;
    uint8_t migration_req64_slots[2];
    uint8_t migration_pxbow_host_widget;
    uint8_t migration_pxbow_pic_widget;
    uint8_t migration_pxbow_revision;
    uint32_t migration_compatibility_profile;
    uint64_t linked_packet_count;
    uint64_t last_linked_result;
    SGIXioPeer peer;
    AddressSpace widget_as;

    /*
     * Enclosure mode (pic-rev3-enclosure-experimental): every outbound
     * packet enters the enclosure crossbar at this PIC's own port, through
     * an alias of that port's packet ingress, carrying the port as its
     * source. The middle PIC owns the crossbar (enclosure_crossbar) and
     * hands each host port's traffic to its cabled host.
     */
    bool enclosure_crossbar;
    bool enclosure_as_initialized;
    uint8_t enclosure_port;
    MemoryRegion *enclosure_ingress;
    MemoryRegion enclosure_out;
    AddressSpace enclosure_as;
    SGIPICHostPort host[2];
    /* Host port B's views of the widgets, as port A's pxbow_* ones. */
    MemoryRegion host_b_widget_zero;
    MemoryRegion host_b_routed_widgets[SGI_XBOW_WIDGETS];
    uint16_t host_b_routed_widgets_initialized;
    /* Join the enclosure under the SHub profile (the other has it built in). */
    bool enclosure;
    /* The host widget id a PIC's interrupts go to until +0x38 sets one. */
    uint8_t interrupt_widget;
    /* IO9 device numbers: Ethernet 3 and SCSI 4 when set, else the reverse. */
    bool io9_ethernet_first;
};

/* The profile is migrated as its number, so a new one goes last. */
#define PIC_PROFILE(name) SGI_MODEL_PIC_COMPATIBILITY_PROFILE_##name
QEMU_BUILD_BUG_ON(PIC_PROFILE(PIC_REV3_BEDROCK_TEZRO_COMPAT) != 2);
QEMU_BUILD_BUG_ON(PIC_PROFILE(PIC_REV3_ENCLOSURE_EXPERIMENTAL) != 3);
QEMU_BUILD_BUG_ON(PIC_PROFILE(PIC_REV3_SHUB_COMPAT) != 4);

static bool pic_uses_runtime_profile(const SGIPICState *s)
{
    SGIModelPicCompatibilityProfile profile = s->compatibility_profile;

    return profile ==
       SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_BEDROCK_COMPAT ||
       profile ==
       SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_BEDROCK_TEZRO_COMPAT ||
       profile == SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_SHUB_COMPAT;
}

/* The SHub host's behaviours are listed on the Bridge page. */
static bool pic_uses_shub_profile(const SGIPICState *s)
{
    return s->compatibility_profile ==
        SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_SHUB_COMPAT;
}

#define PIC_FORCE_DELAY_NS 1000

/* Bit 21 (16 KiB translation pages) exists only under the SHub profile. */
static uint64_t pic_widget_control_mask(const SGIPICState *s)
{
    return pic_uses_shub_profile(s) ? UINT64_C(0x0f20f20f) :
                                      UINT64_C(0x0fc0f20f);
}

/*
 * The IX-brick and PX-brick policy: the base register layout at revision 3
 * with the DIR_MAP field rule, Bedrock-mode interrupt packets and the
 * enclosure transport, and none of the IP53 compatibility behaviours but
 * the processor byte lanes, 64-bit direct DMA and the CPU word view.
 */
static bool pic_uses_enclosure_profile(const SGIPICState *s)
{
    return s->compatibility_profile ==
        SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_ENCLOSURE_EXPERIMENTAL;
}

/* The enclosure transport: its own profile, or the SHub profile's property. */
static bool pic_in_enclosure(const SGIPICState *s)
{
    return pic_uses_enclosure_profile(s) || s->enclosure;
}

/*
 * The same processor path, so the same rule. SHub is already a runtime
 * profile, so Altix hosts are unchanged.
 */
static bool pic_corrects_cpu_pio_lanes(const SGIPICState *s)
{
    return pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s);
}

/*
 * 64-bit direct DMA for the MIPS profiles. SHub is already a runtime
 * profile, so Altix hosts are unchanged.
 */
static bool pic_uses_direct64(const SGIPICState *s)
{
    return pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s);
}

/* The processor's 32-bit word view of a 64-bit register, and its config path */
static bool pic_has_cpu_word_view(const SGIPICState *s)
{
    return pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s);
}

/* The identity bit, destination slots and +0x7c test the PROM relies on. */
static bool pic_has_prom_registers(const SGIPICState *s)
{
    return pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s);
}

/* Reset values and masks of control, timeout and Device, as the PROM checks. */
static bool pic_has_reset_values(const SGIPICState *s)
{
    return pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s);
}

static bool pic_uses_linked_transport(const SGIPICState *s)
{
    return s->linked || pic_uses_runtime_profile(s) ||
           pic_uses_enclosure_profile(s);
}

static bool pic_uses_bedrock_interrupts(const SGIPICState *s)
{
    return pic_uses_linked_transport(s) &&
        (s->bedrock_interrupts || pic_uses_runtime_profile(s) ||
         pic_uses_enclosure_profile(s));
}

static bool pic_stores_dir_map_fields(const SGIPICState *s)
{
    return pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s);
}

/* One outbound packet into the enclosure crossbar at this PIC's port. */
static MemTxResult pic_enclosure_send(SGIPICState *pic, hwaddr packet,
                                      void *buffer, size_t size, bool write)
{
    MemTxResult result;

    if (!pic->enclosure_as_initialized) {
        result = MEMTX_DECODE_ERROR;
    } else {
        result = address_space_rw(&pic->enclosure_as, packet,
                                  sgi_xio_source_attrs(pic->enclosure_port),
                                  buffer, size, write);
    }
    pic->linked_packet_count++;
    pic->last_linked_result = result;
    return result;
}

static void pic_profile_get(Object *obj, Visitor *v, const char *name,
                            void *opaque, Error **errp)
{
    SGIPICState *s = SGI_PIC(obj);

    visit_type_SGIModelPicCompatibilityProfile(v, name,
                                                &s->compatibility_profile,
                                                errp);
}

static void pic_profile_set(Object *obj, Visitor *v, const char *name,
                            void *opaque, Error **errp)
{
    SGIPICState *s = SGI_PIC(obj);

    visit_type_SGIModelPicCompatibilityProfile(v, name,
                                                &s->compatibility_profile,
                                                errp);
}

static const PropertyInfo qdev_prop_sgi_pic_profile = {
    .type = "SGIModelPicCompatibilityProfile",
    .description = "PIC compatibility profile",
    .qapi_type = &SGIModelPicCompatibilityProfile_type_info,
    .get = pic_profile_get,
    .set = pic_profile_set,
};

#define REG(s, off) ((s)->reg[(off) / 8])

/* Pin word: vector in bits 55:48, address in 47:0, bits 63:56 unused. */
#define PIC_PIN_VECTOR(word) (((word) >> 48) & 0xff)

/* Control bit 9: set is a big-endian system, as at reset. */
#define PIC_CONTROL_BIG_ENDIAN BIT_ULL(9)

/*
 * Control bit 9 clear: a little-endian system. The SHub model mirrors the
 * lanes itself, so its profile ignores the bit.
 */
static bool pic_cpu_little_endian(SGIPICHead *s)
{
    return pic_uses_runtime_profile(s->pic) &&
           !pic_uses_shub_profile(s->pic) &&
           !(REG(s, 0x20) & PIC_CONTROL_BIG_ENDIAN);
}

/* A big-endian region reverses a value for a little-endian processor. */
static uint64_t pic_le_view(uint64_t value, unsigned size)
{
    switch (size) {
    case 2:
        return bswap16(value);
    case 4:
        return bswap32(value);
    case 8:
        return bswap64(value);
    default:
        return value;
    }
}

static uint32_t pic_widget_identity(const SGIPICHead *s)
{
    uint32_t part = s->head ? 0xd112 : 0xd102;

    return (3U << 28) | (part << 12) | (0x24U << 1) |
           (pic_has_prom_registers(s->pic) ? 1U : 0U);
}

static MemTxResult pic_send_typed(SGIPICState *pic, hwaddr address,
                                  void *buffer, size_t size, bool write,
                                  const SGIXioSource *source)
{
    MemTxResult result;

    if (pic_in_enclosure(pic)) {
        return pic_enclosure_send(pic, address, buffer, size, write);
    }
    result = sgi_xio_peer_packet_rw(&pic->peer, address, buffer, size, write,
                                    source, (SGIXioPacketAttrs) { 0 });
    pic->linked_packet_count++;
    pic->last_linked_result = result;
    return result;
}

/*
 * The host's widget id, in bits 51:48 of the head's +0x38, is where the stock
 * PROM aims every PIC of an IX-brick. Clear, the board's choice.
 */
static unsigned pic_interrupt_host(const SGIPICHead *head)
{
    unsigned field = (REG(head, 0x38) >> 48) & 0xf;

    if (field && pic_uses_shub_profile(head->pic)) {
        return field;
    }
    return head->pic->interrupt_widget;
}

static MemTxResult pic_send_interrupt(SGIPICHead *head, hwaddr address,
                                      void *buffer, size_t size,
                                      const SGIXioSource *source)
{
    SGIPICState *pic = head->pic;
    unsigned host = pic_interrupt_host(head);
    SGIXioPortClass *pc;
    MemTxResult result;

    if (pic_in_enclosure(pic)) {
        if (address >= (UINT64_C(1) << 48) ||
            size > (UINT64_C(1) << 48) - address) {
            pic->linked_packet_count++;
            pic->last_linked_result = MEMTX_DECODE_ERROR;
            return MEMTX_DECODE_ERROR;
        }
        /* An outer PIC cannot see the crossbar's ports: it checks the ids. */
        if (host != pic->pxbow_host_widget && host != PIC_HOST_B_WIDGET) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-pic: interrupt host widget 0x%x is no host "
                          "port\n", host);
            pic->linked_packet_count++;
            pic->last_linked_result = MEMTX_DECODE_ERROR;
            return MEMTX_DECODE_ERROR;
        }
        return pic_enclosure_send(pic, ((hwaddr)host <<
                                        SGI_XIO_PACKET_ADDRESS_BITS) | address,
                                  buffer, size, true);
    }
    if (!source || !source->widget_known || source->widget > 15 ||
        (source->device_known && source->device > 7) ||
        !pic->peer.port) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: linked interrupt has no valid source or peer\n");
        result = MEMTX_ACCESS_ERROR;
        goto out;
    }
    pc = SGI_XIO_PORT_GET_CLASS(pic->peer.port);
    if (!pc->packet_rw) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: linked interrupt peer has no packet receiver\n");
        result = MEMTX_ACCESS_ERROR;
        goto out;
    }
    if (address >= (UINT64_C(1) << 48) ||
        size > (UINT64_C(1) << 48) - address) {
        result = MEMTX_DECODE_ERROR;
        goto out;
    }

    /* Interrupt destinations carry a full SN1 address, not a widget window. */
    result = pc->packet_rw(pic->peer.port, pic->peer.index, address,
                           buffer, size, true, source,
                           (SGIXioPacketAttrs) { 0 });
out:
    pic->linked_packet_count++;
    pic->last_linked_result = result;
    return result;
}

/*
 * The crossbar's drop notice cannot reach a PIC whose own link is down, so
 * every failure is reported here, from the send's result.
 */
static MemTxResult pic_enclosure_dma(SGIPICDMA *dma, hwaddr packet,
                                     void *buffer, size_t size, bool write)
{
    MemTxResult result = pic_enclosure_send(dma->head->pic, packet, buffer,
                                            size, write);

    if (result != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u DMA %s to widget %u at 0x%"
                      HWADDR_PRIx " from slot %u failed (result %d)\n",
                      dma->head->head, write ? "write" : "read",
                      (unsigned)(packet / SGI_XIO_PACKET_SIZE),
                      (hwaddr)(packet % SGI_XIO_PACKET_SIZE), dma->slot,
                      result);
    }
    return result;
}

static MemTxResult pic_linked_rw(void *opaque, hwaddr addr, void *buffer,
                                 size_t size, bool write)
{
    SGIPICDMA *dma = opaque;
    SGIPICHead *head = dma->head;
    SGIPICState *pic = head->pic;
    uint64_t direct = REG(head, 0x80);
    SGIXioSource source = {
        .widget_known = true,
        .device_known = false,
        .widget = REG(head, 0x20) & 0xf,
    };
    unsigned widget = (direct >> 20) & 0xf;
    hwaddr packet = widget * SGI_XIO_PACKET_SIZE + addr;

    if (!pic_in_enclosure(pic)) {
        return pic_send_typed(pic, packet, buffer, size, write, &source);
    }
    return pic_enclosure_dma(dma, packet, buffer, size, write);
}

static MemTxResult pic_linked_read(void *opaque, hwaddr addr, uint64_t *value,
                                   unsigned size, MemTxAttrs attrs)
{
    uint8_t bytes[8] = { 0 };
    MemTxResult result = pic_linked_rw(opaque, addr, bytes + 8 - size,
                                       size, false);

    *value = ldq_be_p(bytes);
    return result;
}

static MemTxResult pic_linked_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    return pic_linked_rw(opaque, addr, bytes + 8 - size, size, true);
}

typedef MemTxResult (*PICSwapRW)(void *opaque, hwaddr addr, void *buffer,
                                 size_t size, bool write, MemTxAttrs attrs);

/*
 * A byte-swapped DMA puts the byte addressed at a at a ^ lane_xor, which
 * reverses the bytes of each aligned (lane_xor + 1)-byte data phase in
 * place: a 32-bit phase for a 32-bit requester, a 64-bit phase for one
 * that drives REQ64#. The bytes an access covers within one phase stay
 * contiguous under that, so each phase moves as one transfer of just
 * those bytes, reversed, and an aligned 16-bit or 32-bit field a device
 * writes reaches memory whole. A burst as a whole is not atomic: a
 * processor can see one phase updated before the next.
 *
 * Accesses arrive as naturally aligned pieces of at most 8 bytes, the
 * memory core's cut of the device's transfer. A partial phase of 3, 5, 6
 * or 7 bytes at a ragged end therefore moves as two or three pieces where
 * the hardware is expected to write it once, an approximation; no piece
 * splits an aligned field.
 *
 * No PIC specification is held. The exchange within a data phase, one
 * byte-enabled memory write per phase and the enabled bytes only at a
 * ragged end are inferred from the sibling XBridge's DMA data path. The
 * swap attribute is direct64 address bit 55, whose clear state selects
 * the exchange, as on the XBridge. In the 32-bit direct window it is the
 * requester's Device register bit 19, clear selecting the exchange.
 */
static MemTxResult pic_swapped_rw(PICSwapRW rw, void *opaque, hwaddr addr,
                                  uint8_t *bytes, size_t size, bool write,
                                  unsigned lane_xor, MemTxAttrs attrs)
{
    while (size) {
        size_t run = MIN(size, lane_xor + 1 - (addr & lane_xor));
        uint8_t word[8];
        MemTxResult result;
        size_t i;

        for (i = 0; i < run; i++) {
            word[run - 1 - i] = bytes[i];
        }
        result = rw(opaque, (addr + run - 1) ^ lane_xor, word, run, write,
                    attrs);
        if (!write) {
            for (i = 0; i < run; i++) {
                bytes[i] = word[run - 1 - i];
            }
        }
        if (result != MEMTX_OK) {
            return result;
        }
        addr += run;
        bytes += run;
        size -= run;
    }
    return MEMTX_OK;
}

static MemTxResult pic_linked_swap_rw(void *opaque, hwaddr addr,
                                      void *buffer, size_t size, bool write,
                                      MemTxAttrs attrs)
{
    return pic_linked_rw(opaque, addr, buffer, size, write);
}

static MemTxResult pic_linked_swap_read(void *opaque, hwaddr addr,
                                        uint64_t *value, unsigned size,
                                        MemTxAttrs attrs)
{
    uint8_t bytes[8] = { 0 };
    MemTxResult result = pic_swapped_rw(pic_linked_swap_rw, opaque, addr,
                                        bytes + 8 - size, size, false, 3,
                                        attrs);

    *value = ldq_be_p(bytes);
    return result;
}

static MemTxResult pic_linked_swap_write(void *opaque, hwaddr addr,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    return pic_swapped_rw(pic_linked_swap_rw, opaque, addr, bytes + 8 - size,
                          size, true, 3, attrs);
}

static bool pic_function_self_ordered(PCIDevice *dev)
{
    return dev &&
        object_property_find(OBJECT(dev), SGI_PIC_BYTE_LANE_SELF_ORDERED) &&
        object_property_get_bool(OBJECT(dev),
                                 SGI_PIC_BYTE_LANE_SELF_ORDERED,
                                 &error_abort);
}

/* Function 0's answer is final once found: it cannot change after realize. */
static bool pic_dma_self_ordered(SGIPICDMA *dma)
{
    if (!dma->self_ordered_known) {
        PCIBus *bus = PCI_HOST_BRIDGE(dma->head)->bus;
        PCIDevice *dev = bus->devices[PCI_DEVFN(dma->slot, 0)];

        if (!dev) {
            return false;
        }
        dma->self_ordered = pic_function_self_ordered(dev);
        dma->self_ordered_known = true;
    }
    return dma->self_ordered;
}

static bool pic_direct64_valid(SGIPICDMA *dma, hwaddr address, size_t size)
{
    const uint64_t unsupported = (UINT64_C(1) << 54) |
                                (UINT64_C(0x3f) << 48);
    SGIPICHead *head = dma->head;
    uint64_t payload = address & ((UINT64_C(1) << 48) - 1);
    const char *reason = NULL;

    if (!pic_uses_direct64(head->pic)) {
        reason = "profile";
    } else if (!(address >> 60)) {
        reason = "target-zero";
    } else if (address & unsupported) {
        reason = "reserved-bits";
    } else if (payload & (UINT64_C(1) << 47)) {
        reason = "register-space";
    } else if (size > (UINT64_C(1) << 47) - payload) {
        reason = "range";
    }
    if (reason) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u direct64 %s address 0x%016"
                      PRIx64 " from slot %u\n",
                      head->head, reason, (uint64_t)address, dma->slot);
        return false;
    }
    return true;
}

/* One packet of a direct64 transfer, to the widget address packet. */
static MemTxResult pic_direct64_send(void *opaque, hwaddr packet,
                                     void *buffer, size_t size, bool write,
                                     MemTxAttrs attrs)
{
    SGIPICDMA *dma = opaque;
    SGIPICHead *head = dma->head;
    SGIXioSource source = {
        .widget_known = true,
        .device_known = false,
        .widget = REG(head, 0x20) & 0xf,
    };

    if (pic_in_enclosure(head->pic)) {
        return pic_enclosure_dma(dma, packet, buffer, size, write);
    }
    return pic_send_typed(head->pic, packet, buffer, size, write, &source);
}

static MemTxResult pic_direct64_rw(SGIPICDMA *dma, hwaddr address,
                                   void *buffer, size_t size, bool write)
{
    SGIPICHead *head = dma->head;
    uint64_t payload = address & ((UINT64_C(1) << 48) - 1);
    hwaddr packet = (hwaddr)(address >> 60) * SGI_XIO_PACKET_SIZE + payload;
    unsigned lane_xor = head->dma_64bit & BIT(dma->slot) ? 7 : 3;
    static bool le_host_dma_logged;
    bool stream = address & (UINT64_C(1) << 55);

    if (!pic_direct64_valid(dma, address, size)) {
        return MEMTX_DECODE_ERROR;
    }
    /* A little-endian host's memory takes the bytes in order unless asked. */
    if (pic_uses_shub_profile(head->pic) && !le_host_dma_logged) {
        le_host_dma_logged = true;
        qemu_log_mask(LOG_UNIMP,
                      "sgi-pic: the SHub profile's byte order is inferred\n");
    }
    if (stream != (pic_uses_shub_profile(head->pic) ||
                   pic_dma_self_ordered(dma))) {
        return pic_direct64_send(dma, packet, buffer, size, write,
                                 MEMTXATTRS_UNSPECIFIED);
    }
    return pic_swapped_rw(pic_direct64_send, dma, packet, buffer, size, write,
                          lane_xor, MEMTXATTRS_UNSPECIFIED);
}

static MemTxResult pic_direct64_read(void *opaque, hwaddr addr,
                                     uint64_t *value, unsigned size,
                                     MemTxAttrs attrs)
{
    uint8_t bytes[8] = { 0 };
    MemTxResult result = pic_direct64_rw(opaque, addr, bytes + 8 - size,
                                         size, false);

    *value = ldq_be_p(bytes);
    return result;
}

static MemTxResult pic_direct64_write(void *opaque, hwaddr addr,
                                      uint64_t value, unsigned size,
                                      MemTxAttrs attrs)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    return pic_direct64_rw(opaque, addr, bytes + 8 - size, size, true);
}

static const MemoryRegionOps pic_direct64_ops = {
    .read_with_attrs = pic_direct64_read,
    .write_with_attrs = pic_direct64_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.unaligned = true,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    /*
     * Aligned pieces only: the memory core then cuts a device's transfer
     * into naturally aligned 1-, 2-, 4- and 8-byte pieces, which never
     * split an aligned field of up to 8 bytes. Unaligned 8-byte pieces
     * from an unaligned start would split a halfword across two packets.
     */
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

static const MemoryRegionOps pic_linked_ops = {
    .read_with_attrs = pic_linked_read,
    .write_with_attrs = pic_linked_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

static const MemoryRegionOps pic_linked_swap_ops = {
    .read_with_attrs = pic_linked_swap_read,
    .write_with_attrs = pic_linked_swap_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

static MemTxResult pic_swap_target_rw(void *opaque, hwaddr addr,
                                      void *buffer, size_t size, bool write,
                                      MemTxAttrs attrs)
{
    SGIPICTarget *target = opaque;

    return address_space_rw(&target->as, addr, attrs, buffer, size, write);
}

static MemTxResult pic_swap_read(void *opaque, hwaddr addr, uint64_t *value,
                                 unsigned size, MemTxAttrs attrs)
{
    uint8_t bytes[8] = { 0 };
    MemTxResult result = pic_swapped_rw(pic_swap_target_rw, opaque, addr,
                                        bytes + 8 - size, size, false, 3,
                                        attrs);

    *value = ldq_be_p(bytes);
    return result;
}

static MemTxResult pic_swap_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    return pic_swapped_rw(pic_swap_target_rw, opaque, addr, bytes + 8 - size,
                          size, true, 3, attrs);
}

static const MemoryRegionOps pic_swap_ops = {
    .read_with_attrs = pic_swap_read,
    .write_with_attrs = pic_swap_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/* Entry: valid bit 0, widget 11:8, address 47:12; control bit 21: 16K pages. */
static bool pic_ate_target(SGIPICDMA *dma, hwaddr addr, unsigned *widget,
                           uint64_t *destination)
{
    SGIPICHead *s = dma->head;
    unsigned shift = (REG(s, 0x20) & BIT(21)) ? 14 : 12;
    uint64_t offset = addr & (PIC_MAPPED_SWAP - 1);
    uint64_t index = offset >> shift;
    uint64_t ate;

    if (index >= PIC_ATE_COUNT) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u mapped DMA 0x%" HWADDR_PRIx
                      " is past the translation entries (slot %u)\n",
                      s->head, addr, dma->slot);
        return false;
    }
    ate = s->ate[index];
    if (!(ate & 1)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u mapped DMA 0x%" HWADDR_PRIx
                      " uses invalid translation entry %" PRIu64
                      " (slot %u)\n", s->head, addr, index, dma->slot);
        return false;
    }
    *widget = (ate >> 8) & 15;
    *destination = (ate & MAKE_64BIT_MASK(shift, 48 - shift)) |
                   (offset & MAKE_64BIT_MASK(0, shift));
    if (pic_uses_linked_transport(s->pic) &&
        *widget != ((REG(s, 0x80) >> 20) & 15)) {
        /* The linked path sends to the direct map's widget only. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-pic: head %u translation entry %" PRIu64
                      " targets widget %u, not the direct map's\n",
                      s->head, index, *widget);
        return false;
    }
    return true;
}

/*
 * A set byte stream bit (Device bit 19, or address bit 29 in the mapped
 * window) keeps byte addresses and a clear one exchanges each 32-bit word, and
 * Control bit 9 clear swaps that. A self-ordered requester cancels it. The
 * SHub profile exchanges when the bit is set, whatever the card.
 */
static bool pic_dma_exchanges(SGIPICDMA *dma, bool stream)
{
    if (pic_uses_shub_profile(dma->head->pic)) {
        return stream;
    }
    return (stream ^ pic_cpu_little_endian(dma->head)) ==
           pic_dma_self_ordered(dma);
}

static IOMMUTLBEntry pic_translate(IOMMUMemoryRegion *iommu, hwaddr addr,
                                   IOMMUAccessFlags flag, int iommu_idx)
{
    SGIPICDMA *dma = container_of(iommu, SGIPICDMA, iommu);
    SGIPICHead *s = dma->head;
    IOMMUTLBEntry entry = {
        .iova = addr & ~0xfffULL,
        .addr_mask = 0xfff,
        .perm = IOMMU_NONE,
    };
    uint64_t direct = REG(s, 0x80);
    unsigned widget = (direct >> 20) & 15;
    uint64_t destination = ((direct & 0x1ffff) << 31) |
                           (addr & 0x7fffffff);
    bool swap;

    if (addr > UINT32_MAX && pic_uses_direct64(s->pic)) {
        if (!pic_direct64_valid(dma, addr, 1)) {
            return entry;
        }
        entry.target_as = &dma->direct64_as;
        entry.translated_addr = addr & ~entry.addr_mask;
        entry.perm = IOMMU_RW;
        return entry;
    }
    if (addr >= PIC_MAPPED_BASE && addr < 0x80000000 &&
        pic_uses_runtime_profile(s->pic)) {
        if (!pic_ate_target(dma, addr, &widget, &destination)) {
            return entry;
        }
        swap = pic_dma_exchanges(dma, addr & PIC_MAPPED_SWAP);
    } else if (addr < 0x80000000 || addr > UINT32_MAX) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-pic: head %u unsupported DMA 0x%" HWADDR_PRIx
                      " from slot %u\n", s->head, addr, dma->slot);
        return entry;
    } else {
        swap = pic_dma_exchanges(dma, REG(s, 0x200 + (dma->slot - 1) * 8) &
                                       BIT(19));
    }
    if (!pic_uses_linked_transport(s->pic) &&
        (!s->pic->target[widget] ||
         destination >= memory_region_size(s->pic->target[widget]))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u invalid DMA target %x address 0x%"
                      PRIx64 " from slot %u\n",
                      s->head, widget, destination, dma->slot);
        return entry;
    }
    if (pic_uses_linked_transport(s->pic)) {
        entry.target_as = swap ? &dma->linked_swap_as : &dma->linked_as;
    } else {
        entry.target_as = swap ? &s->pic->endpoint[widget].swap_as :
                                 &s->pic->endpoint[widget].as;
    }
    entry.translated_addr = destination & ~entry.addr_mask;
    entry.perm = IOMMU_RW;
    return entry;
}

static AddressSpace *pic_dma_as(PCIBus *bus, void *opaque, int devfn)
{
    SGIPICHead *s = opaque;
    unsigned slot = PCI_SLOT(devfn);

    if (!slot) {
        return &s->denied_as;
    }
    if (slot > PIC_INTERNAL_SLOTS) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u unsupported requester devfn %x\n",
                      s->head, devfn);
        return &s->denied_as;
    }
    return &s->dma[slot].as;
}

static const PCIIOMMUOps pic_iommu_ops = {
    .get_address_space = pic_dma_as,
};

static int pic_notify_flags(IOMMUMemoryRegion *iommu,
                            IOMMUNotifierFlag old_flags,
                            IOMMUNotifierFlag new_flags, Error **errp)
{
    if (new_flags != IOMMU_NOTIFIER_NONE) {
        error_setg(errp, "PIC does not support cached DMA mappings");
        return -EINVAL;
    }
    return 0;
}

static void pic_iommu_class_init(ObjectClass *klass, const void *data)
{
    IOMMUMemoryRegionClass *ic = IOMMU_MEMORY_REGION_CLASS(klass);

    ic->translate = pic_translate;
    ic->notify_flag_changed = pic_notify_flags;
}

static const TypeInfo pic_iommu_info = {
    .name = TYPE_SGI_PIC_IOMMU,
    .parent = TYPE_IOMMU_MEMORY_REGION,
    .class_init = pic_iommu_class_init,
};

/*
 * The runtime profiles hold the 1024 translation entries at +0x10000; the
 * SHub profile also holds plain words at +0x48, +0x280 and +0x288.
 */
static uint64_t *pic_dma_reg(SGIPICHead *s, hwaddr addr)
{
    if (addr >= PIC_ATE_BASE && addr < PIC_ATE_BASE + PIC_ATE_COUNT * 8) {
        return pic_uses_runtime_profile(s->pic) ?
               &s->ate[(addr - PIC_ATE_BASE) / 8] : NULL;
    }
    if (!pic_uses_shub_profile(s->pic)) {
        return NULL;
    }
    switch (addr) {
    case 0x48:
        return &s->dma_regs[0];
    case 0x280:
    case 0x288:
        return &s->dma_regs[1 + (addr - 0x280) / 8];
    default:
        return NULL;
    }
}

static void pic_unsupported(SGIPICHead *s, hwaddr addr, unsigned size,
                            uint64_t value, bool write)
{
    const char *origin = addr >= 0x40000000 ? "pci-memory-window" :
                         "widget-mmio";

    if (s->unsupported_logs >= PIC_ACCESS_LOG_LIMIT) {
        /* Past the cap, the enclosure's 4-byte accesses log once a register. */
        if (size != 4 || !pic_uses_enclosure_profile(s->pic) ||
            addr >= PIC_ATE_BASE ||
            test_and_set_bit(addr / 4, s->unsupported_seen)) {
            return;
        }
    }
    s->unsupported_logs++;
    qemu_log_mask(LOG_UNIMP,
                  "sgi-pic: head %u origin=%s %s offset 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 " unsupported\n",
                  s->head, origin, write ? "write" : "read", addr,
                  size, value);
    if (s->unsupported_logs == PIC_ACCESS_LOG_LIMIT) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-pic: head %u further unsupported accesses"
                      " suppressed\n", s->head);
    }
}

static bool pic_defined(hwaddr addr)
{
    switch (addr) {
    case 0x00:
    case 0x20:
    case 0x28:
    case 0x30:
    case 0x38:
    case 0x50:
    case 0x80:
    case 0xc8:
    case 0x100:
    case 0x108:
    case 0x110:
    case 0x118:
    case 0x120:
    case 0x128:
    case 0x130 ... 0x168:
    case 0x170:
    case 0x200 ... 0x218:
        return true;
    default:
        return false;
    }
}

static bool pic_short_window(hwaddr addr, unsigned *window,
                             hwaddr *offset, hwaddr *window_size)
{
    if (addr >= 0x200000 && addr < 0x400000) {
        *window = 0;
        *offset = addr - 0x200000;
        *window_size = 0x200000;
    } else if (addr >= 0x400000 && addr < 0x600000) {
        *window = 1;
        *offset = addr - 0x400000;
        *window_size = 0x200000;
    } else if (addr >= 0x600000 && addr < 0x700000) {
        *window = 2;
        *offset = addr - 0x600000;
        *window_size = 0x100000;
    } else if (addr >= 0x700000 && addr < PIC_FACE_SIZE) {
        *window = 3;
        *offset = addr - 0x700000;
        *window_size = 0x100000;
    } else {
        return false;
    }
    return true;
}

static bool pic_pio_section_covers(const MemoryRegionSection *section,
                                    hwaddr addr, unsigned size)
{
    return section->mr && section->offset_within_address_space == addr &&
           int128_get64(section->size) >= size;
}

/* Resolve one BAR access through its own aliases and visible subregions. */
static bool pic_pio_region_leaf(MemoryRegion *mr, hwaddr offset,
                                unsigned size, MemoryRegion **leaf,
                                hwaddr *leaf_offset)
{
    MemoryRegion *subregion;

    if (!mr->enabled || offset > int128_get64(mr->size) ||
        size > int128_get64(mr->size) - offset) {
        return false;
    }
    if (mr->alias) {
        return pic_pio_region_leaf(mr->alias, mr->alias_offset + offset,
                                   size, leaf, leaf_offset);
    }
    QTAILQ_FOREACH(subregion, &mr->subregions, subregions_link) {
        hwaddr child_offset;

        if (!subregion->enabled || offset < subregion->addr ||
            offset - subregion->addr >= int128_get64(subregion->size)) {
            continue;
        }
        child_offset = offset - subregion->addr;
        if (pic_pio_region_leaf(subregion, child_offset, size,
                                leaf, leaf_offset)) {
            return true;
        }
    }
    if (!mr->terminates) {
        return false;
    }
    *leaf = mr;
    *leaf_offset = offset;
    return true;
}

static PCIDevice *pic_pio_mapped_function(SGIPICHead *s, AddressSpace *as,
                                          hwaddr addr, unsigned size)
{
    MemoryRegionSection active;
    PCIBus *bus = PCI_HOST_BRIDGE(s)->bus;
    PCIDevice *result = NULL;
    unsigned devfn, bar;

    /* memory_region_find() cannot search an address space with no mappings. */
    if (!as->root->terminates && QTAILQ_EMPTY(&as->root->subregions)) {
        return NULL;
    }
    active = memory_region_find(as->root, addr, size);
    if (!pic_pio_section_covers(&active, addr, size)) {
        if (active.mr) {
            memory_region_unref(active.mr);
        }
        return NULL;
    }
    for (devfn = 0; devfn < ARRAY_SIZE(bus->devices) && !result; devfn++) {
        PCIDevice *dev = bus->devices[devfn];

        if (!dev) {
            continue;
        }
        for (bar = 0; bar < PCI_NUM_REGIONS; bar++) {
            PCIIORegion *region = &dev->io_regions[bar];
            MemoryRegion *leaf;
            hwaddr leaf_offset;
            bool is_io = region->type & PCI_BASE_ADDRESS_SPACE_IO;
            hwaddr bar_offset;

            if (!region->memory || region->addr == PCI_BAR_UNMAPPED ||
                is_io != (as == &s->pci_io_as) || addr < region->addr ||
                addr - region->addr > region->size ||
                size > region->size - (addr - region->addr)) {
                continue;
            }
            bar_offset = addr - region->addr;
            if (pic_pio_region_leaf(region->memory, bar_offset, size,
                                    &leaf, &leaf_offset) &&
                leaf == active.mr &&
                leaf_offset == active.offset_within_region) {
                result = dev;
            }
            if (result) {
                break;
            }
        }
    }
    memory_region_unref(active.mr);
    return result;
}

/* Widget control bit 22 (MEM_SWAP): byte stream for processor PCI memory. */
static bool pic_mem_swap(SGIPICHead *s)
{
    return REG(s, 0x20) & BIT(22);
}

/* Set keeps byte addresses, clear is XOR (4 - size); self-ordered cancels. */
static bool pic_cpu_pio_native_order(SGIPICHead *s, AddressSpace *as,
                                     hwaddr addr, unsigned size, bool stream)
{
    PCIDevice *dev = pic_pio_mapped_function(s, as, addr, size);

    /* The SHub profile keeps its own byte order: the swap bits do nothing. */
    return (stream && !pic_uses_shub_profile(s->pic)) !=
           pic_function_self_ordered(dev);
}

static bool pic_cpu_pio_prepare(SGIPICHead *s, AddressSpace *as,
                                hwaddr *addr, unsigned size, bool cpu_pio,
                                bool stream)
{
    bool self_ordered;

    if (!cpu_pio || !pic_corrects_cpu_pio_lanes(s->pic) ||
        (size != 1 && size != 2 && size != 4) ||
        (*addr & (size - 1))) {
        return false;
    }
    self_ordered = pic_cpu_pio_native_order(s, as, *addr, size, stream);
    /* Narrow lanes mirror when the system and the device differ in order. */
    if (size < 4 && self_ordered == pic_cpu_little_endian(s)) {
        *addr ^= 4 - size;
    }
    return self_ordered;
}

/*
 * Aligned eight-byte CPU PIO to a PCI function.  Inferred, not established
 * (no PIC specification is held): two 32-bit data phases, the more
 * significant half at the lower PCI address, each word placed by the
 * four-byte rule.  One little-endian eight-byte transfer would put the less
 * significant half at the lower address instead.  A failed first phase ends
 * the transfer.  Unaligned eight-byte accesses keep the older behaviour.
 * With Control bit 9 clear the less significant half goes first.
 */
static bool pic_cpu_pio_split8(SGIPICHead *s, hwaddr addr, unsigned size,
                               bool cpu_pio)
{
    return cpu_pio && pic_corrects_cpu_pio_lanes(s->pic) && size == 8 &&
        !(addr & 7);
}

static MemTxResult pic_cpu_pio_transfer8(SGIPICHead *s, AddressSpace *as,
                                         hwaddr addr, uint64_t *value,
                                         bool write, bool stream)
{
    uint64_t read_value = 0;
    bool le = pic_cpu_little_endian(s);
    unsigned i;

    for (i = 0; i < 2; i++) {
        uint8_t bytes[4] = { 0 };
        bool native_order = pic_cpu_pio_native_order(s, as, addr + 4 * i, 4,
                                                     stream);
        unsigned shift = i == le ? 32 : 0;
        uint32_t word;
        MemTxResult result;

        if (write) {
            word = *value >> shift;
            native_order ? stn_be_p(bytes, 4, word) :
                           stn_le_p(bytes, 4, word);
            result = address_space_write(as, addr + 4 * i,
                                         MEMTXATTRS_UNSPECIFIED, bytes, 4);
        } else {
            result = address_space_read(as, addr + 4 * i,
                                        MEMTXATTRS_UNSPECIFIED, bytes, 4);
            if (result == MEMTX_OK) {
                word = native_order ? ldn_be_p(bytes, 4) :
                                      ldn_le_p(bytes, 4);
                read_value |= (uint64_t)word << shift;
            }
        }
        if (result != MEMTX_OK) {
            break;
        }
    }
    if (!write) {
        /* A failed transfer reads as zero, like the other access sizes. */
        *value = i < 2 ? 0 : read_value;
    }
    return i < 2 ? MEMTX_ERROR : MEMTX_OK;
}

static MemTxResult pic_short_transfer(SGIPICHead *s, hwaddr addr,
                                      uint64_t *value, unsigned size,
                                      bool write, bool cpu_pio)
{
    AddressSpace *as;
    hwaddr offset, window_size, pci_addr;
    uint8_t bytes[8];
    bool native_order;
    uint64_t device, unsupported;
    unsigned window;
    uint32_t base;
    MemTxResult result;

    if (!pic_short_window(addr, &window, &offset, &window_size)) {
        return MEMTX_DECODE_ERROR;
    }
    if (size > window_size - offset) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u short window 0x%" HWADDR_PRIx
                      " rejects boundary-crossing %u-byte %s\n",
                      s->head, addr, size, write ? "write" : "read");
        return MEMTX_DECODE_ERROR;
    }

    device = REG(s, PIC_SHORT_DEVICE_BASE + window * 8);
    unsupported = (1ULL << 22) |
                  (pic_uses_shub_profile(s->pic) ? 1ULL << 13 : 0);
    if (device & unsupported) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-pic: head %u short window 0x%" HWADDR_PRIx
                      " refuses unsupported Device attributes 0x%" PRIx64
                      " for %u-byte %s\n",
                      s->head, addr, (uint64_t)(device & unsupported),
                      size, write ? "write" : "read");
        return MEMTX_ACCESS_ERROR;
    }

    base = device & 0xfff;
    as = device & (1ULL << 12) ? &s->pci_mem_as : &s->pci_io_as;
    if (device & (1ULL << 12)) {
        base &= 0x3ff;
    }
    if (window < 2) {
        base &= ~1U;
    }
    pci_addr = ((hwaddr)base << 20) + offset;
    if (pic_cpu_pio_split8(s, pci_addr, size, cpu_pio)) {
        result = pic_cpu_pio_transfer8(s, as, pci_addr, value, write,
                                       device & (1ULL << 13));
    } else {
        native_order = pic_cpu_pio_prepare(s, as, &pci_addr, size, cpu_pio,
                                           device & (1ULL << 13));
        if (write) {
            native_order ? stn_be_p(bytes, size, *value) :
                           stn_le_p(bytes, size, *value);
            result = address_space_write(as, pci_addr,
                                         MEMTXATTRS_UNSPECIFIED, bytes, size);
        } else {
            result = address_space_read(as, pci_addr, MEMTXATTRS_UNSPECIFIED,
                                        bytes, size);
            *value = native_order ? ldn_be_p(bytes, size) :
                                    ldn_le_p(bytes, size);
        }
    }
    if (result != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u short window 0x%" HWADDR_PRIx
                      " PCI %s at 0x%" HWADDR_PRIx " failed for %u bytes\n",
                      s->head, addr, write ? "write" : "read", pci_addr,
                      size);
    }
    return result;
}

static uint64_t pic_short_read(SGIPICHead *s, hwaddr addr, unsigned size,
                               bool cpu_pio)
{
    uint64_t value = 0;

    if (pic_short_transfer(s, addr, &value, size, false, cpu_pio) !=
        MEMTX_OK) {
        return 0;
    }
    return value;
}

static void pic_short_write(SGIPICHead *s, hwaddr addr, uint64_t value,
                            unsigned size, bool cpu_pio)
{
    pic_short_transfer(s, addr, &value, size, true, cpu_pio);
}

static bool pic_access_valid(void *opaque, hwaddr addr, unsigned size,
                             bool is_write, MemTxAttrs attrs)
{
    unsigned window;
    hwaddr offset, window_size;

    if (pic_short_window(addr, &window, &offset, &window_size)) {
        return true;
    }
    (void)window;
    (void)offset;
    (void)window_size;
    return !(addr & (size - 1));
}

static bool pic_packet(SGIPICHead *s, unsigned pin, bool set)
{
    uint64_t destination = REG(s, 0x130 + pin * 8);
    unsigned level = PIC_PIN_VECTOR(destination);
    hwaddr address = destination & ((1ULL << 48) - 1);
    unsigned widget = (destination >> 44) & 15;
    hwaddr offset = destination & ((1ULL << 44) - 1);
    bool linked = pic_uses_linked_transport(s->pic);
    bool bedrock = pic_uses_bedrock_interrupts(s->pic);
    uint64_t packet_value = level |
        (set ? (bedrock ? 0x100 : 0x10000) : 0);
    MemTxResult result;

    if (set) {
        s->set_requests[pin]++;
    } else {
        s->clear_requests[pin]++;
    }
    if (bedrock && (level < 7 || level > 127)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u pin %u rejected Bedrock interrupt "
                      "level 0x%x\n", s->head, pin, level);
        return false;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-pic: head %u pin %u %s request destination 0x%"
                  PRIx64 "\n", s->head, pin, set ? "set" : "clear",
                  destination);
    if (linked) {
        uint8_t packet[8];
        SGIXioSource source = {
            .widget_known = true,
            .device_known = false,
            .widget = REG(s, 0x20) & 0xf,
        };

        uint64_t word = bedrock ? level | (set ? 0x100 : 0) :
                                  level | (set ? 0x10000 : 0);

        /* A word aimed at node memory lands in the host's byte order. */
        if (pic_uses_shub_profile(s->pic) && !(address & BIT_ULL(47))) {
            stq_le_p(packet, word);
        } else {
            stq_be_p(packet, word);
        }
        result = pic_send_interrupt(s, address, packet, sizeof(packet),
                                    &source);
    } else if (!s->pic->target[widget]) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u interrupt target %x is absent\n",
                      s->head, widget);
        result = MEMTX_DECODE_ERROR;
        goto trace_result;
    } else {
        address_space_stq_be(&s->pic->endpoint[widget].as, offset,
                             level | (set ? (bedrock ?
                                              0x100 : 0x10000) : 0),
                             MEMTXATTRS_UNSPECIFIED, &result);
    }
    if (result != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u interrupt destination 0x%"
                      PRIx64 " refused write\n", s->head, destination);
    }
trace_result:
    if (trace_event_get_state_backends(TRACE_SGI_PIC_INTERRUPT_PACKET)) {
        trace_sgi_pic_interrupt_packet(
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), s->head, pin, set,
            destination, packet_value, result);
    }
    return result == MEMTX_OK;
}

static void pic_update_level_source(SGIPICHead *s, unsigned pin,
                                    bool packet_delivered)
{
    uint64_t destination = REG(s, 0x130 + pin * 8);
    unsigned level = PIC_PIN_VECTOR(destination);
    unsigned pi_index = (destination & (UINT64_C(1) << 21)) ? 1 : 0;
    bool active = packet_delivered && (s->pins & (1U << pin)) &&
                  (REG(s, 0x108) & (1U << pin)) &&
                  level >= 7 && level <= 127;
    unsigned source = s->pic->level_source_base +
                      s->head * PIC_PIN_COUNT + pin;

    if (!pic_uses_runtime_profile(s->pic)) {
        return;
    }
    for (unsigned pi = 0; pi < ARRAY_SIZE(s->pic->level_sink); pi++) {
        Object *sink = s->pic->level_sink[pi];

        if (sink) {
            SGI_PIC_LEVEL_SINK_GET_CLASS(sink)->set_level_source(
                sink, source, level, active && pi == pi_index);
        }
    }
}

static bool pic_force_register(hwaddr addr)
{
    return addr >= 0x180 && addr <= 0x1f8 && !(addr & 7);
}

/*
 * Force-always (0x180 + 8n) and force-with-pin (0x1c0 + 8n) send pin n's
 * packet without an edge; with-pin only while the input is high.
 */
static void pic_force_send(SGIPICHead *s, unsigned pin, bool with_pin)
{
    /* The SHub profile covers force-always only (an approximation). */
    bool ignore_enable = pic_uses_shub_profile(s->pic) && !with_pin;

    if (!ignore_enable && !(REG(s, 0x108) & BIT(pin))) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-pic: head %u force of disabled pin %u sends"
                      " nothing\n", s->head, pin);
        return;
    }
    if (with_pin && !(s->pins & BIT(pin))) {
        return;
    }
    pic_update_level_source(s, pin, pic_packet(s, pin, true));
}

/* A forced packet lands after a flight time, not in the same instruction. */
static void pic_force_timer(void *opaque)
{
    SGIPICHead *s = opaque;
    uint8_t always = s->force_always_due;
    uint8_t with_pin = s->force_pin_due;

    s->force_always_due = 0;
    s->force_pin_due = 0;
    for (unsigned pin = 0; pin < PIC_PIN_COUNT; pin++) {
        if (always & BIT(pin)) {
            pic_force_send(s, pin, false);
        }
        if (with_pin & BIT(pin)) {
            pic_force_send(s, pin, true);
        }
    }
}

static void pic_force(SGIPICHead *s, hwaddr addr)
{
    unsigned pin = (addr - 0x180) / 8 % PIC_PIN_COUNT;
    bool with_pin = addr >= 0x1c0;

    if (!pic_uses_shub_profile(s->pic)) {
        pic_force_send(s, pin, with_pin);
        return;
    }
    if (with_pin) {
        s->force_pin_due |= BIT(pin);
    } else {
        s->force_always_due |= BIT(pin);
    }
    s->force_expire_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                         PIC_FORCE_DELAY_NS;
    timer_mod(s->force_timer, s->force_expire_ns);
}

static uint32_t pic_config_address(SGIPICHead *s, hwaddr addr, unsigned size)
{
    unsigned bus = 0;
    unsigned dev;
    unsigned fn = (addr >> 8) & 7;

    if (addr < 0x28000) {
        dev = (addr - 0x20000) >> 12;
    } else {
        bus = (REG(s, 0xc8) >> 16) & 0xff;
        dev = (REG(s, 0xc8) >> 11) & 0x1f;
    }
    return (bus << 16) | (PCI_DEVFN(dev, fn) << 8) |
           ((addr & 0xff) ^ (4 - size));
}

/*
 * An unclaimed configuration read: no device answers the cycle, so the
 * requester sees the failure of a PCI master timeout. Error view bit 11
 * records it whatever the enable, and status bit 11 only while enable bit
 * 11 is set. The empty-slot rule is inferred, not established.
 *
 * Unknown and not modelled: the PCI-X master-timeout bit (34), whether a
 * write of bit 0 to the reset register is a PCI-group clear, and the
 * error interrupt the enabled bit reports to the host.
 *
 * Left to the Bedrock contract: what the failed load records in the
 * processor interface. The access fails here, and this device records
 * nothing on Bedrock's behalf.
 */
static void pic_config_master_timeout(SGIPICHead *s)
{
    REG(s, 0x170) |= PIC_INT_PCI_MASTER_TIMEOUT;
    if (REG(s, 0x108) & PIC_INT_PCI_MASTER_TIMEOUT) {
        REG(s, 0x100) |= PIC_INT_PCI_MASTER_TIMEOUT;
    }
}

static MemTxResult pic_read_result(SGIPICHead *s, hwaddr addr, unsigned size,
                                   uint64_t *out)
{
    uint32_t cfg;

    if (pic_short_window(addr, &(unsigned){ 0 }, &(hwaddr){ 0 },
                         &(hwaddr){ 0 })) {
        *out = pic_short_read(s, addr, size, false);
        return MEMTX_OK;
    }

    if (addr == 0 && size == 8) {
        uint64_t value = pic_widget_identity(s);

        trace_sgi_pic_head_reg_read(s->head, addr, size, value);
        *out = value;
        return MEMTX_OK;
    }
    if (addr == 4 && size == 4) {
        uint64_t value = pic_widget_identity(s);

        trace_sgi_pic_head_reg_read(s->head, addr, size, (uint32_t)value);
        *out = value;
        return MEMTX_OK;
    }
    if (addr >= 0x20000 && addr < 0x29000 && size <= 4) {
        uint64_t value;

        cfg = pic_config_address(s, addr, size);
        if (!pci_find_device(PCI_HOST_BRIDGE(s)->bus, cfg >> 16,
                             (cfg >> 8) & 0xff)) {
            /*
             * Device 0 is unclaimed too: what PIC returns there is
             * unknown, so the reserved window is an approximation that
             * answers like an empty slot. A value seen without the failure is all ones.
             */
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-pic: head %u configuration miss at 0x%"
                          HWADDR_PRIx "\n", s->head, addr);
            pic_config_master_timeout(s);
            *out = MAKE_64BIT_MASK(0, size * 8);
            trace_sgi_pic_head_reg_read(s->head, addr, size, *out);
            if (pic_uses_shub_profile(s->pic)) {
                qemu_log_mask(LOG_UNIMP,
                              "sgi-pic: an unclaimed configuration read "
                              "returns all ones (approximation)\n");
                return MEMTX_OK;
            }
            return MEMTX_ERROR;
        }
        value = pci_data_read(PCI_HOST_BRIDGE(s)->bus, cfg, size);
        trace_sgi_pic_head_reg_read(s->head, addr, size, value);
        *out = value;
        return MEMTX_OK;
    }
    if (size == 8 && !(addr & 7) && pic_defined(addr) &&
        addr < sizeof(s->reg)) {
        if ((addr == 0x28 || addr == 0x30 || addr == 0x38) &&
            !pic_has_prom_registers(s->pic)) {
            pic_unsupported(s, addr, size, 0, false);
            *out = 0;
            return MEMTX_OK;
        }
        uint64_t value = REG(s, addr);

        trace_sgi_pic_head_reg_read(s->head, addr, size, value);
        *out = value;
        return MEMTX_OK;
    }
    if (size == 8 && !(addr & 7) && pic_dma_reg(s, addr)) {
        *out = *pic_dma_reg(s, addr);
        trace_sgi_pic_head_reg_read(s->head, addr, size, *out);
        return MEMTX_OK;
    }
    if (size == 8 && !(addr & 7) && addr >= 0x18000 && addr < 0x19800) {
        unsigned bank = (addr - 0x18000) / 0x800;
        unsigned index = ((addr - 0x18000) % 0x800) / 8;

        uint64_t value = s->req[bank][index];

        trace_sgi_pic_head_reg_read(s->head, addr, size, value);
        *out = value;
        return MEMTX_OK;
    }
    pic_unsupported(s, addr, size, 0, false);
    *out = 0;
    return MEMTX_OK;
}

static void pic_write_internal(SGIPICHead *s, hwaddr addr, uint64_t value,
                               unsigned size, bool trace)
{
    uint32_t cfg;
    uint64_t requested_value = value;

    if (pic_short_window(addr, &(unsigned){ 0 }, &(hwaddr){ 0 },
                         &(hwaddr){ 0 })) {
        pic_short_write(s, addr, value, size, false);
        return;
    }

    if (addr >= 0x20000 && addr < 0x29000 && size <= 4) {
        cfg = pic_config_address(s, addr, size);
        if (!pci_find_device(PCI_HOST_BRIDGE(s)->bus, cfg >> 16,
                             (cfg >> 8) & 0xff)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-pic: head %u configuration write miss at 0x%"
                          HWADDR_PRIx "\n", s->head, addr);
        }
        pci_data_write(PCI_HOST_BRIDGE(s)->bus, cfg, value, size);
        trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        return;
    }
    if (size != 8 || (addr & 7)) {
        pic_unsupported(s, addr, size, value, true);
        return;
    }
    if (pic_dma_reg(s, addr)) {
        *pic_dma_reg(s, addr) = value;
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    }
    if (addr >= 0x18000 && addr < 0x19800) {
        unsigned bank = (addr - 0x18000) / 0x800;
        unsigned index = ((addr - 0x18000) % 0x800) / 8;

        s->req[bank][index] = value;
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    }
    if (pic_force_register(addr)) {
        pic_force(s, addr);
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    }
    if (!pic_defined(addr) || addr >= sizeof(s->reg)) {
        pic_unsupported(s, addr, size, value, true);
        return;
    }
    if ((addr == 0x28 || addr == 0x30 || addr == 0x38) &&
        !pic_has_prom_registers(s->pic)) {
        pic_unsupported(s, addr, size, value, true);
        return;
    }
    switch (addr) {
    case 0x00:
    case 0x50:
    case 0x100:
    case 0x170:
        pic_unsupported(s, addr, size, value, true);
        return;
    case 0x20:
        if (pic_has_reset_values(s->pic) &&
            (value & ~pic_widget_control_mask(s->pic))) {
            pic_unsupported(s, addr, size, value, true);
            value &= pic_widget_control_mask(s->pic);
        } else if (!pic_has_reset_values(s->pic) && (value & ~0xfULL)) {
            pic_unsupported(s, addr, size, value, true);
            value &= 0xf;
        }
        REG(s, addr) = value;
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    case 0x80: {
        /* Experimental software mask; other hardware fields are unknown. */
        const uint64_t supported = 0x1ffff | (0xfULL << 20);

        if (pic_stores_dir_map_fields(s->pic) && (value & ~supported)) {
            pic_unsupported(s, addr, size, value, true);
            value &= supported;
        }
        REG(s, addr) = value;
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    }
    case 0x108: {
        uint64_t newly_enabled = value & ~REG(s, 0x108);
        unsigned pin;

        REG(s, 0x108) = value;
        for (pin = 0; pin < PIC_PIN_COUNT; pin++) {
            if ((newly_enabled & REG(s, 0x100) & s->pins) & (1U << pin)) {
                bool delivered = pic_packet(s, pin, true);

                pic_update_level_source(s, pin, delivered);
            } else if (!(value & (1U << pin))) {
                pic_update_level_source(s, pin, false);
            }
        }
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    }
    case 0x110:
        /*
         * One bit at a time, not Bridge's group strobes. Any write also
         * clears the error view. Bit 0 and
         * bit 6 have no field here: whether bit 0 is a PCI-group clear is
         * unknown, so a 0x41 write clears the view and leaves the rest.
         */
        REG(s, 0x170) = 0;
        REG(s, 0x100) &= ~value;
        REG(s, 0x100) |= s->pins;
        for (unsigned pin = 0; pin < PIC_PIN_COUNT; pin++) {
            if ((value & s->pins & REG(s, 0x108)) & (1U << pin)) {
                bool delivered = pic_packet(s, pin, true);

                pic_update_level_source(s, pin, delivered);
            }
        }
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    case 0x120:
        pic_unsupported(s, addr, size, value, true);
        REG(s, addr) = value;
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    default:
        if (pic_has_reset_values(s->pic) &&
            addr >= 0x200 && addr <= 0x218 &&
            (value & ~UINT64_C(0x18583fff))) {
            pic_unsupported(s, addr, size, value, true);
            value &= UINT64_C(0x18583fff);
        } else if (!pic_has_reset_values(s->pic) && addr >= 0x200 &&
                   addr <= 0x218 &&
                   (value & ~((1U << 19) | (1U << 20) | (1U << 13) |
                              (1U << 12) | (1U << 22) | 0xfff))) {
            pic_unsupported(s, addr, size, value, true);
            value &= (1U << 19) | (1U << 20) | (1U << 13) |
                     (1U << 12) | (1U << 22) | 0xfff;
        }
        REG(s, addr) = value;
        if (addr >= 0x130 && addr <= 0x168) {
            pic_update_level_source(s, (addr - 0x130) / 8, false);
        }
        if (trace) {
            trace_sgi_pic_head_reg_write(s->head, addr, size, requested_value);
        }
        return;
    }
}

static void pic_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    pic_write_internal(opaque, addr, value, size, true);
}

static bool pic_cpu_word_slot(SGIPICHead *s, hwaddr addr, hwaddr *slot)
{
    if ((addr & 7) != 4) {
        return false;
    }

    *slot = addr - 4;
    if ((*slot == 0x28 || *slot == 0x30 || *slot == 0x38) &&
        !pic_has_prom_registers(s->pic)) {
        return false;
    }
    if (*slot >= 0x18000 && *slot < 0x19800) {
        return true;
    }
    return pic_defined(*slot) && *slot < sizeof(s->reg);
}

static uint64_t pic_cpu_word_read(SGIPICHead *s, hwaddr addr)
{
    hwaddr slot;

    if (!pic_cpu_word_slot(s, addr, &slot) || slot == 0x50) {
        pic_unsupported(s, addr, 4, 0, false);
        return 0;
    }
    if (slot == 0) {
        uint64_t value = pic_widget_identity(s);

        trace_sgi_pic_head_reg_read(s->head, addr, 4, (uint32_t)value);
        return value;
    }
    if (slot >= 0x18000) {
        unsigned bank = (slot - 0x18000) / 0x800;
        unsigned index = ((slot - 0x18000) % 0x800) / 8;

        uint64_t value = s->req[bank][index];

        trace_sgi_pic_head_reg_read(s->head, addr, 4, (uint32_t)value);
        return value;
    }
    uint64_t value = REG(s, slot);

    trace_sgi_pic_head_reg_read(s->head, addr, 4, (uint32_t)value);
    return value;
}

static void pic_cpu_word_write(SGIPICHead *s, hwaddr addr, uint32_t value)
{
    hwaddr slot;
    uint64_t merged;

    if (pic_force_register(addr - 4)) {
        pic_force(s, addr - 4);
        trace_sgi_pic_head_reg_write(s->head, addr, 4, value);
        return;
    }
    if (!pic_cpu_word_slot(s, addr, &slot) || slot == 0 ||
        slot == 0x50 || slot == 0x100 || slot == 0x120 || slot == 0x170) {
        pic_unsupported(s, addr, 4, value, true);
        return;
    }
    if (slot >= 0x18000) {
        unsigned bank = (slot - 0x18000) / 0x800;
        unsigned index = ((slot - 0x18000) % 0x800) / 8;

        s->req[bank][index] =
            (s->req[bank][index] & UINT64_C(0xffffffff00000000)) | value;
        trace_sgi_pic_head_reg_write(s->head, addr, 4, value);
        return;
    }
    if (slot == 0x110) {
        pic_write_internal(s, slot, value, 8, false);
        trace_sgi_pic_head_reg_write(s->head, addr, 4, value);
        return;
    }
    merged = (REG(s, slot) & UINT64_C(0xffffffff00000000)) | value;
    pic_write_internal(s, slot, merged, 8, false);
    trace_sgi_pic_head_reg_write(s->head, addr, 4, value);
}

static MemTxResult pic_read_attrs(void *opaque, hwaddr addr, uint64_t *value,
                                  unsigned size, MemTxAttrs attrs)
{
    return pic_read_result(opaque, addr, size, value);
}

static const MemoryRegionOps pic_ops = {
    .read_with_attrs = pic_read_attrs,
    .write = pic_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .valid.accepts = pic_access_valid,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
    .impl.unaligned = true,
};

static bool pic_cpu_access_valid(void *opaque, hwaddr addr, unsigned size,
                                 bool is_write, MemTxAttrs attrs)
{
    unsigned window;
    hwaddr offset, window_size;

    if (addr < 2 * PIC_HEAD_OFFSET &&
        pic_short_window(addr % PIC_HEAD_OFFSET, &window, &offset,
                         &window_size)) {
        return true;
    }
    (void)window;
    (void)offset;
    (void)window_size;
    return !(addr & (size - 1));
}

/* The processor view of a big-endian system. */
static MemTxResult pic_cpu_read_be(void *opaque, hwaddr addr, uint64_t *value,
                                   unsigned size, MemTxAttrs attrs)
{
    SGIPICState *s = opaque;
    SGIPICHead *head;

    if (addr >= 2 * PIC_HEAD_OFFSET) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: short-window guard read at 0x%" HWADDR_PRIx
                      " refused for %u bytes\n", addr, size);
        *value = 0;
        return MEMTX_OK;
    }
    head = &s->head[addr / PIC_HEAD_OFFSET];
    addr %= PIC_HEAD_OFFSET;
    if (pic_corrects_cpu_pio_lanes(s) &&
        pic_short_window(addr, &(unsigned){ 0 }, &(hwaddr){ 0 },
                         &(hwaddr){ 0 })) {
        *value = pic_short_read(head, addr, size, true);
        return MEMTX_OK;
    }
    if (pic_has_cpu_word_view(s) && addr >= 0x20000 && addr < 0x29000 &&
        size <= 4) {
        return pic_read_result(head, addr, size, value);
    }
    if (pic_has_cpu_word_view(s) && size == 4 && (addr & 7) == 4 &&
        !pic_short_window(addr, &(unsigned){ 0 }, &(hwaddr){ 0 },
                          &(hwaddr){ 0 })) {
        *value = pic_cpu_word_read(head, addr);
        return MEMTX_OK;
    }
    return pic_read_result(head, addr, size, value);
}

static bool pic_error_destination(SGIPICHead *head, hwaddr *address);

static void pic_cpu_write_be(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    SGIPICState *s = opaque;
    SGIPICHead *head;

    if (addr >= 2 * PIC_HEAD_OFFSET) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: short-window guard write at 0x%" HWADDR_PRIx
                      " refused for %u bytes\n", addr, size);
        return;
    }
    head = &s->head[addr / PIC_HEAD_OFFSET];
    addr %= PIC_HEAD_OFFSET;
    if (pic_has_prom_registers(s) && addr == 0x7c && size == 4) {
        const uint64_t invalid_address = UINT64_C(1) << 24;

        REG(head, 0x100) |= invalid_address;
        if (REG(head, 0x108) & invalid_address) {
            hwaddr destination;
            SGIXioSource source = {
                .widget_known = true,
                .device_known = false,
                .widget = REG(head, 0x20) & 0xf,
            };
            uint8_t packet[8];
            uint64_t number = REG(head, 0x128);

            if (number > 0x7f) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "sgi-pic: head %u refused error interrupt"
                              " number 0x%" PRIx64 "\n",
                              head->head, number);
            } else if (pic_error_destination(head, &destination)) {
                MemTxResult result;

                stq_be_p(packet, number | SGI_XIO_INTERRUPT_SET);
                result = pic_send_interrupt(head, destination, packet,
                                            sizeof(packet), &source);
                if (trace_event_get_state_backends(
                        TRACE_SGI_PIC_INTERRUPT_PACKET)) {
                    /* Pin count marks the separate widget error source. */
                    trace_sgi_pic_interrupt_packet(
                        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), head->head,
                        PIC_PIN_COUNT, true, destination,
                        number | SGI_XIO_INTERRUPT_SET, result);
                }
                if (result != MEMTX_OK) {
                    qemu_log_mask(LOG_GUEST_ERROR,
                                  "sgi-pic: head %u error destination 0x%"
                                  PRIx64 " refused write\n",
                                  head->head, destination);
                }
            }
        }
        trace_sgi_pic_head_reg_write(head->head, addr, size, value);
        return;
    }
    if (pic_corrects_cpu_pio_lanes(s) &&
        pic_short_window(addr, &(unsigned){ 0 }, &(hwaddr){ 0 },
                         &(hwaddr){ 0 })) {
        pic_short_write(head, addr, value, size, true);
        return;
    }
    if (pic_has_cpu_word_view(s) && addr >= 0x20000 && addr < 0x29000 &&
        size <= 4) {
        pic_write(head, addr, value, size);
        return;
    }
    if (pic_has_cpu_word_view(s) && size == 4 && (addr & 7) == 4 &&
        !pic_short_window(addr, &(unsigned){ 0 }, &(hwaddr){ 0 },
                          &(hwaddr){ 0 })) {
        pic_cpu_word_write(head, addr, value);
        return;
    }
    pic_write(head, addr, value, size);
}

static bool pic_error_destination(SGIPICHead *head, hwaddr *address)
{
    uint64_t upper = REG(head, 0x30);
    uint64_t upper_addr = upper & 0xffff;
    uint64_t lower = REG(head, 0x38);
    uint64_t lower_hi = (lower >> 32) & 0xffff;

    if (upper >> 32) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u error destination upper 0x%016"
                      PRIx64 " has unsupported high bits\n",
                      head->head, upper);
        return false;
    }
    /* Bits 51:48 are the target widget; routing uses the address alone. */
    if (lower >> 52) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u error destination lower 0x%016"
                      PRIx64 " has reserved high bits\n", head->head, lower);
        return false;
    }
    if (upper_addr && lower_hi && upper_addr != lower_hi) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u error destination has conflicting"
                      " address fields upper=0x%04" PRIx64
                      " lower=0x%016" PRIx64 "\n",
                      head->head, upper_addr, lower);
        return false;
    }
    *address = lower_hi ? lower & (BIT_ULL(48) - 1) :
                          (upper_addr << 32) | (uint32_t)lower;
    if (!*address) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-pic: head %u error destination is zero\n",
                      head->head);
        return false;
    }
    return true;
}

/*
 * Map a little-endian access onto the big-endian rules. A 32-bit access at +0
 * is the word view and +4 keeps answering, as on the XBridge.
 */
static void pic_cpu_le_map(hwaddr *addr, unsigned size)
{
    hwaddr offset = *addr % PIC_HEAD_OFFSET;

    if (offset >= 0x20000 && offset < 0x29000 && size <= 4) {
        *addr ^= 4 - size;
    } else if (size == 4 && !(offset & 4) &&
               !pic_short_window(offset, &(unsigned){ 0 }, &(hwaddr){ 0 },
                                 &(hwaddr){ 0 })) {
        *addr += 4;
    }
}

static bool pic_cpu_le_access(SGIPICState *s, hwaddr addr)
{
    return addr < 2 * PIC_HEAD_OFFSET &&
           pic_cpu_little_endian(&s->head[addr / PIC_HEAD_OFFSET]);
}

static MemTxResult pic_cpu_read(void *opaque, hwaddr addr, uint64_t *value,
                                unsigned size, MemTxAttrs attrs)
{
    MemTxResult result;

    if (!pic_cpu_le_access(opaque, addr)) {
        return pic_cpu_read_be(opaque, addr, value, size, attrs);
    }
    pic_cpu_le_map(&addr, size);
    result = pic_cpu_read_be(opaque, addr, value, size, attrs);
    *value = pic_le_view(*value, size);
    return result;
}

static void pic_cpu_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size)
{
    if (!pic_cpu_le_access(opaque, addr)) {
        pic_cpu_write_be(opaque, addr, value, size);
        return;
    }
    pic_cpu_le_map(&addr, size);
    pic_cpu_write_be(opaque, addr, pic_le_view(value, size), size);
}

static const MemoryRegionOps pic_cpu_ops = {
    .read_with_attrs = pic_cpu_read,
    .write = pic_cpu_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .valid.accepts = pic_cpu_access_valid,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
    .impl.unaligned = true,
};

static int pic_map_irq(PCIDevice *dev, int pin)
{
    unsigned slot = PCI_SLOT(dev->devfn);

    return slot >= 1 && slot <= PIC_INTERNAL_SLOTS ?
           slot * 4 + pin : 32;
}

static void pic_pci_irq(void *opaque, int line, int level)
{
    SGIPICHead *s = opaque;

    if (line >= 0 && line < 32) {
        if (trace_event_get_state_backends(TRACE_SGI_PIC_PCI_IRQ)) {
            trace_sgi_pic_pci_irq(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                  s->head, line, level);
        }
        if (level && !qemu_irq_is_connected(s->pci_irq[line])) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-pic: head %u PCI interrupt source %d has"
                          " no board wiring\n", s->head, line);
        }
        qemu_set_irq(s->pci_irq[line], level);
    }
}

static void pic_set_pin(void *opaque, int pin, int level)
{
    SGIPICHead *s = opaque;
    unsigned bit = 1U << pin;
    bool was_high = s->pins & bit;

    s->pins = (s->pins & ~bit) | (level ? bit : 0);
    if (!level) {
        pic_update_level_source(s, pin, false);
    }
    if (trace_event_get_state_backends(TRACE_SGI_PIC_PIN)) {
        trace_sgi_pic_pin(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), s->head,
                          pin, level, s->pins);
    }
    if (level && !was_high) {
        REG(s, 0x100) |= bit;
    }
    if (!was_high && level && (REG(s, 0x108) & bit)) {
        bool delivered = pic_packet(s, pin, true);

        pic_update_level_source(s, pin, delivered);
    }
    if (was_high && !level && (REG(s, 0x118) & bit)) {
        pic_packet(s, pin, false);
    }
}

static void pic_head_reset_hold(Object *obj, ResetType type)
{
    SGIPICHead *s = SGI_PIC_HEAD(obj);

    memset(s->reg, 0, sizeof(s->reg));
    memset(s->req, 0, sizeof(s->req));
    s->pins = 0;
    s->force_always_due = 0;
    s->force_pin_due = 0;
    timer_del(s->force_timer);
    memset(s->ate, 0, sizeof(s->ate));
    memset(s->dma_regs, 0, sizeof(s->dma_regs));
    for (unsigned pin = 0; pin < PIC_PIN_COUNT; pin++) {
        pic_update_level_source(s, pin, false);
    }
    s->unsupported_logs = 0;
    bitmap_zero(s->unsupported_seen, PIC_SEEN_WORDS);
    memset(s->set_requests, 0, sizeof(s->set_requests));
    memset(s->clear_requests, 0, sizeof(s->clear_requests));
    REG(s, 0x00) = pic_widget_identity(s);
    if (pic_has_reset_values(s->pic)) {
        static const uint32_t device_reset[] = {
            0x18001000, 0x18001002, 0x18001004, 0x18001005,
        };
        unsigned i;

        REG(s, 0x28) = 0xfffff;
        REG(s, 0x20) = 0x0f00320f;
        for (i = 0; i < G_N_ELEMENTS(device_reset); i++) {
            REG(s, 0x200 + i * 8) = device_reset[i];
        }
    }
}

static void pic_head_reset_exit(Object *obj, ResetType type)
{
    SGIPICHead *s = SGI_PIC_HEAD(obj);

    s->dma_64bit = sgi_dma_placement_reset_widths(
        PCI_HOST_BRIDGE(s)->bus, s->pic->req64_slots[s->head]);
}

static bool pic_head_ate_needed(void *opaque)
{
    SGIPICHead *s = opaque;

    return pic_uses_runtime_profile(s->pic);
}

static const VMStateDescription vmstate_pic_head_ate = {
    .name = TYPE_SGI_PIC_HEAD "/ate-dma",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = pic_head_ate_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(ate, SGIPICHead, PIC_ATE_COUNT),
        VMSTATE_UINT64_ARRAY(dma_regs, SGIPICHead, 3),
        VMSTATE_END_OF_LIST()
    }
};

static bool pic_head_force_needed(void *opaque)
{
    SGIPICHead *s = opaque;

    return s->force_always_due || s->force_pin_due;
}

static int pic_head_force_post_load(void *opaque, int version_id)
{
    SGIPICHead *s = opaque;

    timer_mod(s->force_timer, s->force_expire_ns);
    return 0;
}

/* Forced packets still in flight, and when they land. */
static const VMStateDescription vmstate_pic_head_force = {
    .name = TYPE_SGI_PIC_HEAD "/force",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = pic_head_force_needed,
    .post_load = pic_head_force_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(force_always_due, SGIPICHead),
        VMSTATE_UINT8(force_pin_due, SGIPICHead),
        VMSTATE_INT64(force_expire_ns, SGIPICHead),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_pic_head = {
    .name = TYPE_SGI_PIC_HEAD,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(pins, SGIPICHead),
        VMSTATE_UINT32(unsupported_logs, SGIPICHead),
        VMSTATE_UINT32_ARRAY(set_requests, SGIPICHead, PIC_PIN_COUNT),
        VMSTATE_UINT32_ARRAY(clear_requests, SGIPICHead, PIC_PIN_COUNT),
        VMSTATE_UINT64_ARRAY(reg, SGIPICHead, PIC_REG_COUNT),
        VMSTATE_UINT64_2DARRAY(req, SGIPICHead, 3, PIC_REQ_COUNT),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_pic_head_ate,
        &vmstate_pic_head_force,
        NULL
    }
};

static void pic_head_realize(DeviceState *dev, Error **errp)
{
    SGIPICHead *s = SGI_PIC_HEAD(dev);
    const char *pic_component = object_get_canonical_path_component(
        OBJECT(s->pic));
    g_autofree char *name = NULL;
    unsigned i;

    if (!pic_component || !*pic_component) {
        error_setg(errp, "PIC head %u has no stable parent component",
                   s->head);
        return;
    }
    name = g_strdup_printf("%s-head-%u.0", pic_component, s->head);

    s->force_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pic_force_timer, s);
    qdev_init_gpio_in(dev, pic_set_pin, PIC_PIN_COUNT);
    qdev_init_gpio_out_named(dev, s->pci_irq, "pci-intx", 32);
    if (s->pic->test_fixture ||
        (qtest_enabled() && pic_uses_runtime_profile(s->pic))) {
        for (i = 0; i < PIC_PIN_COUNT; i++) {
            g_autofree char *set_name = g_strdup_printf(
                "x-test-set-requests-%u", i);
            g_autofree char *clear_name = g_strdup_printf(
                "x-test-clear-requests-%u", i);

            object_property_add_uint32_ptr(OBJECT(s), set_name,
                &s->set_requests[i], OBJ_PROP_FLAG_READ);
            object_property_add_uint32_ptr(OBJECT(s), clear_name,
                &s->clear_requests[i], OBJ_PROP_FLAG_READ);
        }
    }
    memory_region_init(&s->pci_mem, OBJECT(s), "pic.pci-mem", UINT64_MAX);
    memory_region_init(&s->pci_io, OBJECT(s), "pic.pci-io", UINT64_MAX);
    address_space_init(&s->pci_mem_as, &s->pci_mem, "pic.pci-mem");
    address_space_init(&s->pci_io_as, &s->pci_io, "pic.pci-io");
    PCI_HOST_BRIDGE(s)->bus = pci_register_root_bus(dev, name,
        pic_pci_irq, pic_map_irq, s, &s->pci_mem, &s->pci_io,
        0, 33, TYPE_PCI_BUS);
    pci_bus_set_slot_reserved_mask(PCI_HOST_BRIDGE(s)->bus,
                                   s->pic->test_fixture ? ~0x1fU : ~0x1eU);
    if (s->pic->test_fixture) {
        PCIDevice *fixture = pci_new(PCI_DEVFN(0, 0), TYPE_SGI_PIC_FIXTURE);

        qdev_prop_set_uint16(DEVICE(fixture), "fixture-id", 0x3502 + s->head);
        if (!pci_realize_and_unref(fixture, PCI_HOST_BRIDGE(s)->bus, errp)) {
            return;
        }
    }
    memory_region_init(&s->denied, OBJECT(s), "pic.denied", UINT64_MAX);
    address_space_init(&s->denied_as, &s->denied, "pic.denied");
    for (i = 0; i < G_N_ELEMENTS(s->dma); i++) {
        g_autofree char *dma_name = g_strdup_printf("pic-%u.dma-%u",
                                                    s->head, i);

        s->dma[i].head = s;
        s->dma[i].slot = i;
        memory_region_init_iommu(&s->dma[i].iommu,
                                 sizeof(s->dma[i].iommu),
                                 TYPE_SGI_PIC_IOMMU, OBJECT(s), dma_name,
                                 UINT64_MAX);
        address_space_init(&s->dma[i].as, MEMORY_REGION(&s->dma[i].iommu),
                           dma_name);
        if (pic_uses_linked_transport(s->pic)) {
            memory_region_init_io(&s->dma[i].linked, OBJECT(s),
                                  &pic_linked_ops, &s->dma[i],
                                  "pic.linked-dma", UINT64_MAX);
            s->dma[i].linked.disable_reentrancy_guard = true;
            address_space_init(&s->dma[i].linked_as, &s->dma[i].linked,
                               "pic.linked-dma");
            memory_region_init_io(&s->dma[i].linked_swap, OBJECT(s),
                                  &pic_linked_swap_ops, &s->dma[i],
                                  "pic.linked-dma-swap", UINT64_MAX);
            s->dma[i].linked_swap.disable_reentrancy_guard = true;
            address_space_init(&s->dma[i].linked_swap_as,
                               &s->dma[i].linked_swap,
                               "pic.linked-dma-swap");
            s->dma[i].linked_initialized = true;
        }
        if (pic_uses_direct64(s->pic)) {
            memory_region_init_io(&s->dma[i].direct64, OBJECT(s),
                                  &pic_direct64_ops, &s->dma[i],
                                  "pic.direct64-dma", UINT64_MAX);
            s->dma[i].direct64.disable_reentrancy_guard = true;
            address_space_init(&s->dma[i].direct64_as,
                               &s->dma[i].direct64,
                               "pic.direct64-dma");
            s->dma[i].direct64_initialized = true;
        }
    }
    pci_setup_iommu(PCI_HOST_BRIDGE(s)->bus, &pic_iommu_ops, s);
    memory_region_init_io(&s->face, OBJECT(s), &pic_ops, s,
                          "pic.face", PIC_FACE_SIZE);
}

static void pic_head_unrealize(DeviceState *dev)
{
    SGIPICHead *s = SGI_PIC_HEAD(dev);
    unsigned i;

    timer_free(s->force_timer);
    s->force_timer = NULL;

    for (i = 0; i < G_N_ELEMENTS(s->dma); i++) {
        if (s->dma[i].direct64_initialized) {
            address_space_destroy(&s->dma[i].direct64_as);
        }
        if (s->dma[i].linked_initialized) {
            address_space_destroy(&s->dma[i].linked_swap_as);
            address_space_destroy(&s->dma[i].linked_as);
        }
        address_space_destroy(&s->dma[i].as);
    }
    address_space_destroy(&s->denied_as);
    address_space_destroy(&s->pci_mem_as);
    address_space_destroy(&s->pci_io_as);
}

static void pic_head_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = pic_head_realize;
    dc->unrealize = pic_head_unrealize;
    dc->vmsd = &vmstate_pic_head;
    rc->phases.hold = pic_head_reset_hold;
    rc->phases.exit = pic_head_reset_exit;
    dc->user_creatable = false;
}

static const TypeInfo pic_head_info = {
    .name = TYPE_SGI_PIC_HEAD,
    .parent = TYPE_PCI_HOST_BRIDGE,
    .instance_size = sizeof(SGIPICHead),
    .class_init = pic_head_class_init,
};

static uint64_t pic_range_read_common(void *opaque, hwaddr addr,
                                      unsigned size, bool cpu_pio)
{
    SGIPICHead *s = opaque;
    uint8_t bytes[8] = { 0 };
    MemTxResult result;
    bool native_order;

    if (pic_cpu_pio_split8(s, addr, size, cpu_pio)) {
        uint64_t value = 0;

        if (pic_cpu_pio_transfer8(s, &s->pci_mem_as, addr, &value, false,
                                  pic_mem_swap(s)) !=
            MEMTX_OK) {
            pic_unsupported(s, 0x40000000 + addr, size, 0, false);
        }
        return value;
    }
    native_order = pic_cpu_pio_prepare(s, &s->pci_mem_as, &addr, size,
                                       cpu_pio, pic_mem_swap(s));
    result = address_space_read(&s->pci_mem_as, addr,
                                MEMTXATTRS_UNSPECIFIED, bytes, size);
    if (result != MEMTX_OK) {
        pic_unsupported(s, 0x40000000 + addr, size, 0, false);
    }
    return native_order ? ldn_be_p(bytes, size) : ldn_le_p(bytes, size);
}

static uint64_t pic_range_read(void *opaque, hwaddr addr, unsigned size)
{
    return pic_range_read_common(opaque, addr, size, false);
}

static uint64_t pic_cpu_range_read(void *opaque, hwaddr addr, unsigned size)
{
    uint64_t value = pic_range_read_common(opaque, addr, size, true);

    return pic_cpu_little_endian(opaque) ? pic_le_view(value, size) : value;
}

static void pic_range_write_common(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size, bool cpu_pio)
{
    SGIPICHead *s = opaque;
    uint8_t bytes[8];
    MemTxResult result;
    bool native_order;

    if (pic_cpu_pio_split8(s, addr, size, cpu_pio)) {
        if (pic_cpu_pio_transfer8(s, &s->pci_mem_as, addr, &value, true,
                                  pic_mem_swap(s)) !=
            MEMTX_OK) {
            pic_unsupported(s, 0x40000000 + addr, size, value, true);
        }
        return;
    }
    native_order = pic_cpu_pio_prepare(s, &s->pci_mem_as, &addr, size,
                                       cpu_pio, pic_mem_swap(s));
    native_order ? stn_be_p(bytes, size, value) :
                   stn_le_p(bytes, size, value);
    result = address_space_write(&s->pci_mem_as, addr,
                                 MEMTXATTRS_UNSPECIFIED, bytes, size);
    if (result != MEMTX_OK) {
        pic_unsupported(s, 0x40000000 + addr, size, value, true);
    }
}

static void pic_range_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    pic_range_write_common(opaque, addr, value, size, false);
}

static void pic_cpu_range_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    if (pic_cpu_little_endian(opaque)) {
        value = pic_le_view(value, size);
    }
    pic_range_write_common(opaque, addr, value, size, true);
}

static const MemoryRegionOps pic_range_ops = {
    .read = pic_range_read,
    .write = pic_range_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

static const MemoryRegionOps pic_cpu_range_ops = {
    .read = pic_cpu_range_read,
    .write = pic_cpu_range_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

static MemoryRegion *pic_pxbow_routed_widget(SGIPICState *s,
                                             unsigned int widget,
                                             Error **errp);

/*
 * Index 0 is the PIC's own widget. A middle PIC built as an enclosure
 * crossbar also answers for its crossbar's ports, 8 to 15, other than its
 * own heads' port: the host's view of each widget number through the host
 * port, and the packet ingress a widget linked at that port sends into.
 */
static bool pic_xio_crossbar_port(SGIPICState *s, unsigned int index)
{
    return s->enclosure_crossbar && index >= SGI_XBOW_FIRST_WIDGET &&
           index < SGI_XBOW_WIDGETS && index != s->pxbow_pic_widget;
}

static const char *pic_xio_describe(Object *port, unsigned int index)
{
    SGIPICState *s = SGI_PIC(port);

    if (pic_xio_crossbar_port(s, index)) {
        return index == s->pxbow_host_widget ?
            "the PIC enclosure crossbar's host port" :
            "a PIC enclosure crossbar port";
    }
    return "a PIC widget";
}

static MemoryRegion *pic_xio_cpu_face(Object *port, unsigned int index)
{
    SGIPICState *s = SGI_PIC(port);

    if (pic_xio_crossbar_port(s, index)) {
        return sgi_xbow_ingress(&s->pxbow, index);
    }
    return index == 0 ? &s->cpu_widget : NULL;
}

static MemoryRegion *pic_xio_packet_face(Object *port, unsigned int index)
{
    SGIPICState *s = SGI_PIC(port);

    if (pic_xio_crossbar_port(s, index)) {
        return sgi_xbow_packet_ingress(&s->pxbow, index);
    }
    return index == 0 ? &s->widget : NULL;
}

static bool pic_xio_switched(Object *port, unsigned int index)
{
    return pic_xio_crossbar_port(SGI_PIC(port), index);
}

/*
 * Enclosure mode joins no typed peer. An outer PIC takes the crossbar
 * port it is linked to as its outbound ingress and its port number as
 * the source its packets carry. The middle PIC's host port keeps the
 * cabled Bedrock for the host face, and every other crossbar port is
 * the crossbar's own.
 */
static bool pic_xio_enclosure_connect(SGIPICState *s, unsigned int index,
                                      const SGIXioPeer *peer, Error **errp)
{
    if (index == 0) {
        if (DEVICE(s)->realized || s->enclosure_crossbar ||
            s->enclosure_ingress || !peer->switched || !peer->packet_face ||
            peer->index < SGI_XBOW_FIRST_WIDGET ||
            peer->index >= SGI_XBOW_WIDGETS) {
            error_setg(errp, "a PIC in an enclosure takes one crossbar port "
                       "before it realizes");
            return false;
        }
        s->enclosure_ingress = peer->packet_face;
        s->enclosure_port = peer->index;
        return true;
    }
    if (!pic_xio_crossbar_port(s, index)) {
        error_setg(errp, "the PIC enclosure crossbar has no port 0x%x to link",
                   index);
        return false;
    }
    if (index == s->pxbow_host_widget ||
        (s->host[1].enabled && index == PIC_HOST_B_WIDGET)) {
        SGIPICHostPort *host = &s->host[index != s->pxbow_host_widget];

        if (DEVICE(s)->realized || host->connected || peer->switched ||
            !peer->port) {
            error_setg(errp, "the PIC enclosure crossbar takes one host "
                       "per host port before it realizes");
            return false;
        }
        host->peer = *peer;
        host->connected = true;
        return true;
    }
    return sgi_xio_port_connect(OBJECT(&s->pxbow), index, peer, errp);
}

static bool pic_xio_connect(Object *port, unsigned int index,
                            const SGIXioPeer *peer, Error **errp)
{
    SGIPICState *s = SGI_PIC(port);
    SGIXioPortClass *pc;

    if (pic_in_enclosure(s)) {
        return pic_xio_enclosure_connect(s, index, peer, errp);
    }
    if (index || DEVICE(s)->realized ||
        !pic_uses_linked_transport(s) || s->peer_connected ||
        !peer->port || !peer->packet_face) {
        error_setg(errp, "PIC linked transport needs one typed peer before "
                   "realization");
        return false;
    }
    pc = SGI_XIO_PORT_GET_CLASS(peer->port);
    if (!pc->packet_rw) {
        error_setg(errp, "PIC linked transport peer has no typed receiver");
        return false;
    }
    s->peer = *peer;
    s->peer_connected = true;
    return true;
}

static MemTxResult pic_xio_packet_rw(Object *port, unsigned int index,
                                     hwaddr address, void *buffer,
                                     size_t size, bool write,
                                     const SGIXioSource *source,
                                     SGIXioPacketAttrs packet_attrs)
{
    SGIPICState *s = SGI_PIC(port);

    if (index || !pic_uses_linked_transport(s) ||
        !s->widget_as_initialized) {
        return MEMTX_DECODE_ERROR;
    }
    return write ? address_space_write(&s->widget_as, address,
                                       MEMTXATTRS_UNSPECIFIED, buffer, size) :
                   address_space_read(&s->widget_as, address,
                                      MEMTXATTRS_UNSPECIFIED, buffer, size);
}

MemoryRegion *sgi_pic_widget(SGIPICState *s)
{
    return &s->widget;
}

PCIBus *sgi_pic_pci_bus(SGIPICState *s, unsigned head)
{
    g_assert(head < 2);
    return PCI_HOST_BRIDGE(&s->head[head])->bus;
}

DeviceState *sgi_pic_head_device(SGIPICState *s, unsigned head)
{
    g_assert(head < 2);
    return DEVICE(&s->head[head]);
}

static MemoryRegion *pic_pxbow_routed_widget(SGIPICState *s,
                                             unsigned int widget,
                                             Error **errp)
{
    unsigned int first = s->enclosure_crossbar ? 1 : SGI_XBOW_FIRST_WIDGET;

    if (!s->pxbow_enabled || widget < first || widget >= SGI_XBOW_WIDGETS) {
        error_setg(errp, "PIC PXBOW route requires an enabled link widget");
        return NULL;
    }
    if (!(s->pxbow_routed_widgets_initialized & BIT(widget))) {
        g_autofree char *name =
            g_strdup_printf("pic.pxbow-routed-widget%u", widget);

        memory_region_init_alias(
            &s->pxbow_routed_widgets[widget], OBJECT(s), name,
            sgi_xbow_ingress(&s->pxbow, s->pxbow_host_widget),
            (uint64_t)widget * s->pxbow.span, PIC_WIDGET_SIZE);
        s->pxbow_routed_widgets_initialized |= BIT(widget);
    }
    return &s->pxbow_routed_widgets[widget];
}

bool sgi_pic_enable_pxbow_experiment(SGIPICState *s, uint64_t span,
                                     Error **errp)
{
    uint16_t widgets;

    if (DEVICE(s)->realized || s->pxbow_enabled ||
        !pic_uses_runtime_profile(s)) {
        error_setg(errp, "PIC PXBOW composition requires an unused runtime "
                   "profile before realization");
        return false;
    }
    if (s->pxbow_host_widget < SGI_XBOW_FIRST_WIDGET ||
        s->pxbow_host_widget >= SGI_XBOW_WIDGETS ||
        s->pxbow_pic_widget < SGI_XBOW_FIRST_WIDGET ||
        s->pxbow_pic_widget >= SGI_XBOW_WIDGETS ||
        s->pxbow_host_widget == s->pxbow_pic_widget ||
        s->pxbow_revision > 0xf || span < PIC_WIDGET_SIZE ||
        span > SGI_XBOW_PACKET_SIZE) {
        error_setg(errp, "PIC PXBOW composition has invalid widgets, "
                   "revision, or XIO span");
        return false;
    }

    object_initialize_child(OBJECT(s), "pxbow", &s->pxbow, TYPE_SGI_XBOW);
    s->pxbow_initialized = true;
    if (!sgi_xbow_enable_status_source_field(&s->pxbow, errp)) {
        return false;
    }
    s->pxbow_status_source_field = true;
    widgets = BIT(s->pxbow_host_widget) | BIT(s->pxbow_pic_widget);
    qdev_prop_set_uint64(DEVICE(&s->pxbow), "span", span);
    qdev_prop_set_uint32(DEVICE(&s->pxbow), "revision", s->pxbow_revision);
    /*
     * Widget zero reports revision 3 on IP53-family machines, which is
     * what every real capture prints, while the reused Crossbow model keeps
     * the behaviour its revision input selects. The part stays inferred.
     */
    qdev_prop_set_int32(DEVICE(&s->pxbow), "identity-revision",
                        PIC_PXBOW_IDENTITY_REVISION);
    /*
     * The stock PROM's crossbar check stores to the two read-only error
     * address registers and expects each store to complete, with the
     * register-access error set. A real deskside Tezro passes it, which
     * establishes this for the integrated crossbar and not for the Origin
     * 2000 Crossbow.
     * Whether those addresses are implemented registers is unknown.
     */
    qdev_prop_set_bit(DEVICE(&s->pxbow), "complete-posted-error-address-writes",
                      true);
    qdev_prop_set_uint32(DEVICE(&s->pxbow), "part", 0xd100);
    qdev_prop_set_uint32(DEVICE(&s->pxbow), "manufacturer", 0);
    qdev_prop_set_uint16(DEVICE(&s->pxbow), "links-present", widgets);
    qdev_prop_set_uint16(DEVICE(&s->pxbow), "startup-links-alive", widgets);
    qdev_prop_set_uint16(DEVICE(&s->pxbow), "link-reset-restore-alive",
                         widgets);
    if (!sgi_xbow_attach_endpoint(&s->pxbow, s->pxbow_pic_widget,
                                  &s->cpu_widget, &s->widget, errp)) {
        return false;
    }

    memory_region_init_alias(
        &s->pxbow_widget_zero, OBJECT(s), "pic.pxbow-widget-zero",
        sgi_xbow_packet_ingress(&s->pxbow, s->pxbow_host_widget), 0, span);
    s->pxbow_enabled = true;
    if (!pic_pxbow_routed_widget(s, s->pxbow_pic_widget, errp)) {
        s->pxbow_enabled = false;
        return false;
    }
    return true;
}

/*
 * Put @s on @owner's crossbar at link @widget, live from reset. The
 * crossbar at widget 0 is one per node, so a second PIC is one more of
 * its links and its windows are reached through it. That is inferred from what
 * the PROM and the kernel read, a modelling consequence and not a claim
 * about silicon. @s keeps no crossbar of its own: whether the second
 * PIC has one is unknown.
 *
 * Approximation: only the processor's accesses go through the crossbar.
 * This PIC's interrupt and DMA packets still take the typed link to the
 * host, as the first PIC's do, where a crossbar path would return them
 * through the crossbar. Limitation: link 11 and
 * widget 0 never see that traffic, so link state, fence and credit effects
 * on it are not modelled.
 */
bool sgi_pic_join_pxbow(SGIPICState *s, SGIPICState *owner,
                        unsigned int widget, Error **errp)
{
    DeviceState *xbow;
    uint16_t links;

    if (DEVICE(s)->realized || DEVICE(owner)->realized || s == owner ||
        s->pxbow_enabled || s->crossbar_owner || !owner->pxbow_enabled ||
        owner->enclosure_crossbar || !pic_uses_runtime_profile(s) ||
        !pic_uses_runtime_profile(owner)) {
        error_setg(errp, "a PIC joins one runtime PIC's crossbar before "
                   "either realizes");
        return false;
    }
    if (widget < SGI_XBOW_FIRST_WIDGET || widget >= SGI_XBOW_WIDGETS ||
        widget == owner->pxbow_host_widget ||
        widget == owner->pxbow_pic_widget) {
        error_setg(errp, "crossbar link %u is not free for a second PIC",
                   widget);
        return false;
    }
    xbow = DEVICE(&owner->pxbow);
    if (!sgi_xbow_attach_endpoint(&owner->pxbow, widget, &s->cpu_widget,
                                  &s->widget, errp)) {
        return false;
    }
    links = object_property_get_uint(OBJECT(xbow), "links-present",
                                     &error_abort) | BIT(widget);
    qdev_prop_set_uint16(xbow, "links-present", links);
    qdev_prop_set_uint16(xbow, "startup-links-alive", links);
    qdev_prop_set_uint16(xbow, "link-reset-restore-alive", links);
    s->crossbar_owner = owner;
    s->pxbow_pic_widget = widget;
    return true;
}

/*
 * What a host port's link delivers: each packet goes to the cabled
 * host as a typed packet from the crossbar port it entered by. A
 * packet with no source attached comes from the crossbar's own widget 0,
 * whose interrupt is the only traffic written into a face directly.
 */
static MemTxResult pic_enclosure_host_rw(SGIPICHostPort *host, hwaddr addr,
                                         void *buffer, size_t size,
                                         bool write, MemTxAttrs attrs)
{
    SGIXioSource source = { .widget_known = true, .widget = 0 };

    if (!host->connected) {
        return MEMTX_DECODE_ERROR;
    }
    sgi_xio_source_from_attrs(attrs, &source);
    return sgi_xio_peer_packet_rw(&host->peer, addr, buffer, size, write,
                                  &source, (SGIXioPacketAttrs) { 0 });
}

static MemTxResult pic_enclosure_host_read(void *opaque, hwaddr addr,
                                           uint64_t *value, unsigned size,
                                           MemTxAttrs attrs)
{
    uint8_t bytes[8] = { 0 };
    MemTxResult result = pic_enclosure_host_rw(opaque, addr,
                                               bytes + 8 - size, size, false,
                                               attrs);

    *value = ldq_be_p(bytes);
    return result;
}

static MemTxResult pic_enclosure_host_write(void *opaque, hwaddr addr,
                                            uint64_t value, unsigned size,
                                            MemTxAttrs attrs)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    return pic_enclosure_host_rw(opaque, addr, bytes + 8 - size, size, true,
                                 attrs);
}

static const MemoryRegionOps pic_enclosure_host_ops = {
    .read_with_attrs = pic_enclosure_host_read,
    .write_with_attrs = pic_enclosure_host_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

bool sgi_pic_enable_enclosure_crossbar(SGIPICState *s, uint64_t span,
                                       Error **errp)
{
    uint8_t outer = BIT(12 - SGI_XBOW_FIRST_WIDGET) |
                    BIT(13 - SGI_XBOW_FIRST_WIDGET);
    uint16_t widgets;

    if (DEVICE(s)->realized || s->pxbow_enabled || !pic_in_enclosure(s)) {
        error_setg(errp, "PIC enclosure crossbar requires an unused "
                   "enclosure policy before realization");
        return false;
    }
    if (s->pxbow_host_widget != 10 || s->pxbow_pic_widget != 15 ||
        s->pxbow_revision > 0xf || span < PIC_WIDGET_SIZE ||
        span > SGI_XBOW_PACKET_SIZE) {
        error_setg(errp, "PIC enclosure crossbar takes host port 10, its "
                   "own heads at 15, a revision and an XIO span");
        return false;
    }

    object_initialize_child(OBJECT(s), "pxbow", &s->pxbow, TYPE_SGI_XBOW);
    s->pxbow_initialized = true;
    if (!sgi_xbow_enable_status_source_field(&s->pxbow, errp)) {
        return false;
    }
    s->pxbow_status_source_field = true;
    /* Single attachment: the host port, both outer PICs and our heads. */
    widgets = BIT(s->pxbow_host_widget) | BIT(s->pxbow_pic_widget) |
              (outer << SGI_XBOW_FIRST_WIDGET);
    qdev_prop_set_uint64(DEVICE(&s->pxbow), "span", span);
    qdev_prop_set_uint32(DEVICE(&s->pxbow), "revision", s->pxbow_revision);
    qdev_prop_set_uint32(DEVICE(&s->pxbow), "part", 0xd100);
    qdev_prop_set_uint32(DEVICE(&s->pxbow), "manufacturer", 0);
    qdev_prop_set_uint16(DEVICE(&s->pxbow), "links-present", widgets);
    qdev_prop_set_uint16(DEVICE(&s->pxbow), "startup-links-alive", widgets);
    qdev_prop_set_uint16(DEVICE(&s->pxbow), "link-reset-restore-alive",
                         widgets);
    if (!sgi_xbow_attach_endpoint(&s->pxbow, s->pxbow_pic_widget,
                                  &s->cpu_widget, &s->widget, errp)) {
        return false;
    }
    s->host[0].enabled = true;
    memory_region_init_io(&s->host[0].face, OBJECT(s),
                          &pic_enclosure_host_ops, &s->host[0],
                          "pic.enclosure-host",
                          SGI_XIO_WIDGETS * SGI_XIO_PACKET_SIZE);
    s->host[0].face.disable_reentrancy_guard = true;
    if (!sgi_xbow_attach_endpoint(&s->pxbow, s->pxbow_host_widget, NULL,
                                  &s->host[0].face, errp)) {
        return false;
    }
    memory_region_init_alias(
        &s->pxbow_widget_zero, OBJECT(s), "pic.pxbow-widget-zero",
        sgi_xbow_ingress(&s->pxbow, s->pxbow_host_widget), 0, span);
    s->enclosure_ingress = sgi_xbow_packet_ingress(&s->pxbow,
                                                   s->pxbow_pic_widget);
    s->enclosure_port = s->pxbow_pic_widget;
    s->enclosure_crossbar = true;
    s->pxbow_enabled = true;
    return true;
}

MemoryRegion *sgi_pic_enclosure_widget_view(SGIPICState *s,
                                            unsigned int widget,
                                            Error **errp)
{
    if (!s->enclosure_crossbar) {
        error_setg(errp, "PIC is not an enclosure crossbar");
        return NULL;
    }
    return widget ? pic_pxbow_routed_widget(s, widget, errp) :
                    &s->pxbow_widget_zero;
}

/* Host port B: the IX-brick's second XIO connector, on crossbar port 11. */
bool sgi_pic_enclosure_add_host_b(SGIPICState *s, Error **errp)
{
    SGIPICHostPort *host = &s->host[1];
    DeviceState *xbow = DEVICE(&s->pxbow);
    uint16_t links;

    if (DEVICE(s)->realized || !s->enclosure_crossbar || host->enabled) {
        error_setg(errp, "PIC enclosure host port B is added once, to an "
                   "enclosure crossbar before realization");
        return false;
    }
    memory_region_init_io(&host->face, OBJECT(s), &pic_enclosure_host_ops,
                          host, "pic.enclosure-host-b",
                          SGI_XIO_WIDGETS * SGI_XIO_PACKET_SIZE);
    host->face.disable_reentrancy_guard = true;
    if (!sgi_xbow_attach_endpoint(&s->pxbow, PIC_HOST_B_WIDGET, NULL,
                                  &host->face, errp)) {
        return false;
    }
    links = object_property_get_uint(OBJECT(xbow), "links-present",
                                     &error_abort) | BIT(PIC_HOST_B_WIDGET);
    qdev_prop_set_uint16(xbow, "links-present", links);
    qdev_prop_set_uint16(xbow, "startup-links-alive", links);
    qdev_prop_set_uint16(xbow, "link-reset-restore-alive", links);
    memory_region_init_alias(&s->host_b_widget_zero, OBJECT(s),
                             "pic.pxbow-widget-zero-b",
                             sgi_xbow_ingress(&s->pxbow, PIC_HOST_B_WIDGET),
                             0, s->pxbow.span);
    host->enabled = true;
    return true;
}

MemoryRegion *sgi_pic_enclosure_host_view(SGIPICState *s,
                                          unsigned int host_widget,
                                          unsigned int widget, Error **errp)
{
    if (host_widget == s->pxbow_host_widget) {
        return sgi_pic_enclosure_widget_view(s, widget, errp);
    }
    if (!s->enclosure_crossbar || !s->host[1].enabled ||
        host_widget != PIC_HOST_B_WIDGET || widget >= SGI_XBOW_WIDGETS) {
        error_setg(errp, "PIC enclosure has no host port 0x%x widget 0x%x",
                   host_widget, widget);
        return NULL;
    }
    if (!widget) {
        return &s->host_b_widget_zero;
    }
    if (!(s->host_b_routed_widgets_initialized & BIT(widget))) {
        g_autofree char *name =
            g_strdup_printf("pic.pxbow-routed-widget%u-b", widget);

        memory_region_init_alias(
            &s->host_b_routed_widgets[widget], OBJECT(s), name,
            sgi_xbow_ingress(&s->pxbow, PIC_HOST_B_WIDGET),
            (uint64_t)widget * s->pxbow.span, PIC_WIDGET_SIZE);
        s->host_b_routed_widgets_initialized |= BIT(widget);
    }
    return &s->host_b_routed_widgets[widget];
}

/* The Altix 350 riser's INTx rule: INTA/INTC of device d reach input d - 1. */
static void pic_wire_io9_intx(SGIPICState *pic)
{
    DeviceState *head = sgi_pic_head_device(pic, 0);

    for (unsigned input = 0; input < 8; input++) {
        unsigned dev = input < 4 ? input + 1 : input - 3;
        unsigned first = input < 4 ? 0 : 1;
        DeviceState *gate = qdev_new(TYPE_OR_IRQ);
        g_autofree char *name = g_strdup_printf("io9-intx-or[%u]", input);

        object_property_add_child(OBJECT(pic), name, OBJECT(gate));
        object_unref(OBJECT(gate));
        qdev_prop_set_uint16(gate, "num-lines", 2);
        qdev_realize(gate, NULL, &error_abort);
        qdev_connect_gpio_out(gate, 0, qdev_get_gpio_in(head, input));
        for (unsigned k = 0; k < 2; k++) {
            qdev_connect_gpio_out_named(head, "pci-intx",
                                        dev * PCI_NUM_PINS + first + 2 * k,
                                        qdev_get_gpio_in(gate, k));
        }
    }
}

PCIDevice *sgi_pic_add_io9(SGIPICState *pic, MemoryRegion *tod,
                           const uint8_t *mac, Error **errp)
{
    PCIBus *bus = sgi_pic_pci_bus(pic, 0);
    unsigned scsi = pic->io9_ethernet_first ? 4 : 3;
    unsigned ethernet = pic->io9_ethernet_first ? 3 : 4;
    PCIDevice *ioc4, *isp, *nic;
    NICInfo *nd;

    if (!qdev_is_realized(DEVICE(pic))) {
        error_setg(errp, "the IO9 goes on a realized PIC");
        return NULL;
    }
    ioc4 = pci_new(PCI_DEVFN(1, 0), TYPE_SGI_IOC4);
    qdev_prop_set_bit(DEVICE(ioc4), "attach-compat", true);
    if (tod) {
        object_property_set_link(OBJECT(ioc4), "clock", OBJECT(tod),
                                 &error_abort);
    }
    if (!pci_realize_and_unref(ioc4, bus, errp)) {
        return NULL;
    }
    isp = pci_new(PCI_DEVFN(scsi, 0), TYPE_QLOGIC_ISP12160);
    /* The EFI driver stores bit 3 and requires it to read back. */
    qdev_prop_set_bit(DEVICE(isp), "cfg1-sxp-select", true);
    if (!pci_realize_and_unref(isp, bus, errp)) {
        return NULL;
    }
    /* The NIC exists only when a "-nic" names a bcm570x. */
    if (mac && qemu_find_nic_info("bcm570x", false, NULL)) {
        nic = pci_new(PCI_DEVFN(ethernet, 0), "bcm570x");
        qdev_prop_set_string(DEVICE(nic), "model", "bcm5701");
        /* The PIC is a PCI-X bus: the driver wants the PCI-X capability. */
        qdev_prop_set_bit(DEVICE(nic), "pci-x", true);
        /* tg3 learns of link changes from the status block. */
        qdev_prop_set_bit(DEVICE(nic), "link-change-status", true);
        /* Linux's tg3 needs a power-management capability to probe. */
        qdev_prop_set_bit(DEVICE(nic), "pm-cap", true);
        nd = qemu_find_nic_info("bcm570x", true, NULL);
        if (nd && !nd->mac_generated && memcmp(nd->macaddr.a, mac, 6)) {
            error_setg(errp, "-nic mac= conflicts with the machine's "
                       "address; set the machine's mac= instead");
            object_unref(OBJECT(nic));
            return NULL;
        }
        qemu_configure_nic_device(DEVICE(nic), true, NULL);
        qdev_prop_set_macaddr(DEVICE(nic), "mac", mac);
        if (!pci_realize_and_unref(nic, bus, errp)) {
            return NULL;
        }
    }
    pic_wire_io9_intx(pic);
    return ioc4;
}

bool sgi_pic_attach_pxbow_packet_endpoint(SGIPICState *s,
                                          MemoryRegion *packet_face,
                                          Error **errp)
{
    if (!s->pxbow_enabled || DEVICE(s)->realized) {
        error_setg(errp, "PIC PXBOW packet endpoint must be attached before "
                   "PIC realization");
        return false;
    }
    return sgi_xbow_attach_endpoint(&s->pxbow, s->pxbow_host_widget, NULL,
                                    packet_face, errp);
}

MemoryRegion *sgi_pic_pxbow_widget_zero(SGIPICState *s)
{
    return s->pxbow_enabled ? &s->pxbow_widget_zero : NULL;
}

SGIXbowState *sgi_pic_pxbow(SGIPICState *s)
{
    return s->pxbow_enabled ? &s->pxbow : NULL;
}

MemoryRegion *sgi_pic_routed_widget(SGIPICState *s, unsigned int widget,
                                    Error **errp)
{
    return pic_pxbow_routed_widget(s->crossbar_owner ? s->crossbar_owner : s,
                                   widget, errp);
}

uint8_t sgi_pic_pxbow_revision(SGIPICState *s)
{
    g_assert(s->pxbow_initialized);
    return s->pxbow.revision;
}

static int pic_pre_save(void *opaque)
{
    SGIPICState *s = opaque;

    s->migration_linked = pic_uses_linked_transport(s);
    s->migration_bedrock_interrupts = pic_uses_bedrock_interrupts(s);
    s->migration_pxbow_enabled = s->pxbow_enabled;
    s->migration_pxbow_status_source_field =
        s->pxbow_status_source_field;
    s->migration_pxbow_host_widget = s->pxbow_host_widget;
    s->migration_pxbow_pic_widget = s->pxbow_pic_widget;
    s->migration_pxbow_revision = s->pxbow_revision;
    s->migration_compatibility_profile = s->compatibility_profile;
    s->migration_cpu_pio_lanes = pic_corrects_cpu_pio_lanes(s);
    s->migration_direct64_policy = pic_uses_direct64(s);
    s->migration_direct64_attribute_policy = pic_uses_direct64(s) ? 3 : 0;
    memcpy(s->migration_req64_slots, s->req64_slots,
           sizeof(s->req64_slots));
    return 0;
}

static int pic_post_load(void *opaque, int version_id)
{
    SGIPICState *s = opaque;

    if (version_id < 2) {
        /* Version 1 predates the Bedrock interrupt packet mode. */
        s->migration_bedrock_interrupts = false;
    }
    if (version_id < 3) {
        s->migration_compatibility_profile =
            SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_BEDROCK;
    }
    if (version_id < 4) {
        s->migration_pxbow_enabled = false;
        s->migration_pxbow_host_widget = 0;
        s->migration_pxbow_pic_widget = 0;
        s->migration_pxbow_revision = 0;
    }
    if (version_id < 5) {
        s->migration_pxbow_status_source_field = false;
    }
    if (version_id < 6) {
        s->migration_cpu_pio_lanes = false;
    }
    if (version_id < 7) {
        s->migration_direct64_policy = false;
    }
    if (version_id < 8) {
        s->migration_direct64_attribute_policy =
            s->migration_direct64_policy ? 1 : 0;
    }
    if (s->migration_linked != pic_uses_linked_transport(s)) {
        error_report("PIC migration transport mode does not match destination");
        return -EINVAL;
    }
    if (s->migration_bedrock_interrupts !=
        pic_uses_bedrock_interrupts(s)) {
        error_report("PIC migration interrupt mode does not match destination");
        return -EINVAL;
    }
    if (s->migration_compatibility_profile != s->compatibility_profile) {
        error_report("PIC migration compatibility profile does not match "
                     "destination");
        return -EINVAL;
    }
    if (s->migration_pxbow_enabled != s->pxbow_enabled ||
        (s->pxbow_enabled &&
         (s->migration_pxbow_host_widget != s->pxbow_host_widget ||
          s->migration_pxbow_pic_widget != s->pxbow_pic_widget ||
          s->migration_pxbow_revision != s->pxbow_revision))) {
        error_report("PIC PXBOW composition does not match destination");
        return -EINVAL;
    }
    if (s->migration_pxbow_status_source_field !=
        s->pxbow_status_source_field) {
        error_report("PIC PXBOW status source field does not match "
                     "destination");
        return -EINVAL;
    }
    if (s->migration_cpu_pio_lanes != pic_corrects_cpu_pio_lanes(s)) {
        error_report("PIC migration CPU PIO policy does not match destination");
        return -EINVAL;
    }
    if (s->migration_direct64_policy != pic_uses_direct64(s)) {
        error_report("PIC direct64 policy mismatch");
        return -EINVAL;
    }
    if (s->migration_direct64_attribute_policy !=
        (pic_uses_direct64(s) ? 3 : 0)) {
        error_report("PIC direct64 attribute policy mismatch");
        return -EINVAL;
    }
    if (version_id < 9) {
        memset(s->migration_req64_slots, 0,
               sizeof(s->migration_req64_slots));
    }
    if (memcmp(s->migration_req64_slots, s->req64_slots,
               sizeof(s->req64_slots))) {
        error_report("PIC PCI requester width policy mismatch");
        return -EINVAL;
    }
    return 0;
}

static const VMStateDescription vmstate_pic = {
    .name = TYPE_SGI_PIC,
    .version_id = 9,
    .minimum_version_id = 1,
    .pre_save = pic_pre_save,
    .post_load = pic_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(migration_linked, SGIPICState),
        VMSTATE_BOOL_V(migration_bedrock_interrupts, SGIPICState, 2),
        VMSTATE_UINT32_V(migration_compatibility_profile, SGIPICState, 3),
        VMSTATE_BOOL_V(migration_pxbow_enabled, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_host_widget, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_pic_widget, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_revision, SGIPICState, 4),
        VMSTATE_BOOL_V(migration_pxbow_status_source_field, SGIPICState, 5),
        VMSTATE_BOOL_V(migration_cpu_pio_lanes, SGIPICState, 6),
        VMSTATE_BOOL_V(migration_direct64_policy, SGIPICState, 7),
        VMSTATE_UINT32_V(migration_direct64_attribute_policy, SGIPICState, 8),
        VMSTATE_UINT8_ARRAY_V(migration_req64_slots, SGIPICState, 2, 9),
        VMSTATE_END_OF_LIST()
    }
};

static void pic_realize(DeviceState *dev, Error **errp)
{
    SGIPICState *s = SGI_PIC(dev);
    unsigned i;

    if (s->compatibility_profile ==
        SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_BEDROCK &&
        (!s->test_fixture || !qtest_enabled())) {
        error_setg(errp, "PIC revision 3 PCI device 0 identity is unresolved; "
                   "test-fixture=on is only for synthetic register tests; "
                   "pic-rev3-bedrock is only for qtest fixtures");
        return;
    }
    if (s->enclosure && !pic_uses_shub_profile(s)) {
        error_setg(errp, "PIC enclosure=on needs the SHub profile; the "
                   "enclosure profile has it built in");
        return;
    }
    if (pic_in_enclosure(s) && s->interrupt_widget != 10 &&
        s->interrupt_widget != PIC_HOST_B_WIDGET) {
        error_setg(errp, "PIC enclosure-interrupt-widget is the host hub's "
                   "widget id, 10 or 11");
        return;
    }
    if ((pic_uses_runtime_profile(s) || pic_uses_enclosure_profile(s)) &&
        s->test_fixture) {
        error_setg(errp, "PIC runtime profile cannot enable test-fixture");
        return;
    }
    if (s->migration_bedrock_interrupts && !qtest_enabled()) {
        error_setg(errp, "PIC migration test state is available only in qtest");
        return;
    }
    if (pic_in_enclosure(s)) {
        if (!s->enclosure_ingress) {
            error_setg(errp, "PIC enclosure policy requires a crossbar port "
                       "before realization");
            return;
        }
        for (i = 0; s->enclosure_crossbar && i < 2; i++) {
            if (s->host[i].enabled && !s->host[i].connected) {
                error_setg(errp, "PIC enclosure crossbar requires its host "
                           "link before realization");
                return;
            }
        }
    } else if (pic_uses_linked_transport(s) && !s->peer_connected) {
        error_setg(errp, "PIC linked transport requires a typed peer before "
                   "realization");
        return;
    }
    if (s->pxbow_enabled) {
        if (!s->pxbow_initialized) {
            error_setg(errp, "PIC PXBOW composition has no Crossbow child");
            return;
        }
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->pxbow), errp)) {
            return;
        }
    }
    if (pic_uses_linked_transport(s)) {
        object_property_add_uint64_ptr(OBJECT(s),
            "x-test-linked-packet-count", &s->linked_packet_count,
            OBJ_PROP_FLAG_READ);
        object_property_add_uint64_ptr(OBJECT(s),
            "x-test-linked-last-result", &s->last_linked_result,
            OBJ_PROP_FLAG_READ);
    }
    for (i = 0; i < G_N_ELEMENTS(s->target); i++) {
        SGIPICTarget *endpoint = &s->endpoint[i];
        g_autofree char *name = g_strdup_printf("pic.target-%x", i);

        if (pic_uses_linked_transport(s) || !s->target[i]) {
            continue;
        }
        address_space_init(&endpoint->as, s->target[i], name);
        memory_region_init_io(&endpoint->swap, OBJECT(s), &pic_swap_ops,
                              endpoint, name, UINT64_MAX);
        endpoint->swap.disable_reentrancy_guard = true;
        address_space_init(&endpoint->swap_as, &endpoint->swap, name);
    }
    for (i = 0; i < 2; i++) {
        s->head[i].head = i;
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->head[i]), errp)) {
            return;
        }
        memory_region_add_subregion(&s->widget, i * PIC_HEAD_OFFSET,
                                    &s->head[i].face);
        memory_region_init_io(&s->pci_range[i], OBJECT(s), &pic_range_ops,
                              &s->head[i], "pic.pci-range", 1ULL << 30);
        memory_region_add_subregion(&s->widget,
                                    i ? 0xc0000000 : 0x40000000,
                                    &s->pci_range[i]);
        memory_region_init_io(&s->cpu_pci_range[i], OBJECT(s),
                              &pic_cpu_range_ops, &s->head[i],
                              "pic.cpu-pci-range", 1ULL << 30);
        memory_region_add_subregion(&s->cpu_widget,
                                    i ? 0xc0000000 : 0x40000000,
                                    &s->cpu_pci_range[i]);
    }
    if (pic_uses_linked_transport(s)) {
        address_space_init(&s->widget_as, &s->widget, "pic.widget-inbound");
        s->widget_as_initialized = true;
    }
    if (pic_in_enclosure(s)) {
        memory_region_init_alias(&s->enclosure_out, OBJECT(s),
                                 "pic.enclosure-out", s->enclosure_ingress, 0,
                                 memory_region_size(s->enclosure_ingress));
        address_space_init(&s->enclosure_as, &s->enclosure_out,
                           "pic.enclosure-out");
        s->enclosure_as_initialized = true;
    }
}

static void pic_unrealize(DeviceState *dev)
{
    SGIPICState *s = SGI_PIC(dev);
    unsigned i;

    for (i = 0; !pic_uses_linked_transport(s) &&
         i < G_N_ELEMENTS(s->target); i++) {
        if (s->target[i]) {
            address_space_destroy(&s->endpoint[i].as);
            address_space_destroy(&s->endpoint[i].swap_as);
        }
    }
    if (s->widget_as_initialized) {
        address_space_destroy(&s->widget_as);
        s->widget_as_initialized = false;
    }
    if (s->enclosure_as_initialized) {
        address_space_destroy(&s->enclosure_as);
        s->enclosure_as_initialized = false;
    }
    if (s->pxbow_initialized && qdev_is_realized(DEVICE(&s->pxbow))) {
        qdev_unrealize(DEVICE(&s->pxbow));
    }
    if (s->peer_connected) {
        s->peer = (SGIXioPeer) { 0 };
        s->peer_connected = false;
    }
}

static void pic_init(Object *obj)
{
    SGIPICState *s = SGI_PIC(obj);
    unsigned i;

    s->pxbow_host_widget = 10;
    s->pxbow_pic_widget = 15;
    s->pxbow_revision = 5;
    object_initialize_child(obj, "head-0", &s->head[0], TYPE_SGI_PIC_HEAD);
    object_initialize_child(obj, "head-1", &s->head[1], TYPE_SGI_PIC_HEAD);
    for (i = 0; i < 2; i++) {
        s->head[i].pic = s;
    }
    for (i = 0; i < G_N_ELEMENTS(s->target); i++) {
        g_autofree char *name = g_strdup_printf("target-%x", i);

        object_property_add_link(obj, name, TYPE_MEMORY_REGION,
                                 (Object **)&s->target[i],
                                 qdev_prop_allow_set_link_before_realize, 0);
    }
    memory_region_init(&s->widget, obj, "pic.widget", PIC_WIDGET_SIZE);
    memory_region_init(&s->cpu_widget, obj, "pic.cpu-widget",
                       PIC_WIDGET_SIZE);
    memory_region_init_io(&s->cpu_face, obj, &pic_cpu_ops, s,
                          "pic.cpu-face", PIC_CPU_FACE_SIZE);
    memory_region_add_subregion(&s->cpu_widget, 0, &s->cpu_face);
    sysbus_init_mmio(SYS_BUS_DEVICE(s),
                     sgi_xio_port_cpu_face(obj, 0));
}

static void pic_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    SGIXioPortClass *pc = SGI_XIO_PORT_CLASS(klass);
    static const Property properties[] = {
        DEFINE_PROP("compatibility-profile", SGIPICState,
                    compatibility_profile, qdev_prop_sgi_pic_profile,
                    SGIModelPicCompatibilityProfile),
        DEFINE_PROP_BOOL("test-fixture", SGIPICState, test_fixture, false),
        DEFINE_PROP_LINK("level-sink0", SGIPICState, level_sink[0],
                         TYPE_SGI_PIC_LEVEL_SINK, Object *),
        DEFINE_PROP_LINK("level-sink1", SGIPICState, level_sink[1],
                         TYPE_SGI_PIC_LEVEL_SINK, Object *),
        DEFINE_PROP_UINT32("level-source-base", SGIPICState,
                           level_source_base, 0),
        DEFINE_PROP_BOOL("linked-transport", SGIPICState, linked, false),
        DEFINE_PROP_BOOL("bedrock-interrupts", SGIPICState,
                         bedrock_interrupts, false),
        DEFINE_PROP_BOOL("x-test-migration-bedrock-interrupts", SGIPICState,
                         migration_bedrock_interrupts, false),
        DEFINE_PROP_UINT8("pxbow-host-widget", SGIPICState,
                          pxbow_host_widget, 10),
        DEFINE_PROP_UINT8("pxbow-pic-widget", SGIPICState,
                          pxbow_pic_widget, 15),
        DEFINE_PROP_UINT8("pxbow-revision", SGIPICState,
                          pxbow_revision, 5),
        DEFINE_PROP_BOOL("enclosure", SGIPICState, enclosure, false),
        DEFINE_PROP_UINT8("enclosure-interrupt-widget", SGIPICState,
                          interrupt_widget, 10),
        DEFINE_PROP_BOOL("io9-ethernet-first", SGIPICState,
                         io9_ethernet_first, false),
        DEFINE_PROP_UINT8("req64-slots-head0", SGIPICState,
                          req64_slots[0], 0),
        DEFINE_PROP_UINT8("req64-slots-head1", SGIPICState,
                          req64_slots[1], 0),
    };

    dc->realize = pic_realize;
    dc->unrealize = pic_unrealize;
    dc->vmsd = &vmstate_pic;
    dc->user_creatable = true;
    device_class_set_props(dc, properties);
    pc->describe = pic_xio_describe;
    pc->cpu_face = pic_xio_cpu_face;
    pc->packet_face = pic_xio_packet_face;
    pc->packet_rw = pic_xio_packet_rw;
    pc->switched = pic_xio_switched;
    pc->connect = pic_xio_connect;
}

static const TypeInfo pic_info = {
    .name = TYPE_SGI_PIC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIPICState),
    .instance_init = pic_init,
    .class_init = pic_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_XIO_PORT },
        { }
    },
};

/* Emit the pre-mode PIC VMState layout for a legacy migration test source. */
static const VMStateDescription vmstate_pic_v1_test = {
    .name = TYPE_SGI_PIC,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = pic_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(migration_linked, SGIPICState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_pic_v5_test = {
    .name = TYPE_SGI_PIC,
    .version_id = 5,
    .minimum_version_id = 1,
    .pre_save = pic_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(migration_linked, SGIPICState),
        VMSTATE_BOOL_V(migration_bedrock_interrupts, SGIPICState, 2),
        VMSTATE_UINT32_V(migration_compatibility_profile, SGIPICState, 3),
        VMSTATE_BOOL_V(migration_pxbow_enabled, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_host_widget, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_pic_widget, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_revision, SGIPICState, 4),
        VMSTATE_BOOL_V(migration_pxbow_status_source_field, SGIPICState, 5),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_pic_v6_test = {
    .name = TYPE_SGI_PIC,
    .version_id = 6,
    .minimum_version_id = 1,
    .pre_save = pic_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(migration_linked, SGIPICState),
        VMSTATE_BOOL_V(migration_bedrock_interrupts, SGIPICState, 2),
        VMSTATE_UINT32_V(migration_compatibility_profile, SGIPICState, 3),
        VMSTATE_BOOL_V(migration_pxbow_enabled, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_host_widget, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_pic_widget, SGIPICState, 4),
        VMSTATE_UINT8_V(migration_pxbow_revision, SGIPICState, 4),
        VMSTATE_BOOL_V(migration_pxbow_status_source_field, SGIPICState, 5),
        VMSTATE_BOOL_V(migration_cpu_pio_lanes, SGIPICState, 6),
        VMSTATE_END_OF_LIST()
    }
};

static void pic_v1_test_realize(DeviceState *dev, Error **errp)
{
    if (!qtest_enabled()) {
        error_setg(errp, "legacy PIC migration fixture is available "
                   "only in qtest");
        return;
    }
    pic_realize(dev, errp);
}

static void pic_v1_test_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = pic_v1_test_realize;
    dc->vmsd = &vmstate_pic_v1_test;
    dc->user_creatable = true;
}

static const TypeInfo pic_v1_test_info = {
    .name = TYPE_SGI_PIC_V1_TEST,
    .parent = TYPE_SGI_PIC,
    .class_init = pic_v1_test_class_init,
};

static void pic_v5_test_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = pic_v1_test_realize;
    dc->vmsd = &vmstate_pic_v5_test;
    dc->user_creatable = true;
}

static const TypeInfo pic_v5_test_info = {
    .name = TYPE_SGI_PIC_V5_TEST,
    .parent = TYPE_SGI_PIC,
    .class_init = pic_v5_test_class_init,
};

static void pic_v6_test_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = pic_v1_test_realize;
    dc->vmsd = &vmstate_pic_v6_test;
    dc->user_creatable = true;
}

static const TypeInfo pic_v6_test_info = {
    .name = TYPE_SGI_PIC_V6_TEST,
    .parent = TYPE_SGI_PIC,
    .class_init = pic_v6_test_class_init,
};

static const TypeInfo pic_level_sink_info = {
    .name = TYPE_SGI_PIC_LEVEL_SINK,
    .parent = TYPE_INTERFACE,
    .class_size = sizeof(SGIPICLevelSinkClass),
};

static void pic_register_types(void)
{
    type_register_static(&pic_level_sink_info);
    type_register_static(&pic_fixture_info);
    type_register_static(&pic_iommu_info);
    type_register_static(&pic_head_info);
    type_register_static(&pic_info);
    type_register_static(&pic_v1_test_info);
    type_register_static(&pic_v5_test_info);
    type_register_static(&pic_v6_test_info);
}
type_init(pic_register_types)
