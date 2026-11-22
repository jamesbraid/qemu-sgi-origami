/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI SHub 2: the identity words the firmware reads first. Any other offset
 * is refused and logged, never answered.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/bitops.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "hw/ia64/sgi-shub2.h"

/* Local-window offsets of the rows. */
#define SHUB2_CHIP_WORD                 0x0ULL
#define SHUB2_SLICE_WORD                0x20020010ULL
#define SHUB2_ADDRESS_MODE_WORD         0x20110000ULL
#define SHUB2_PROCESSOR_TYPE_WORD       0x20110010ULL
#define SHUB2_NODE_WORD                 0x10060f00ULL

#define SHUB2_CHIP_PART                 0x254
#define SHUB2_CHIP_PART_SHIFT           12
#define SHUB2_NODE_WORD_NASID_SHIFT     32
#define SHUB2_NODE_WORD_NASID_BITS      14
/* Bits 53:32 (NASID and sharing fields) and bit 55 (range check). */
#define SHUB2_NODE_WORD_WRITABLE \
    (MAKE_64BIT_MASK(32, 22) | BIT_ULL(55))
/* The NASID sits at bit 40 - address-mode of the global window address. */
#define SHUB2_NASID_SHIFT_BASE          40

typedef struct Shub2Row {
    hwaddr offset;
    bool writable;
} Shub2Row;

static const Shub2Row shub2_rows[] = {
    { SHUB2_CHIP_WORD },
    { SHUB2_SLICE_WORD },
    { SHUB2_ADDRESS_MODE_WORD },
    { SHUB2_PROCESSOR_TYPE_WORD },
    { SHUB2_NODE_WORD, true },
};

/*
 * An access the model does not implement: log it and fail the transaction.
 * The line has the form sgi-shub's refusals use.
 */
static MemTxResult shub2_refuse(hwaddr offset, unsigned size, bool write,
                                uint64_t value, const char *why,
                                MemTxResult r)
{
    qemu_log_mask(LOG_UNIMP, "sgi-shub2: unsupported %s at 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 ": %s\n",
                  write ? "write" : "read", offset, size, value, why);
    return r;
}

/* No row at @offset is a decode error; a width or direction it lacks is not. */
static MemTxResult shub2_decode(hwaddr offset, unsigned size, bool write,
                                uint64_t value, const Shub2Row **row)
{
    *row = NULL;
    for (unsigned i = 0; i < ARRAY_SIZE(shub2_rows); i++) {
        if (shub2_rows[i].offset == offset) {
            *row = &shub2_rows[i];
            break;
        }
    }
    if (!*row) {
        return shub2_refuse(offset, size, write, value,
                            "register not modelled", MEMTX_DECODE_ERROR);
    }
    if (size != 8) {
        return shub2_refuse(offset, size, write, value,
                            "register is 64 bits wide", MEMTX_ERROR);
    }
    if (write && !(*row)->writable) {
        return shub2_refuse(offset, size, write, value,
                            "register is read-only", MEMTX_ERROR);
    }
    return MEMTX_OK;
}

unsigned sgi_shub2_nasid(SGIShub2State *s)
{
    return extract64(s->node_word, SHUB2_NODE_WORD_NASID_SHIFT,
                     SHUB2_NODE_WORD_NASID_BITS);
}

void sgi_shub2_add_nasid_notifier(SGIShub2State *s, Notifier *notifier)
{
    notifier_list_add(&s->nasid_notifiers, notifier);
}

/* The NASID was written, reset or loaded: move the window, tell the board. */
static void shub2_global_remap(SGIShub2State *s)
{
    unsigned shift = SHUB2_NASID_SHIFT_BASE - s->address_mode;

    memory_region_set_address(&s->global_mmr, SGI_SHUB2_GLOBAL_MMR_BASE |
                              (uint64_t)sgi_shub2_nasid(s) << shift);
    notifier_list_notify(&s->nasid_notifiers, s);
}

static MemTxResult shub2_read(void *opaque, hwaddr offset, uint64_t *data,
                              unsigned size, MemTxAttrs attrs)
{
    SGIShub2State *s = opaque;
    const Shub2Row *row = NULL;
    MemTxResult r = shub2_decode(offset, size, false, 0, &row);

    *data = 0;
    if (r != MEMTX_OK) {
        return r;
    }
    switch (row->offset) {
    case SHUB2_CHIP_WORD:
        *data = (uint64_t)SHUB2_CHIP_PART << SHUB2_CHIP_PART_SHIFT;
        break;
    case SHUB2_SLICE_WORD:
        *data = (s->slice_cpu[0] ? 1 : 0) | (s->slice_cpu[1] ? 2 : 0);
        break;
    case SHUB2_ADDRESS_MODE_WORD:
        *data = s->address_mode;
        break;
    case SHUB2_NODE_WORD:
        *data = s->node_word;
        break;
    case SHUB2_PROCESSOR_TYPE_WORD:
        break;
    }
    return MEMTX_OK;
}

static MemTxResult shub2_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    SGIShub2State *s = opaque;
    const Shub2Row *row = NULL;
    MemTxResult r = shub2_decode(offset, size, true, value, &row);

    if (r != MEMTX_OK) {
        return r;
    }
    /* Only the node identification word is writable. */
    g_assert(row->offset == SHUB2_NODE_WORD);
    if ((value ^ s->node_word) & ~SHUB2_NODE_WORD_WRITABLE) {
        return shub2_refuse(offset, size, true, value,
                            "bits outside the NASID, sharing and range fields",
                            MEMTX_ERROR);
    }
    s->node_word = value;
    shub2_global_remap(s);
    return MEMTX_OK;
}

static const MemoryRegionOps shub2_ops = {
    .read_with_attrs = shub2_read,
    .write_with_attrs = shub2_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void shub2_reset_hold(Object *obj, ResetType type)
{
    SGIShub2State *s = SGI_SHUB2(obj);

    s->node_word = 0;
    shub2_global_remap(s);
}

static void shub2_realize(DeviceState *dev, Error **errp)
{
    SGIShub2State *s = SGI_SHUB2(dev);

    if (s->address_mode > 4) {
        error_setg(errp, "sgi-shub2: address-mode %u is above 4",
                   s->address_mode);
        return;
    }
}

static void shub2_init(Object *obj)
{
    SGIShub2State *s = SGI_SHUB2(obj);

    notifier_list_init(&s->nasid_notifiers);
    memory_region_init_io(&s->local_mmr, obj, &shub2_ops, s,
                          "sgi-shub2.local-mmr", SGI_SHUB2_MMR_SIZE);
    memory_region_init_io(&s->global_mmr, obj, &shub2_ops, s,
                          "sgi-shub2.global-mmr", SGI_SHUB2_MMR_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->local_mmr);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->global_mmr);
}

#define SHUB2_SLICE_CPU(n) \
    DEFINE_PROP_LINK("slice" #n "-cpu", SGIShub2State, slice_cpu[n], \
                     TYPE_CPU, CPUState *)

static const Property shub2_properties[] = {
    DEFINE_PROP_UINT8("address-mode", SGIShub2State, address_mode, 0),
    SHUB2_SLICE_CPU(0),
    SHUB2_SLICE_CPU(1),
};

static int shub2_post_load(void *opaque, int version_id)
{
    shub2_global_remap(opaque);
    return 0;
}

static const VMStateDescription shub2_vmstate = {
    .name = "sgi-shub2",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = shub2_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(node_word, SGIShub2State),
        VMSTATE_END_OF_LIST()
    },
};

static void shub2_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI SHub 2 node controller (local and global MMR windows)";
    dc->realize = shub2_realize;
    dc->vmsd = &shub2_vmstate;
    device_class_set_props(dc, shub2_properties);
    rc->phases.hold = shub2_reset_hold;
}

static const TypeInfo shub2_type = {
    .name = TYPE_SGI_SHUB2,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIShub2State),
    .instance_init = shub2_init,
    .class_init = shub2_class_init,
};

static void shub2_register_types(void)
{
    type_register_static(&shub2_type);
}

type_init(shub2_register_types)
