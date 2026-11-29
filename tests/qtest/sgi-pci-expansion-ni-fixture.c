/* SPDX-License-Identifier: BSD-3-Clause */
/* Synthetic compute/BIC NI composition, without firmware or PCI wiring. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "system/block-backend-global-state.h"
#include "qemu/module.h"
#include "qemu/main-loop.h"
#include "qemu/rcu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/char/serial-mm.h"
#include "system/reset.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci-64bit.h"
#include "hw/pci-host/sgi-xbridge.h"
#include "hw/misc/sgi-bedrock.h"
#include "hw/misc/sgi-sn1-router.h"
#include "hw/misc/sgi-l1.h"
#include "migration/vmstate.h"
#include "migration/qemu-file.h"
#include "io/channel-buffer.h"
#include "qapi/error.h"
#include "qobject/qlist.h"
#include "../../hw/mips/sgi/sn1-fabric.h"
#include "sgi-pci-expansion-ni-fixture.h"
#include "../../hw/mips/sgi/origin300-pci-expansion.h"

#define TYPE_NI_FIXTURE "sgi-pci-expansion-ni-fixture"
OBJECT_DECLARE_SIMPLE_TYPE(NIFixtureState, NI_FIXTURE)
#define TYPE_NI_CARD "sgi-pci-expansion-ni-card"
#define TYPE_NI_WIDE_CARD "sgi-pci-expansion-ni-wide-card"
OBJECT_DECLARE_SIMPLE_TYPE(NICardState, NI_CARD)
#define RAM_BYTES 0x100000
#define NODE_SHIFT 33
#define HUB UINT64_C(0x10030000000)
#define IO UINT64_C(0x20000000000)

struct NICardState {
    PCIDevice parent_obj;
    MemoryRegion bar;
    uint64_t address;
    uint64_t payload;
    uint64_t second_payload;
    uint8_t read_data[256];
    uint32_t transfer_length;
    bool distinct_second_word;
    bool capture_failed_read;
    uint32_t result;
    uint32_t signature;
    uint8_t pin;
    uint8_t interrupt_pin;
};

static uint64_t card_read(void *opaque, hwaddr offset, unsigned size)
{
    NICardState *s = opaque;

    if (offset >= 0x100 && offset + size <= 0x200) {
        return ldn_be_p(s->read_data + offset - 0x100, size);
    }

    switch (offset) {
    case 0:
        return s->signature;
    case 8:
        return size == 8 ? s->address : (uint32_t)s->address;
    case 12:
        return s->address >> 32;
    case 16:
        return size == 8 ? s->payload : (uint32_t)s->payload;
    case 20:
        return s->payload >> 32;
    case 24:
        return s->result;
    case 32:
        return s->pin;
    case 40:
        return size == 8 ? s->second_payload : (uint32_t)s->second_payload;
    case 44:
        return s->second_payload >> 32;
    default: return 0;
    }
}

static void card_write(void *opaque, hwaddr offset, uint64_t value,
                       unsigned size)
{
    static const uint8_t second[] = {
        0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f,
    };
    NICardState *s = opaque;
    uint8_t buffer[256];

    switch (offset) {
    case 8:
        s->address = size == 8 ? value :
            (s->address & UINT64_C(0xffffffff00000000)) | (uint32_t)value;
        break;
    case 12:
        s->address = deposit64(s->address, 32, 32, value);
        break;
    case 16:
        s->payload = size == 8 ? value :
            (s->payload & UINT64_C(0xffffffff00000000)) | (uint32_t)value;
        break;
    case 20:
        s->payload = deposit64(s->payload, 32, 32, value);
        break;
    case 24:
        stq_be_p(buffer, s->payload);
        for (unsigned i = 8; i < s->transfer_length; i++) {
            buffer[i] = s->distinct_second_word && i < 16 ?
                second[i - 8] : 0x10 + i;
        }
        if (value == 1) {
            s->result = pci_dma_write(PCI_DEVICE(s), s->address, buffer,
                                      s->transfer_length);
        } else if (value == 2) {
            s->result = pci_dma_read(PCI_DEVICE(s), s->address, buffer,
                                     s->transfer_length);
            if (s->result == MEMTX_OK || s->capture_failed_read) {
                s->payload = ldq_be_p(buffer);
                memcpy(s->read_data, buffer, s->transfer_length);
            }
            if (s->result == MEMTX_OK && s->transfer_length >= 16) {
                s->second_payload = ldq_be_p(buffer + 8);
            }
        } else {
            s->result = MEMTX_ACCESS_ERROR;
        }
        break;
    case 32:
        s->pin = value & 1;
        pci_set_irq(PCI_DEVICE(s), s->pin);
        break;
    }
}

uint64_t sgi_ni_card_read(DeviceState *card, hwaddr offset, unsigned size)
{
    return card_read(NI_CARD(card), offset, size);
}

void sgi_ni_card_write(DeviceState *card, hwaddr offset, uint64_t value,
                       unsigned size)
{
    card_write(NI_CARD(card), offset, value, size);
}

static const MemoryRegionOps card_ops = {
    .read = card_read,
    .write = card_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 8 },
    .impl = { .min_access_size = 4, .max_access_size = 8 },
};

static void card_reset_hold(Object *obj, ResetType type)
{
    NICardState *s = NI_CARD(obj);

    s->address = 0;
    s->payload = 0;
    s->second_payload = 0;
    memset(s->read_data, 0, sizeof(s->read_data));
    s->result = MEMTX_DECODE_ERROR;
    s->pin = 0;
    pci_set_irq(PCI_DEVICE(s), 0);
}

static int card_post_load(void *opaque, int version)
{
    NICardState *s = opaque;

    pci_set_irq(PCI_DEVICE(s), s->pin);
    return 0;
}

static const VMStateDescription card_vmstate = {
    .name = TYPE_NI_CARD,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = card_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, NICardState),
        VMSTATE_UINT64(address, NICardState),
        VMSTATE_UINT64(payload, NICardState),
        VMSTATE_UINT64(second_payload, NICardState),
        VMSTATE_UINT8_ARRAY(read_data, NICardState, 256),
        VMSTATE_UINT32(result, NICardState),
        VMSTATE_UINT32_EQUAL(signature, NICardState),
        VMSTATE_UINT8_EQUAL(interrupt_pin, NICardState),
        VMSTATE_UINT8(pin, NICardState),
        VMSTATE_END_OF_LIST()
    },
};

static void card_realize(PCIDevice *dev, Error **errp)
{
    NICardState *s = NI_CARD(dev);

    if (s->interrupt_pin < 1 || s->interrupt_pin > PCI_NUM_PINS) {
        error_setg(errp, "NI card needs an interrupt pin from 1 to 4");
        return;
    }
    if (s->transfer_length != 4 && s->transfer_length != 8 &&
        s->transfer_length != 16 &&
        s->transfer_length != 256) {
        error_setg(errp, "NI card transfer length must be 4, 8, 16 or 256");
        return;
    }
    dev->config[PCI_INTERRUPT_PIN] = s->interrupt_pin;
    memory_region_init_io(&s->bar, OBJECT(s), &card_ops, s,
                          "ni-card.bar", 4096);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->bar);
}

static const Property card_properties[] = {
    DEFINE_PROP_UINT8("interrupt-pin", NICardState, interrupt_pin, 1),
    DEFINE_PROP_UINT32("signature", NICardState, signature, 0),
    DEFINE_PROP_UINT64("dma-address", NICardState, address, 0),
    DEFINE_PROP_UINT64("dma-payload", NICardState, payload, 0),
    DEFINE_PROP_UINT32("transfer-length", NICardState, transfer_length, 8),
    DEFINE_PROP_BOOL("distinct-second-word", NICardState,
                     distinct_second_word, false),
    DEFINE_PROP_BOOL("capture-failed-read", NICardState,
                     capture_failed_read, false),
};

static void card_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    pc->realize = card_realize;
    pc->vendor_id = 0x1b36;
    pc->device_id = 0x0010;
    pc->class_id = PCI_CLASS_OTHERS;
    dc->vmsd = &card_vmstate;
    dc->user_creatable = true;
    rc->phases.hold = card_reset_hold;
    device_class_set_props(dc, card_properties);
}

typedef struct NIRequester {
    NIFixtureState *fixture;
    MemoryRegion view;
    unsigned origin;
    uint32_t result;
} NIRequester;

typedef struct NISplitWriteLeaf {
    MemoryRegion region;
    uint32_t value;
    uint64_t writes;
} NISplitWriteLeaf;

struct NIFixtureState {
    SysBusDevice parent_obj;
    DeviceState *compute;
    DeviceState *chassis;
    DeviceState *cable;
    DeviceState *route_chip;
    DeviceState *route_chip_next;
    DeviceState *route_middle_cable;
    bool routed_pair;
    MemoryRegion router_next_observation;
    DeviceState *route_cable;
    bool routed;
    MemoryRegion router_observation;
    DeviceState *l1[2];
    DeviceState *uart[2];
    MemoryRegion uart_view[2];
    bool management;
    uint32_t compute_origins;
    uint32_t uart_origins;
    bool pending_registers;
    bool processor_absence;
    bool absence_duplicate_refused;
    bool absence_late_refused;
    bool power;
    bool storage;
    char *storage_drive;
    char *storage_module_id;
    char *storage_controller_id;
    bool storage_late;
    bool storage_late_refused;
    uint64_t storage_direct_address;
    uint64_t storage_direct_payload;
    MemTxResult storage_direct_result;
    bool initial_power;
    bool power_failure;
    uint32_t power_result;
    uint64_t teardown_result;
    DeviceState *cards[6];
    DeviceState *board;
    bool power_reset_registered;
    AddressSpace adapter_work;
    bool adapter_work_initialized;
    AddressSpace power_views[12];
    bool power_views_initialized;
    MemTxResult view_result;
    uint64_t view_value;
    int32_t active_capture_result;
    bool bte_queued;
    char *record[2];
    MemoryRegion management_control;
    SGIL1QueryOwner owners[2];
    SGIL1QueryAssociation associations[2];
    SGIL1QueryAttachment attachment;
    SGIL1QueryRouter router;
    SN1FabricEndpoint endpoint;
    MemoryRegion ram;
    MemoryRegion ram_overlay;
    bool ram_overlay_enabled;
    MemoryRegion ram_split;
    bool ram_split_enabled;
    NISplitWriteLeaf split_write_leaf[2];
    bool split_write_observed;
    MemoryRegion ram_error;
    bool ram_error_enabled;
    uint64_t ram_error_reads;
    MemoryRegion ram_device;
    bool ram_device_enabled;
    MemoryRegion ram_rom;
    bool ram_rom_enabled;
    MemoryRegion ram_write_error;
    bool ram_write_error_enabled;
    uint64_t ram_write_error_count;
    uint64_t ram_write_error_value;
    bool ram_unmapped_tail;
    uint8_t ram_device_bytes[8];
    uint64_t ram_overlay_value;
    uint64_t ram_overlay_writes;
    uint64_t packet_write_8;
    uint64_t packet_write_other;
    uint64_t packet_reads;
    MemoryRegion ram_observation;
    MemoryRegion compute_observation;
    AddressSpace ram_as;
    AddressSpace hub_as;
    NIRequester requester[2];
    MemoryRegion status;
    uint8_t compute_number;
    uint8_t bic_number;
    bool connected;
    uint8_t intx_map;
    uint8_t isp_head;
    uint8_t card_device;
    bool wide_card;
    bool clear_wide_mask;
    uint64_t compute_device_mask;
    uint64_t interrupt_count;
    uint64_t interrupt_address;
    uint64_t interrupt_data;
    uint64_t interrupt_source;
};

static MemTxResult fixture_processor_rw(SN1FabricEndpoint *endpoint,
    unsigned origin, hwaddr address, void *buffer, size_t size, bool write,
    MemTxAttrs attrs)
{
    NIFixtureState *s = NI_FIXTURE(endpoint->owner);
    uint64_t base = (uint64_t)endpoint->placement << NODE_SHIFT;
    AddressSpace *as;
    hwaddr offset;

    if (address >= base && address - base < RAM_BYTES &&
        size <= RAM_BYTES - (address - base)) {
        as = &s->ram_as;
        offset = address - base;
    } else if (address >= HUB + base &&
               address - HUB - base < SGI_BEDROCK_SIZE &&
               size <= SGI_BEDROCK_SIZE - (address - HUB - base)) {
        as = &s->hub_as;
        offset = address - HUB - base;
    } else if (address >= UINT64_C(0x20001800000) + base &&
               address - UINT64_C(0x20001800000) - base < SGI_BEDROCK_SIZE &&
               size <= SGI_BEDROCK_SIZE -
                       (address - UINT64_C(0x20001800000) - base)) {
        as = &s->hub_as;
        offset = address - UINT64_C(0x20001800000) - base;
    } else {
        return MEMTX_DECODE_ERROR;
    }
    return write ? address_space_write(as, offset, attrs, buffer, size) :
                   address_space_read(as, offset, attrs, buffer, size);
}

static MemTxResult fixture_destination_rw(SN1FabricEndpoint *endpoint,
    const SGIXioSource *source, hwaddr address, void *buffer, size_t size,
    bool write, SGIXioPacketAttrs packet_attrs)
{
    NIFixtureState *s = NI_FIXTURE(endpoint->owner);
    AddressSpace *as;
    hwaddr offset;

    if (write) {
        if (size == 8) {
            s->packet_write_8++;
        } else {
            s->packet_write_other++;
        }
    } else {
        s->packet_reads++;
    }

    if (address & (UINT64_C(1) << 47)) {
        hwaddr window = address & ((UINT64_C(1) << 39) - 1);

        if ((window & ~UINT64_C(0x7fffff)) != UINT64_C(0x1800000)) {
            return MEMTX_DECODE_ERROR;
        }
        offset = window & 0x7fffff;
        /* Only PI0/PI1, never BIC-local memory or unsupported units. */
        if (offset >= 0x400000 || size > 0x400000 - offset) {
            return MEMTX_DECODE_ERROR;
        }
        if (write && size == 8) {
            s->interrupt_count++;
            s->interrupt_address = address;
            s->interrupt_data = ldq_be_p(buffer);
            s->interrupt_source = source->widget |
                ((uint64_t)source->widget_known << 8) |
                ((uint64_t)source->device_known << 9);
        }
        as = &SGI_BEDROCK(s->compute)->io.hub_as;
    } else {
        offset = address & ((UINT64_C(1) << NODE_SHIFT) - 1);
        if (offset >= RAM_BYTES || size > RAM_BYTES - offset) {
            return MEMTX_DECODE_ERROR;
        }
        as = &s->ram_as;
    }
    return sn1_fabric_packet_target_rw(as, offset, buffer, size, write,
                                       packet_attrs);
}

static MemTxResult requester_read(void *opaque, hwaddr address, uint64_t *value,
                                  unsigned size, MemTxAttrs attrs)
{
    NIRequester *r = opaque;
    uint8_t buffer[8] = { 0 };

    r->result = sn1_fabric_processor_rw(&r->fixture->endpoint, r->origin,
                                      address, buffer, size, false, attrs);
    switch (size) {
    case 1:
        *value = buffer[0];
        break;
    case 2:
        *value = lduw_be_p(buffer);
        break;
    case 4:
        *value = ldl_be_p(buffer);
        break;
    case 8:
        *value = ldq_be_p(buffer);
        break;
    }
    return r->result;
}

static MemTxResult requester_write(void *opaque, hwaddr address, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    NIRequester *r = opaque;
    uint8_t buffer[8];

    switch (size) {
    case 1:
        buffer[0] = value;
        break;
    case 2:
        stw_be_p(buffer, value);
        break;
    case 4:
        stl_be_p(buffer, value);
        break;
    case 8:
        stq_be_p(buffer, value);
        break;
    default: return MEMTX_DECODE_ERROR;
    }
    r->result = sn1_fabric_processor_rw(&r->fixture->endpoint, r->origin,
                                      address, buffer, size, true, attrs);
    return r->result;
}

static const MemoryRegionOps requester_ops = {
    .read_with_attrs = requester_read,
    .write_with_attrs = requester_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

static uint64_t status_read(void *opaque, hwaddr offset, unsigned size)
{
    NIFixtureState *s = opaque;

    switch (offset / 8) {
    case 0:
    case 1:
        return s->requester[offset / 8].result;
    case 2:
        return s->interrupt_count;
    case 3:
        return s->interrupt_address;
    case 4:
        return s->interrupt_data;
    case 5:
        return s->interrupt_source;
    case 6:
        return sgi_origin300_pci_expansion_power_requested(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis));
    case 7:
        return sgi_origin300_pci_expansion_main_power_available(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis));
    case 8:
        return s->power_result;
    case 9:
        return s->view_result;
    case 10:
        return s->view_value;
    case 11:
        return s->active_capture_result;
    case 12:
        return s->bte_queued;
    case 13:
        return s->ram_overlay_value;
    case 14:
        return s->ram_overlay_writes;
    case 15:
        return s->packet_write_8;
    case 16:
        return s->packet_write_other;
    case 17:
        return s->packet_reads;
    case 18:
        return s->ram_error_reads;
    case 19:
        return s->ram_write_error_count;
    case 20:
        return s->ram_write_error_value;
    case 21:
        return s->split_write_leaf[0].writes;
    case 22:
        return s->split_write_leaf[1].writes;
    case 23:
        return s->split_write_leaf[0].value;
    case 24:
        return s->split_write_leaf[1].value;
    default:
        return 0;
    }
}

static const MemoryRegionOps status_ops = {
    .read = status_read,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 8 },
    .impl = { .min_access_size = 4, .max_access_size = 8 },
};

static void ram_overlay_write(void *opaque, hwaddr offset, uint64_t value,
                              unsigned size)
{
    NIFixtureState *s = opaque;

    s->ram_overlay_value = value;
    s->ram_overlay_writes++;
}

static MemTxResult ram_error_read(void *opaque, hwaddr offset,
                                 uint64_t *value, unsigned size,
                                 MemTxAttrs attrs)
{
    NIFixtureState *s = opaque;

    s->ram_error_reads++;
    *value = 0xdeadbeef;
    return MEMTX_ACCESS_ERROR;
}

static MemTxResult ram_write_error(void *opaque, hwaddr offset,
                                  uint64_t value, unsigned size,
                                  MemTxAttrs attrs)
{
    NIFixtureState *s = opaque;

    s->ram_write_error_count++;
    s->ram_write_error_value = value;
    return MEMTX_ACCESS_ERROR;
}

static const MemoryRegionOps ram_error_ops = {
    .read_with_attrs = ram_error_read,
    .write_with_attrs = ram_write_error,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps ram_write_error_ops = {
    .write_with_attrs = ram_write_error,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 8, .max_access_size = 8 },
    .impl = { .min_access_size = 8, .max_access_size = 8 },
};

static uint64_t split_write_leaf_read(void *opaque, hwaddr offset,
                                      unsigned size)
{
    return ((NISplitWriteLeaf *)opaque)->value;
}

static void split_write_leaf_write(void *opaque, hwaddr offset,
                                   uint64_t value, unsigned size)
{
    NISplitWriteLeaf *leaf = opaque;

    leaf->value = value;
    leaf->writes++;
}

static const MemoryRegionOps split_write_leaf_ops = {
    .read = split_write_leaf_read,
    .write = split_write_leaf_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps ram_overlay_ops = {
    .write = ram_overlay_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 8, .max_access_size = 8 },
    .impl = { .min_access_size = 8, .max_access_size = 8 },
};

static void fixture_place_claims(SN1FabricEndpoint *endpoint)
{
}

static SN1FabricEndpoint *fixture_endpoint(Object *obj)
{
    return &NI_FIXTURE(obj)->endpoint;
}

static uint64_t fixture_expansion_teardown(void)
{
    static const char *const children[] = { "bic", "u0", "u1", "u2" };
    static const char *const ports[] = {
        "chip1-e-port", "chip1-f-port", "chip2-e-port", "chip2-f-port",
    };
    static const uint8_t port[] = { 8, 9, 12, 13 };
    DeviceState *assembly = qdev_new(TYPE_SGI_ORIGIN300_PCI_EXPANSION);
    Object *held[ARRAY_SIZE(children)];
    uint64_t result = 0;

    object_property_add_child(qdev_get_machine(), "teardown-assembly",
                              OBJECT(assembly));
    qdev_prop_set_uint32(assembly, "placement", 42);
    qdev_prop_set_uint8(assembly, "node-number", 7);
    qdev_prop_set_uint8(assembly, "bedrock-revision", 2);
    qdev_prop_set_uint8(assembly, "xbridge-revision", 2);
    qdev_prop_set_string(assembly, "bus-prefix", "teardown-");
    for (unsigned i = 0; i < ARRAY_SIZE(ports); i++) {
        qdev_prop_set_uint8(assembly, ports[i], port[i]);
    }
    sysbus_realize(SYS_BUS_DEVICE(assembly), &error_abort);
    for (unsigned i = 0; i < ARRAY_SIZE(children); i++) {
        held[i] = object_resolve_path_component(OBJECT(assembly), children[i]);
        object_ref(held[i]);
    }
    qdev_unrealize(assembly);
    for (unsigned i = 0; i < ARRAY_SIZE(children); i++) {
        if (!DEVICE(held[i])->realized) {
            result |= UINT64_C(1) << i;
        }
    }
    /*
     * Address-space destruction queues FlatView owner releases, and a
     * head's finalizer queues its chip release: one drain per step.
     */
    drain_call_rcu();
    drain_call_rcu();
    drain_call_rcu();
    /* Parent, system bus and this handle each retain the child. */
    for (unsigned i = 0; i < ARRAY_SIZE(children); i++) {
        unsigned refs = qatomic_read(&held[i]->ref);

        if (refs == 3) {
            result |= UINT64_C(1) << (i + ARRAY_SIZE(children));
        } else {
            result |= (uint64_t)refs << (16 + i * 8);
        }
        object_unref(held[i]);
    }
    object_unref(OBJECT(assembly));
    return result;
}

static void fixture_expansion_teardown_bh(void *opaque)
{
    NIFixtureState *s = opaque;

    s->teardown_result = fixture_expansion_teardown();
}

/* Composer controls, not registers of a physical management transport. */
static uint64_t management_read(void *opaque, hwaddr offset, unsigned size)
{
    NIFixtureState *s = opaque;

    if (offset >= 0x600 && offset < 0xe00 && s->adapter_work_initialized) {
        uint8_t bytes[2];

        address_space_read(&s->adapter_work, (offset - 0x600) / 8,
                           MEMTXATTRS_UNSPECIFIED, bytes, 2);
        return lduw_le_p(bytes);
    }
    if (offset >= 0x100 && offset < 0x100 + 6 * 0x40) {
        unsigned head = (offset - 0x100) / 0x40;
        unsigned reg = (offset - 0x100) % 0x40;

        if (object_dynamic_cast(OBJECT(s->cards[head]), TYPE_NI_CARD)) {
            return card_read(NI_CARD(s->cards[head]), reg, size);
        }
        return 0;
    }
    if (offset == 232) {
        return s->teardown_result;
    }
    if (offset == 160) {
        Object *uart = object_resolve_path_component(OBJECT(s->chassis),
                                                     "unconnected-uart");
        SerialState *serial = &SERIAL_MM(uart)->serial;

        return timer_pending(serial->fifo_timeout_timer) |
               (timer_pending(serial->modem_status_poll) << 1) |
               (timer_pending(serial->xmit_retry_timer) << 2) |
               (!!serial->watch_tag << 3) |
               (!!serial->xmit_dead_watch_tag << 4);
    }
    if (offset == 120) {
        return s->absence_duplicate_refused;
    }
    if (offset == 128) {
        return s->absence_late_refused;
    }
    if (offset == 112) {
        return s->storage_direct_result;
    }
    if (offset == 80) {
        return s->storage_late_refused;
    }
    return offset == 0 ? s->associations[0].reachable |
                        (s->associations[1].reachable << 1) : 0;
}

typedef struct PICompatibilityObserver {
    Notifier notifier;
    unsigned calls;
} PICompatibilityObserver;

static void fixture_pi_post_load(Notifier *notifier, void *data)
{
    PICompatibilityObserver *observer = container_of(
        notifier, PICompatibilityObserver, notifier);

    observer->calls++;
}

static uint64_t fixture_pi_compatibility(NIFixtureState *s, unsigned kind)
{
    SGIBedrockState *bedrock = kind == 3 ? SGI_BEDROCK(s->compute) :
        SGI_BEDROCK(object_resolve_path_component(OBJECT(s->chassis), "bic"));
    SGIBedrockPIState *pi = &bedrock->pi[0];
    const VMStateDescription *vmsd = qdev_get_vmsd(DEVICE(pi));
    QIOChannelBuffer *channel = qio_channel_buffer_new(4096);
    QEMUFile *output = qemu_file_new_output(QIO_CHANNEL(channel));
    QEMUFile *file;
    uint64_t pending[2] = { pi->pending[0], pi->pending[1] };
    uint64_t protect = pi->io_protect;
    Error *error = NULL;
    uint64_t incoming[2] = { pending[0] ^ (UINT64_C(1) << 21),
                             pending[1] ^ (UINT64_C(1) << 22) };
    uint64_t incoming_protect = protect ^ UINT64_C(0xa5a5a5a5);
    bool loaded, unchanged, incoming_matches;
    PICompatibilityObserver observer = {
        .notifier.notify = fixture_pi_post_load,
    };

    pi->pending[0] = incoming[0];
    pi->pending[1] = incoming[1];
    pi->io_protect = incoming_protect;
    g_assert_true(vmstate_save_vmsd(output, vmsd, pi, NULL, &error));
    g_assert_null(error);
    g_assert_cmpint(qemu_fflush(output), ==, 0);
    pi->pending[0] = pending[0];
    pi->pending[1] = pending[1];
    pi->io_protect = protect;
    if (kind == 1) {
        channel->data[0] ^= 1;
    } else if (kind == 2) {
        stl_be_p(channel->data + 1, pi->pending_route_origins == 2 ? 4 : 2);
    }
    channel->offset = 0;
    file = qemu_file_new_input(QIO_CHANNEL(channel));
    sgi_bedrock_pi_add_cached_alias_notifier(pi, &observer.notifier);
    loaded = vmstate_load_vmsd(file, vmsd, pi, vmsd->version_id, &error);
    notifier_remove(&observer.notifier);
    unchanged = pi->pending[0] == pending[0] && pi->pending[1] == pending[1] &&
                pi->io_protect == protect;
    incoming_matches = pi->pending[0] == incoming[0] &&
                       pi->pending[1] == incoming[1] &&
                       pi->io_protect == incoming_protect;
    error_free(error);
    qemu_fclose(file);
    qemu_fclose(output);
    object_unref(OBJECT(channel));
    return loaded | ((uint64_t)unchanged << 1) |
           ((uint64_t)incoming_matches << 2) | ((uint64_t)observer.calls << 3);
}

static void management_write(void *opaque, hwaddr offset, uint64_t value,
                             unsigned size)
{
    NIFixtureState *s = opaque;

    if (offset == 232) {
        aio_bh_schedule_oneshot(qemu_get_aio_context(),
                                 fixture_expansion_teardown_bh, s);
    } else if (offset >= 0x600 && offset < 0xe00 &&
               s->adapter_work_initialized) {
        uint8_t bytes[2];

        /* Native adapter work while processor accesses are refused. */
        stw_le_p(bytes, value);
        address_space_write(&s->adapter_work, (offset - 0x600) / 8,
                            MEMTXATTRS_UNSPECIFIED, bytes, 2);
    } else if (offset == 144) {
        s->requester[0].origin = value;
    } else if (offset == 192) {
        SGIBedrockState *bic = SGI_BEDROCK(object_resolve_path_component(
            OBJECT(s->chassis), "bic"));
        AddressSpace *as = g_new0(AddressSpace, 1);
        uint8_t bytes[8];

        stq_be_p(bytes, s->storage_direct_payload);
        address_space_init(as, &bic->io.inbound, "fixture.shared-packet");
        s->storage_direct_result = address_space_rw(as,
            s->storage_direct_address, MEMTXATTRS_UNSPECIFIED,
            bytes, sizeof(bytes), value != 0);
        address_space_destroy_free(as);
    } else if (offset == 200) {
        DeviceState *bic = DEVICE(object_resolve_path_component(
            OBJECT(s->chassis), "bic"));

        qemu_set_irq(qdev_get_gpio_in_named(bic, "xb-error", 0), value != 0);
    } else if (offset == 184) {
        s->storage_direct_result = fixture_pi_compatibility(s, value);
    } else if (offset == 176) {
        DeviceState *bic = DEVICE(object_resolve_path_component(
            OBJECT(s->chassis), "bic"));

        qemu_irq_pulse(qdev_get_gpio_in_named(bic, "local-reset", 0));
    } else if (offset == 152) {
        device_cold_reset(s->chassis);
    } else if (offset == 136) {
        SGIXioSource source = {
            .widget = value == 1 ? 16 : 10,
            .widget_known = value != 2,
            .device = 1,
            .device_known = true,
        };
        uint8_t bytes[8] = { 0 };

        s->storage_direct_result = sn1_fabric_destination_rw(&s->endpoint,
            value == 3 ? NULL : &source, s->storage_direct_address,
            bytes, sizeof(bytes), true, (SGIXioPacketAttrs) { 0 });
    } else if (offset == 120) {
        Error *error = NULL;

        s->absence_late_refused =
            !sgi_origin300_pci_expansion_enable_processor_absence(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis), &error);
        error_free(error);
    } else if (offset == 88) {
        s->storage_direct_address = value;
    } else if (offset == 96) {
        s->storage_direct_payload = value;
    } else if (offset == 104) {
        uint8_t bytes[16];
        size_t length = value & 0xff;
        bool write = value & (UINT64_C(1) << 32);

        stq_be_p(bytes, s->storage_direct_payload);
        stq_be_p(bytes + 8, s->storage_direct_payload);
        s->storage_direct_result = length <= sizeof(bytes) ?
            sn1_fabric_processor_rw(&s->endpoint, 0,
                s->storage_direct_address, bytes, length, write,
                MEMTXATTRS_UNSPECIFIED) : MEMTX_ERROR;
    } else if (offset == 0) {
        s->associations[0].reachable = value & 1;
        s->associations[1].reachable = value & 2;
    } else if (offset == 8 && value < 2) {
        resettable_reset(OBJECT(s->l1[value]), RESET_TYPE_COLD);
    } else if (offset == 16 || offset == 24) {
        Error *error = NULL;
        unsigned owner = offset == 16 ? 1 : 0;

        s->power_result = sgi_origin300_pci_expansion_request_power(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis), SGI_L1(s->l1[owner]),
            s->owners[owner].identity, value != 0, &error);
        error_free(error);
    } else if (offset == 56) {
        SN1FabricEndpoint *endpoint =
            SGI_SN1_FABRIC_GET_CLASS(s->chassis)->endpoint(OBJECT(s->chassis));
        uint8_t bytes[8] = { 0 };
        Error *error = NULL;

        /* Power changes before the queued completion can leave this access. */
        address_space_write(&s->power_views[0], 0x410018,
                            MEMTXATTRS_UNSPECIFIED, bytes, sizeof(bytes));
        s->bte_queued = endpoint->bedrock->io.bte[0].signal_pending;
        if (value) {
            s->power_result = sgi_origin300_pci_expansion_request_power(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis), SGI_L1(s->l1[1]),
                s->owners[1].identity, false, &error);
            error_free(error);
        }
    } else if (offset == 64 && value < 3) {
        g_autofree char *name = g_strdup_printf("u%u", (unsigned)value);
        Object *chip = object_resolve_path_component(OBJECT(s->chassis), name);

        /* Native retained work still uses the ordinary chip packet path. */
        sgi_xbridge_reevaluate_assertions(SGI_XBRIDGE(chip));
    } else if (offset == 48) {
        if (s->board) {
            device_cold_reset(s->board);
        }
    } else if (offset >= 0x400 && offset < 0x400 + 12 * 8) {
        unsigned view = (offset - 0x400) / 8;
        uint8_t bytes[8] = { 0 };

        s->view_result = address_space_read(&s->power_views[view], value,
            MEMTXATTRS_UNSPECIFIED, bytes, 4);
        s->view_value = ldl_be_p(bytes);
    } else if (offset == 40) {
        SGI_L1(s->l1[0])->power_command_reachable = value != 0;
    } else if (offset == 32) {
        s->power_failure = value != 0;
    } else if (offset >= 0x100 && offset < 0x100 + 6 * 0x40) {
        unsigned head = (offset - 0x100) / 0x40;
        unsigned reg = (offset - 0x100) % 0x40;

        if (object_dynamic_cast(OBJECT(s->cards[head]), TYPE_NI_CARD)) {
            card_write(NI_CARD(s->cards[head]), reg, value, size);
        }
    }
}

static const MemoryRegionOps management_ops = {
    .read = management_read,
    .write = management_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 8, .max_access_size = 8 },
    .impl = { .min_access_size = 8, .max_access_size = 8 },
};

static void fixture_reset_hold(Object *obj, ResetType type)
{
    NIFixtureState *s = NI_FIXTURE(obj);

    if (s->power && s->l1[0]) {
        SGI_L1(s->l1[0])->power_command_reachable = true;
    }
    s->router.active = false;
    s->associations[0].reachable = true;
    s->associations[1].reachable = true;
}

static void fixture_unrealize(DeviceState *dev)
{
    NIFixtureState *s = NI_FIXTURE(dev);

    sgi_l1_query_router_destroy(&s->router);
    if (s->adapter_work_initialized) {
        address_space_destroy(&s->adapter_work);
        s->adapter_work_initialized = false;
    }
    if (s->power_views_initialized) {
        for (unsigned view = 0; view < 12; view++) {
            address_space_destroy(&s->power_views[view]);
        }
        s->power_views_initialized = false;
    }
    if (s->power_reset_registered) {
        qemu_unregister_resettable(OBJECT(s->l1[0]));
        qemu_unregister_resettable(OBJECT(s->l1[1]));
        qemu_unregister_resettable(OBJECT(s->board));
        s->power_reset_registered = false;
    }
}

static int fixture_pre_save(void *opaque)
{
    return NI_FIXTURE(opaque)->router.active ? -EBUSY : 0;
}

static const VMStateDescription vmstate_management_owner = {
    .name = TYPE_NI_FIXTURE "/management-owner",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_EQUAL(identity, SGIL1QueryOwner),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_management_association = {
    .name = TYPE_NI_FIXTURE "/management-association",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_EQUAL(from, SGIL1QueryAssociation),
        VMSTATE_UINT32_EQUAL(to, SGIL1QueryAssociation),
        VMSTATE_BOOL(reachable, SGIL1QueryAssociation),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_management_attachment = {
    .name = TYPE_NI_FIXTURE "/management-attachment",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_EQUAL(issuer, SGIL1QueryAttachment),
        VMSTATE_UINT32_EQUAL(owner, SGIL1QueryAttachment),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_fixture = {
    .name = TYPE_NI_FIXTURE,
    .version_id = 2,
    .minimum_version_id = 2,
    .pre_save = fixture_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(isp_head, NIFixtureState),
        VMSTATE_UINT8_EQUAL(card_device, NIFixtureState),
        VMSTATE_SINGLE(management, NIFixtureState, 0,
                       vmstate_info_uint8_equal, bool),
        VMSTATE_STRUCT_ARRAY(owners, NIFixtureState, 2, 0,
                             vmstate_management_owner, SGIL1QueryOwner),
        VMSTATE_STRUCT_ARRAY(associations, NIFixtureState, 2, 0,
                             vmstate_management_association,
                             SGIL1QueryAssociation),
        VMSTATE_STRUCT(attachment, NIFixtureState, 0,
                       vmstate_management_attachment, SGIL1QueryAttachment),
        VMSTATE_END_OF_LIST()
    },
};

static bool fixture_power_request(Object *receiver, SGIL1State *issuer,
    uint64_t identity, bool on, Error **errp)
{
    return sgi_origin300_pci_expansion_request_power(
        SGI_ORIGIN300_PCI_EXPANSION(receiver), issuer, identity, on, errp);
}

static bool fixture_power_operation(void *opaque, bool on, Error **errp)
{
    NIFixtureState *s = opaque;

    s->active_capture_result = DEVICE_GET_CLASS(s->chassis)->vmsd->pre_save(
        s->chassis);
    if (s->power_failure) {
        error_setg(errp, "injected power operation failure");
        return false;
    }
    return true;
}

static void fixture_build(DeviceState *dev, Error **errp)
{
    NIFixtureState *s = NI_FIXTURE(dev);
    hwaddr ram_bytes = s->ram_unmapped_tail ? RAM_BYTES - 0x1000 : RAM_BYTES;
    SGIBedrockState *compute;
    Error *local_error = NULL;
    SN1FabricEndpoint *bic_endpoint;
    static const char *const port_props[] = {
        "chip1-e-port", "chip1-f-port", "chip2-e-port", "chip2-f-port",
    };
    static const uint8_t ports[] = { 8, 9, 0xc, 0xd };
    unsigned i;

    if ((s->routed && s->management) || (s->routed_pair && !s->routed)) {
        error_setg(errp, "Routed fixture needs routed=true and "
                   "management=false");
        return;
    }
    if (s->ram_split_enabled && s->split_write_observed) {
        error_setg(errp, "choose one split RAM observation fixture");
        return;
    }
    if (s->card_device > 2) {
        error_setg(errp, "Card device must be 0, 1 or 2");
        return;
    }
    if (s->isp_head != UINT8_MAX && s->isp_head >= SGI_ORIGIN300_PCI_HEADS) {
        error_setg(errp, "Invalid ISP1040 experiment head %u", s->isp_head);
        return;
    }
    if (!memory_region_init_ram(&s->ram, OBJECT(s), "ni-fixture.ram",
                                ram_bytes, errp)) {
        return;
    }
    if (s->ram_split_enabled) {
        if (!memory_region_init_ram(&s->ram_split, OBJECT(s),
                                    "ni-fixture.ram-split", 4, errp)) {
            return;
        }
        memory_region_add_subregion_overlap(&s->ram, 0x8ffc,
                                            &s->ram_split, 1);
    }
    if (s->split_write_observed) {
        for (i = 0; i < 2; i++) {
            NISplitWriteLeaf *leaf = &s->split_write_leaf[i];
            g_autofree char *name = g_strdup_printf(
                "ni-fixture.split-write-%u", i);

            memory_region_init_io(&leaf->region, OBJECT(s),
                                  &split_write_leaf_ops, leaf, name, 4);
            leaf->region.disable_reentrancy_guard = true;
            memory_region_add_subregion_overlap(&s->ram, 0x8ff8 + i * 4,
                                                &leaf->region, 1);
        }
    }
    if (s->ram_error_enabled) {
        memory_region_init_io(&s->ram_error, OBJECT(s), &ram_error_ops, s,
                              "ni-fixture.ram-error", 4);
        s->ram_error.disable_reentrancy_guard = true;
        memory_region_add_subregion_overlap(&s->ram, 0x8ffc,
                                            &s->ram_error, 1);
    }
    if (s->ram_overlay_enabled) {
        memory_region_init_io(&s->ram_overlay, OBJECT(s), &ram_overlay_ops, s,
                              "ni-fixture.ram-overlay", 8);
        /* Packet writes reenter this fixture from its requester MMIO region. */
        s->ram_overlay.disable_reentrancy_guard = true;
        memory_region_add_subregion_overlap(&s->ram, 0x9000,
                                            &s->ram_overlay, 1);
    }
    if (s->ram_device_enabled) {
        memory_region_init_ram_device_ptr(&s->ram_device, OBJECT(s),
                                          "ni-fixture.ram-device", 8,
                                          s->ram_device_bytes);
        memory_region_add_subregion_overlap(&s->ram, 0xa000,
                                            &s->ram_device, 1);
    }
    if (s->ram_rom_enabled) {
        if (!memory_region_init_rom(&s->ram_rom, OBJECT(s),
                                    "ni-fixture.ram-rom", 8, errp)) {
            return;
        }
        memory_region_add_subregion_overlap(&s->ram, 0xb000,
                                            &s->ram_rom, 1);
    }
    if (s->ram_write_error_enabled) {
        memory_region_init_io(&s->ram_write_error, OBJECT(s),
                              &ram_write_error_ops, s,
                              "ni-fixture.ram-write-error", 8);
        s->ram_write_error.disable_reentrancy_guard = true;
        memory_region_add_subregion_overlap(&s->ram, 0xc000,
                                            &s->ram_write_error, 1);
    }
    address_space_init(&s->ram_as, &s->ram, "ni-fixture.ram");
    s->compute = qdev_new(TYPE_SGI_BEDROCK);
    object_property_add_child(OBJECT(s), "compute", OBJECT(s->compute));
    compute = SGI_BEDROCK(s->compute);
    qdev_prop_set_uint8(s->compute, "revision", 2);
    qdev_prop_set_uint64(s->compute, "device-mask-reset",
                         s->compute_device_mask);
    qdev_prop_set_uint32(s->compute, "processor-count", s->compute_origins);
    qdev_prop_set_uint32(DEVICE(&compute->lb), "node-number",
                         s->compute_number);
    if (!object_property_set_link(OBJECT(s->compute), "dma-memory",
                                  OBJECT(&s->ram), errp) ||
        !sysbus_realize(SYS_BUS_DEVICE(s->compute), errp)) {
        return;
    }
    address_space_init(&s->hub_as, sysbus_mmio_get_region(
        SYS_BUS_DEVICE(s->compute), 0), "ni-fixture.hub");
    s->endpoint = (SN1FabricEndpoint) {
        .owner = OBJECT(s),
        .bedrock = compute,
        .placement = 3,
        .processor_origins = s->compute_origins,
        .ready = true,
        .place_claims = fixture_place_claims,
        .processor_rw = fixture_processor_rw,
        .destination_rw = fixture_destination_rw,
    };
    s->chassis = qdev_new(TYPE_SGI_ORIGIN300_PCI_EXPANSION);
    object_property_add_child(OBJECT(s), "chassis", OBJECT(s->chassis));
    qdev_prop_set_uint32(s->chassis, "placement", 42);
    qdev_prop_set_uint32(s->chassis, "uart-origin-count",
        s->uart_origins == UINT32_MAX ? s->compute_origins : s->uart_origins);
    qdev_prop_set_uint8(s->chassis, "node-number", s->bic_number);
    qdev_prop_set_uint8(s->chassis, "bedrock-revision", 2);
    qdev_prop_set_uint8(s->chassis, "xbridge-revision", 2);
    qdev_prop_set_string(s->chassis, "bus-prefix", "ni-fixture-");
    for (i = 0; i < 4; i++) {
        qdev_prop_set_uint8(s->chassis, port_props[i], ports[i]);
    }
    if (s->intx_map) {
        SGIOrigin300PciIntxMap map;

        for (unsigned head = 0; head < SGI_ORIGIN300_PCI_HEADS; head++) {
            for (unsigned device = 0; device < 2; device++) {
                map.pin[head][device][0] = device + 1;
                map.pin[head][device][1] = device + 5;
                map.pin[head][device][2] = device + 1;
                map.pin[head][device][3] = device + 5;
            }
        }
        if (s->intx_map == 2) {
            map.pin[0][0][0] = 3;
            map.pin[0][0][2] = 3;
        }
        if (!sgi_origin300_pci_expansion_set_intx_map(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis), &map, errp)) {
            return;
        }
    }
    if (s->power) {
        if (!s->management) {
            error_setg(errp, "power fixture needs management owner");
            return;
        }
        s->board = qdev_new(TYPE_SGI_BIC_BOARD_INTERFACE);
        object_property_add_child(OBJECT(s), "board", OBJECT(s->board));
        qdev_prop_set_uint64(s->board, "identity", 0xc000);
        qdev_prop_set_bit(s->board, "initial-latch-set", true);
        qdev_prop_set_uint16(s->board, "initial-latch", 0x1234);
        if (!qdev_realize(s->board, NULL, errp) ||
            !sgi_origin300_pci_expansion_attach_board_interface(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis),
                SGI_BIC_BOARD_INTERFACE(s->board), errp)) {
            return;
        }
        device_cold_reset(s->board);
        s->l1[1] = qdev_new(TYPE_SGI_L1);
        object_property_add_child(OBJECT(s), "l1power", OBJECT(s->l1[1]));
        qdev_prop_set_string(s->l1[1], "brick-type", "pci-expansion");
        if (!sgi_origin300_pci_expansion_bind_power(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis), SGI_L1(s->l1[1]),
                s->owners[1].identity, s->initial_power,
                fixture_power_operation, s, errp) ||
            !sgi_l1_bind_expansion_power(SGI_L1(s->l1[1]), OBJECT(s->chassis),
                s->owners[1].identity, fixture_power_request, errp)) {
            return;
        }
    }
    if (!s->storage_late && (s->storage || s->storage_drive)) {
        if (!s->storage || !s->storage_drive ||
            !sgi_origin300_pci_expansion_bind_storage(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis),
                s->storage_module_id ? s->storage_module_id : "fixture-module",
                s->storage_controller_id ? s->storage_controller_id :
                    "fixture-controller",
                    blk_by_name(s->storage_drive), errp)) {
            if (!s->storage || !s->storage_drive) {
                error_setg(errp, "storage fixture needs selection and backend");
            }
            return;
        }
    }
    if (!sgi_origin300_pci_expansion_enable_ni_route(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis), errp)) {
        return;
    }
    if (s->processor_absence &&
        !sgi_origin300_pci_expansion_enable_processor_absence(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis), errp)) {
        return;
    }
    if (s->processor_absence) {
        Error *error = NULL;

        s->absence_duplicate_refused =
            !sgi_origin300_pci_expansion_enable_processor_absence(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis), &error);
        error_free(error);
    }
    if (s->pending_registers &&
        !sgi_origin300_pci_expansion_enable_pending_registers(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis), s->compute_origins,
            errp)) {
        return;
    }
    if (!sysbus_realize(SYS_BUS_DEVICE(s->chassis), errp)) {
        return;
    }
    if (s->storage_late) {
        Error *error = NULL;

        s->storage_late_refused = !sgi_origin300_pci_expansion_bind_storage(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis), "fixture-module",
            "fixture-controller", blk_by_name(s->storage_drive), &error);
        error_free(error);
    }
    for (unsigned view = 0; view < 12; view++) {
        address_space_init(&s->power_views[view],
            sysbus_mmio_get_region(SYS_BUS_DEVICE(s->chassis), view),
            "fixture.power-view");
    }
    s->power_views_initialized = true;
    bic_endpoint = SGI_SN1_FABRIC_GET_CLASS(s->chassis)->endpoint(
        OBJECT(s->chassis));
    if (s->routed) {
        s->route_chip = qdev_new(TYPE_SGI_SN1_ROUTER);
        object_property_add_child(OBJECT(s), "route-chip",
                                  OBJECT(s->route_chip));
        if (!sysbus_realize(SYS_BUS_DEVICE(s->route_chip), errp)) {
            return;
        }
    }
    if (s->connected) {
        s->cable = qdev_new(TYPE_SGI_NET_CABLE);
        object_property_add_child(OBJECT(s), "cable", OBJECT(s->cable));
        sgi_net_cable_set_end(SGI_NET_CABLE(s->cable), 0, OBJECT(compute), 0);
        sgi_net_cable_set_end(SGI_NET_CABLE(s->cable), 1,
            s->routed ? OBJECT(s->route_chip) : OBJECT(bic_endpoint->bedrock),
            s->routed ? (s->routed_pair ? 2 : 1) : 0);
        if (!qdev_realize(s->cable, NULL, errp) ||
            !object_property_set_link(OBJECT(compute), "net-cable",
                                      OBJECT(s->cable), errp) ||
            !object_property_set_link(
                s->routed ? OBJECT(s->route_chip) :
                            OBJECT(bic_endpoint->bedrock),
                s->routed ? (s->routed_pair ? "port2-cable" : "port1-cable") :
                            "net-cable",
                OBJECT(s->cable), errp)) {
            return;
        }
        if (s->routed_pair) {
            s->route_chip_next = qdev_new(TYPE_SGI_SN1_ROUTER);
            object_property_add_child(OBJECT(s), "route-chip-next",
                                      OBJECT(s->route_chip_next));
            if (!sysbus_realize(SYS_BUS_DEVICE(s->route_chip_next), errp)) {
                return;
            }
            s->route_middle_cable = qdev_new(TYPE_SGI_NET_CABLE);
            object_property_add_child(OBJECT(s), "route-middle-cable",
                                      OBJECT(s->route_middle_cable));
            sgi_net_cable_set_end(SGI_NET_CABLE(s->route_middle_cable), 0,
                                 OBJECT(s->route_chip), 5);
            sgi_net_cable_set_end(SGI_NET_CABLE(s->route_middle_cable), 1,
                                 OBJECT(s->route_chip_next), 7);
            if (!qdev_realize(s->route_middle_cable, NULL, errp) ||
                !object_property_set_link(OBJECT(s->route_chip), "port5-cable",
                                          OBJECT(s->route_middle_cable),
                                          errp) ||
                !object_property_set_link(OBJECT(s->route_chip_next),
                                          "port7-cable",
                                          OBJECT(s->route_middle_cable),
                                          errp)) {
                return;
            }
        }
        if (s->routed) {
            s->route_cable = qdev_new(TYPE_SGI_NET_CABLE);
            object_property_add_child(OBJECT(s), "route-cable",
                                      OBJECT(s->route_cable));
            sgi_net_cable_set_end(SGI_NET_CABLE(s->route_cable), 0,
                                 s->routed_pair ? OBJECT(s->route_chip_next) :
                                                  OBJECT(s->route_chip),
                                 s->routed_pair ? 3 : 4);
            sgi_net_cable_set_end(SGI_NET_CABLE(s->route_cable), 1,
                                 OBJECT(bic_endpoint->bedrock), 0);
            if (!qdev_realize(s->route_cable, NULL, errp) ||
                !object_property_set_link(
                    s->routed_pair ? OBJECT(s->route_chip_next) :
                                     OBJECT(s->route_chip),
                    s->routed_pair ? "port3-cable" : "port4-cable",
                    OBJECT(s->route_cable), errp) ||
                !object_property_set_link(OBJECT(bic_endpoint->bedrock),
                                          "net-cable",
                                          OBJECT(s->route_cable), errp)) {
                return;
            }
        }
    }
    for (i = 0; i < 6; i++) {
        bool isp = i == s->isp_head;
        DeviceState *card = qdev_new(isp ? "qlogic-isp1040" :
                                     s->wide_card ? TYPE_NI_WIDE_CARD :
                                     TYPE_NI_CARD);
        PCIBus *bus = sgi_origin300_pci_expansion_bus(
            SGI_ORIGIN300_PCI_EXPANSION(s->chassis), i);
        g_autofree char *name = g_strdup_printf("card%u", i);

        object_property_add_child(OBJECT(s), name, OBJECT(card));
        s->cards[i] = card;
        if (!isp) {
            qdev_prop_set_uint32(card, "signature", 0xabc00000 + i);
        }
        qdev_prop_set_uint32(card, "addr", PCI_DEVFN(s->card_device, 0));
        if (s->intx_map && !isp) {
            qdev_prop_set_bit(card, "multifunction", true);
        }
        if (!qdev_realize(card, BUS(bus), errp)) {
            return;
        }
        if (isp) {
            address_space_init(&s->adapter_work,
                PCI_DEVICE(card)->io_regions[1].memory, "fixture.adapter-work");
            s->adapter_work_initialized = true;
        }
    }
    if (s->intx_map) {
        for (i = 0; i < SGI_ORIGIN300_PCI_HEADS; i++) {
            PCIBus *bus = sgi_origin300_pci_expansion_bus(
                SGI_ORIGIN300_PCI_EXPANSION(s->chassis), i);

            if (i == s->isp_head) {
                continue;
            }
            for (unsigned device = 1;
                 device <= (s->intx_map == 3 ? 3 : 2); device++) {
                for (unsigned pin = 0; pin < PCI_NUM_PINS; pin++) {
                    DeviceState *card;
                    g_autofree char *name = NULL;

                    if (device == s->card_device && pin == 0) {
                        continue;
                    }
                    card = qdev_new(TYPE_NI_CARD);
                    name = g_strdup_printf("card%u-dev%u-pin%u",
                                           i, device, pin);
                    object_property_add_child(OBJECT(s), name, OBJECT(card));
                    qdev_prop_set_uint32(card, "signature", 0xabc00000 + i);
                    qdev_prop_set_uint8(card, "interrupt-pin", pin + 1);
                    qdev_prop_set_bit(card, "multifunction", true);
                    qdev_prop_set_uint32(card, "addr", PCI_DEVFN(device, pin));
                    if (!qdev_realize(card, BUS(bus), errp)) {
                        return;
                    }
                }
            }
        }
    }
    for (i = 0; i < 2; i++) {
        NIRequester *r = &s->requester[i];
        g_autofree char *name = g_strdup_printf("ni-fixture.requester%u", i);

        r->fixture = s;
        r->origin = i;
        memory_region_init_io(&r->view, OBJECT(s), &requester_ops, r,
                              name, UINT64_C(1) << 42);
        sysbus_init_mmio(SYS_BUS_DEVICE(s), &r->view);
    }
    if (s->clear_wide_mask) {
        Object *chip = object_resolve_path_component(OBJECT(s->chassis), "u0");
        Object *head = chip ? object_resolve_path_component(chip, "head-e") :
                              NULL;

        if (!head) {
            error_setg(errp, "NI fixture has no U0 head E");
            return;
        }
        SGI_XBRIDGE_HEAD(head)->wide_slot_mask &= ~BIT(s->card_device);
    }
    memory_region_init_io(&s->status, OBJECT(s), &status_ops, s,
                          "ni-fixture.status", 200);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->status);
    memory_region_init_alias(&s->ram_observation, OBJECT(s),
        "ni-fixture.ram-observation", &s->ram, 0, ram_bytes);
    memory_region_init_alias(&s->compute_observation, OBJECT(s),
        "ni-fixture.compute-observation", sysbus_mmio_get_region(
            SYS_BUS_DEVICE(s->compute), 0), 0, SGI_BEDROCK_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->ram_observation);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->compute_observation);
    if (s->routed) {
        memory_region_init_alias(&s->router_observation, OBJECT(s),
            "ni-fixture.router-observation", sysbus_mmio_get_region(
                SYS_BUS_DEVICE(s->route_chip), 0), 0, 0x600008);
        sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->router_observation);
        if (s->routed_pair) {
            memory_region_init_alias(&s->router_next_observation, OBJECT(s),
                "fixture.router-next", sysbus_mmio_get_region(
                    SYS_BUS_DEVICE(s->route_chip_next), 0), 0, 0x600008);
            sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->router_next_observation);
        }
    }
    if (s->management) {
        for (i = 0; i < 2; i++) {
            g_autofree char *controller = g_strdup_printf("l1%u", i);
            g_autofree char *uart = g_strdup_printf("uart%u", i);
            g_autofree char *view = g_strdup_printf("ni-fixture.uart%u", i);

            if (!s->l1[i]) {
                s->l1[i] = qdev_new(TYPE_SGI_L1);
                object_property_add_child(OBJECT(s), controller,
                                           OBJECT(s->l1[i]));
            }
            qdev_prop_set_string(s->l1[i], "brick-type",
                                 i ? "pci-expansion" : "ip45");
            qdev_prop_set_uint32(s->l1[i], "rack", 1);
            qdev_prop_set_uint32(s->l1[i], "bay", i + 1);
            qdev_prop_set_bit(s->l1[i], "auto-power", false);
            qdev_prop_set_bit(s->l1[i], "network-422", false);
            if (s->record[i]) {
                QList *records = qlist_new();

                qlist_append_str(records, s->record[i]);
                qdev_prop_set_array(s->l1[i], "board-record-eeprom", records);
            }
            if (!qdev_realize(s->l1[i], NULL, errp)) {
                return;
            }
            s->owners[i].controller = SGI_L1(s->l1[i]);
            s->uart[i] = qdev_new(TYPE_SGI_L1_UART);
            object_property_add_child(OBJECT(s), uart, OBJECT(s->uart[i]));
            if (!object_property_set_link(OBJECT(s->uart[i]), "controller",
                                          OBJECT(s->l1[i]), errp) ||
                !sysbus_realize(SYS_BUS_DEVICE(s->uart[i]), errp)) {
                return;
            }
            /* Observation port, not a claimed BIC guest UART aperture. */
            memory_region_init_alias(&s->uart_view[i], OBJECT(s), view,
                sysbus_mmio_get_region(SYS_BUS_DEVICE(s->uart[i]), 0),
                0, SGI_L1_SIZE);
            sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->uart_view[i]);
        }
        if (s->power && !sgi_l1_bind_power_command(SGI_L1(s->l1[0]),
                SGI_L1(s->l1[1]), s->owners[1].identity, errp)) {
            return;
        }
        if (s->power) {
            qemu_register_resettable(OBJECT(s->l1[0]));
            qemu_register_resettable(OBJECT(s->l1[1]));
            qemu_register_resettable(OBJECT(s->board));
            s->power_reset_registered = true;
        }
        s->associations[0] = (SGIL1QueryAssociation) { 0, 1, true };
        s->associations[1] = (SGIL1QueryAssociation) { 1, 0, true };
        sgi_l1_query_router_init(&s->router, s->owners, 2,
                                s->associations, 2, &local_error);
        if (local_error) {
            error_propagate(errp, local_error);
            return;
        }
        if (!sgi_l1_query_router_set_attached(&s->router, &s->attachment,
                                              1, errp)) {
            sgi_l1_query_router_destroy(&s->router);
            return;
        }
        memory_region_init_io(&s->management_control, OBJECT(s),
                              &management_ops, s,
                              "ni-fixture.management", 0xe00);
        sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->management_control);
    }
}

/* Build the fixture in one memory transaction, as a machine's builder does. */
static void fixture_realize(DeviceState *dev, Error **errp)
{
    memory_region_transaction_begin();
    fixture_build(dev, errp);
    memory_region_transaction_commit();
}

static const Property fixture_properties[] = {
    DEFINE_PROP_BOOL("ram-overlay", NIFixtureState, ram_overlay_enabled, false),
    DEFINE_PROP_BOOL("ram-split", NIFixtureState, ram_split_enabled, false),
    DEFINE_PROP_BOOL("split-write-observed", NIFixtureState,
                     split_write_observed, false),
    DEFINE_PROP_BOOL("ram-error-half", NIFixtureState,
                     ram_error_enabled, false),
    DEFINE_PROP_BOOL("ram-device", NIFixtureState, ram_device_enabled, false),
    DEFINE_PROP_BOOL("ram-rom", NIFixtureState, ram_rom_enabled, false),
    DEFINE_PROP_BOOL("ram-write-error", NIFixtureState,
                     ram_write_error_enabled, false),
    DEFINE_PROP_BOOL("ram-unmapped-tail", NIFixtureState, ram_unmapped_tail,
                     false),
    DEFINE_PROP_UINT32("compute-origins", NIFixtureState, compute_origins, 2),
    DEFINE_PROP_UINT32("uart-origins", NIFixtureState,
                       uart_origins, UINT32_MAX),
    DEFINE_PROP_BOOL("storage", NIFixtureState, storage, false),
    DEFINE_PROP_BOOL("storage-late", NIFixtureState, storage_late, false),
    DEFINE_PROP_STRING("storage-module-id", NIFixtureState, storage_module_id),
    DEFINE_PROP_STRING("storage-controller-id", NIFixtureState,
                       storage_controller_id),
    DEFINE_PROP_STRING("storage-drive", NIFixtureState, storage_drive),
    DEFINE_PROP_BOOL("pending-registers", NIFixtureState,
                     pending_registers, false),
    DEFINE_PROP_BOOL("processor-absence", NIFixtureState,
                     processor_absence, false),
    DEFINE_PROP_BOOL("power", NIFixtureState, power, false),
    DEFINE_PROP_BOOL("initial-power", NIFixtureState, initial_power, true),
    DEFINE_PROP_BOOL("management", NIFixtureState, management, false),
    DEFINE_PROP_BOOL("routed", NIFixtureState, routed, false),
    DEFINE_PROP_BOOL("routed-pair", NIFixtureState, routed_pair, false),
    DEFINE_PROP_STRING("record0", NIFixtureState, record[0]),
    DEFINE_PROP_STRING("record1", NIFixtureState, record[1]),
    DEFINE_PROP_UINT64("identity0", NIFixtureState, owners[0].identity, 101),
    DEFINE_PROP_UINT64("identity1", NIFixtureState, owners[1].identity, 102),
    DEFINE_PROP_UINT32("attached-issuer", NIFixtureState, attachment.issuer, 0),
    DEFINE_PROP_UINT32("attached-owner", NIFixtureState, attachment.owner, 1),
    DEFINE_PROP_UINT8("intx-map", NIFixtureState, intx_map, 0),
    DEFINE_PROP_UINT8("card-device", NIFixtureState, card_device, 1),
    DEFINE_PROP_BOOL("wide-card", NIFixtureState, wide_card, false),
    DEFINE_PROP_BOOL("clear-wide-mask", NIFixtureState,
                     clear_wide_mask, false),
    DEFINE_PROP_UINT8("isp-head", NIFixtureState, isp_head, UINT8_MAX),
    DEFINE_PROP_UINT8("compute-number", NIFixtureState, compute_number, 3),
    DEFINE_PROP_UINT8("bic-number", NIFixtureState, bic_number, 7),
    DEFINE_PROP_BOOL("connected", NIFixtureState, connected, true),
    DEFINE_PROP_UINT64("compute-device-mask", NIFixtureState,
                       compute_device_mask, UINT64_MAX),
};

static void fixture_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    SN1FabricClass *fc = SGI_SN1_FABRIC_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = fixture_realize;
    dc->unrealize = fixture_unrealize;
    dc->vmsd = &vmstate_fixture;
    rc->phases.hold = fixture_reset_hold;
    dc->desc = "Synthetic compute/BIC direct NI fixture";
    dc->user_creatable = true;
    device_class_set_props(dc, fixture_properties);
    fc->endpoint = fixture_endpoint;
}

static const TypeInfo fixture_types[] = {
    {
        .name = TYPE_NI_CARD,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(NICardState),
        .class_init = card_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_CONVENTIONAL_PCI_DEVICE },
            { }
        },
    },
    {
        .name = TYPE_NI_WIDE_CARD,
        .parent = TYPE_NI_CARD,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_PCI_64BIT_DEVICE },
            { }
        },
    },
    {
        .name = TYPE_NI_FIXTURE,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(NIFixtureState),
        .class_init = fixture_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_SGI_SN1_FABRIC },
            { }
        },
    },
};

DEFINE_TYPES(fixture_types)
