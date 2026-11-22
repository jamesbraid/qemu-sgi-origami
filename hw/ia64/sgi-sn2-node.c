/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * An SN2 node: one SHub, its processors, memory, boot flash and junk-bus
 * UART, and the address views its processors and its SHub's DMA see. What a
 * board or brick adds (PIC riser, L1, cables, claims) is the machine's.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "block/block.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/ia64/sgi-shub-uart.h"
#include "hw/ia64/sgi-sn2-node.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "system/block-backend.h"
#include "system/blockdev.h"

#define SN2_NODE_FLASH_BASE 0xffa00000ULL
#define SN2_NODE_FLASH_SIZE (6 * MiB)
/* The node's 16550 is device 4 on the SHub junk bus (offset 0x7fed40000). */
#define SN2_NODE_UART_JUNK_BUS_DEVICE 4
#define SN2_NODE_MAX_CPUS 2

/* The constants of one SHub generation's address decode. */
typedef struct SGISN2AddressMap {
    unsigned nasid_shift;
    hwaddr local_mmr;
    hwaddr global_mmr;
    hwaddr cacheable;
    hwaddr local_memory;
} SGISN2AddressMap;

static const SGISN2AddressMap sn2_shub1_map = {
    .nasid_shift = SGI_SHUB_NASID_SHIFT,
    .local_mmr = SGI_SHUB_LOCAL_MMR_BASE,
    .global_mmr = SGI_SHUB_GLOBAL_MMR_BASE,
    .cacheable = SGI_SHUB_CACHEABLE_BASE,
    .local_memory = SGI_SHUB_LOCAL_MEMORY_BASE,
};

struct SGISN2NodeState {
    DeviceState parent_obj;

    uint32_t index;
    char *shub_type;
    uint32_t nr_cpus;
    char *cpu_type;
    MemoryRegion *ram;
    MemoryRegion *fabric;
    uint32_t rack;
    uint32_t bay;
    uint32_t slab;
    uint32_t partition;
    SGIL1SN2State *l1;
    uint32_t l1_link;
    char *flash_node;

    SGIShubState shub;
    SGIShubUartState uart;
    CPUState *cpu[SN2_NODE_MAX_CPUS];
    void *prom_image;
    size_t prom_image_len;
    const SGISN2AddressMap *map;

    /* The processors' root and the SHub's DMA root, each over the fabric. */
    MemoryRegion cpu_view;
    MemoryRegion dma_view;
    MemoryRegion cpu_fabric;
    MemoryRegion dma_fabric;
    MemoryRegion cpu_ram_cacheable;
    MemoryRegion cpu_ram_local;
    MemoryRegion cpu_ram_compat;
    MemoryRegion dma_ram_cacheable;
    MemoryRegion hole;
    MemoryRegion flash_reset;
    Notifier nasid_notifier;
};

SGIShubState *sgi_sn2_node_shub(SGISN2NodeState *node)
{
    return &node->shub;
}

MemoryRegion *sgi_sn2_node_view(SGISN2NodeState *node)
{
    return &node->cpu_view;
}

MemoryRegion *sgi_sn2_node_ram(SGISN2NodeState *node)
{
    return node->ram;
}

hwaddr sgi_sn2_node_memory_address(SGISN2NodeState *node, unsigned nasid)
{
    return ((hwaddr)nasid << node->map->nasid_shift) | node->map->cacheable;
}

void sgi_sn2_node_set_prom_image(SGISN2NodeState *node, const void *image,
                                 size_t len)
{
    g_free(node->prom_image);
    node->prom_image = g_memdup2(image, len);
    node->prom_image_len = len;
}

/* Local compatibility space above 4 GiB is a hole: a load completes with 0. */
static MemTxResult sn2_node_hole_read(void *opaque, hwaddr addr,
                                      uint64_t *data, unsigned size,
                                      MemTxAttrs attrs)
{
    static unsigned logged;

    *data = 0;
    /* The first few only: a kernel's table walk can touch it often. */
    if (logged < 32) {
        logged++;
        qemu_log_mask(LOG_UNIMP, "sgi-sn2-node: load of %u bytes at 0x%"
                      HWADDR_PRIx " in the compatibility-space hole reads "
                      "zero (approximation)\n", size,
                      (hwaddr)(1ULL << 32) + addr);
    }
    return MEMTX_OK;
}

static MemTxResult sn2_node_hole_write(void *opaque, hwaddr addr,
                                       uint64_t data, unsigned size,
                                       MemTxAttrs attrs)
{
    qemu_log_mask(LOG_UNIMP, "sgi-sn2-node: unsupported write at 0x%"
                  HWADDR_PRIx " size %u value 0x%" PRIx64 "\n", addr, size,
                  data);
    return MEMTX_DECODE_ERROR;
}

static const MemoryRegionOps sn2_node_hole_ops = {
    .read_with_attrs = sn2_node_hole_read,
    .write_with_attrs = sn2_node_hole_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 8,
        .unaligned = true,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 8,
        .unaligned = true,
    },
};

/* Own memory in both views follows the SHub's NASID, as the claim does. */
static void sn2_node_place_ram(SGISN2NodeState *s)
{
    hwaddr addr = sgi_sn2_node_memory_address(s, sgi_shub_nasid(&s->shub));

    memory_region_transaction_begin();
    memory_region_set_address(&s->cpu_ram_cacheable, addr);
    memory_region_set_address(&s->dma_ram_cacheable, addr);
    memory_region_transaction_commit();
}

static void sn2_node_nasid_changed(Notifier *n, void *data)
{
    sn2_node_place_ram(container_of(n, SGISN2NodeState, nasid_notifier));
}

static bool sn2_node_check(SGISN2NodeState *s, Error **errp)
{
    if (s->shub_type && strcmp(s->shub_type, TYPE_SGI_SHUB)) {
        error_setg(errp, "sgi-sn2-node: shub-type %s is not supported",
                   s->shub_type);
        return false;
    }
    if (!s->fabric) {
        error_setg(errp, "sgi-sn2-node: the fabric link is not set");
        return false;
    }
    if (s->nr_cpus > SN2_NODE_MAX_CPUS) {
        error_setg(errp, "sgi-sn2-node: nr-cpus is at most %d",
                   SN2_NODE_MAX_CPUS);
        return false;
    }
    if (s->nr_cpus && (!s->cpu_type ||
        !object_class_dynamic_cast(object_class_by_name(s->cpu_type),
                                   TYPE_CPU))) {
        error_setg(errp, "sgi-sn2-node: cpu-type is not a CPU type");
        return false;
    }
    if (s->slab > 7) {
        error_setg(errp, "sgi-sn2-node: slab %u does not fit the identity "
                   "word", s->slab);
        return false;
    }
    /* The L1 answers each link as its own slab; the PROM compares both. */
    if (s->l1 && (s->slab != s->l1_link ||
                  !sgi_l1_sn2_link_at(s->l1, s->l1_link))) {
        error_setg(errp, "sgi-sn2-node: slab %u needs L1 link %u, which "
                   "the L1 lacks or numbers differently", s->slab,
                   s->l1_link);
        return false;
    }
    return true;
}

/* A bound node, else node 0's legacy -drive if=pflash, as on the 350. */
static BlockBackend *sn2_node_flash_blk(SGISN2NodeState *s, bool *owned,
                                        Error **errp)
{
    DriveInfo *dinfo;
    BlockDriverState *bs;
    BlockBackend *blk;

    *owned = false;
    if (!s->flash_node) {
        dinfo = s->index ? NULL : drive_get(IF_PFLASH, 0, 0);
        return dinfo ? blk_by_legacy_dinfo(dinfo) : NULL;
    }
    bs = bdrv_lookup_bs(s->flash_node, s->flash_node, errp);
    if (!bs) {
        return NULL;
    }
    blk = blk_new(qemu_get_aio_context(), 0, BLK_PERM_ALL);
    if (blk_insert_bs(blk, bs, errp) < 0) {
        blk_unref(blk);
        return NULL;
    }
    *owned = true;
    return blk;
}

static bool sn2_node_add_flash(SGISN2NodeState *s, Error **errp)
{
    BlockBackend *blk;
    bool owned, ok;
    uint8_t *array;

    blk = sn2_node_flash_blk(s, &owned, errp);
    if (s->flash_node && !blk) {
        return false;
    }
    ok = sgi_shub_add_prom_flash(&s->shub, blk, s->prom_image,
                                 s->prom_image_len, errp);
    if (owned) {
        /* The flash holds its own reference to the node. */
        blk_unref(blk);
    }
    if (!ok) {
        return false;
    }
    /* The reset window views the top 6 MiB of the chip's array. */
    array = memory_region_get_ram_ptr(sgi_shub_prom_flash_array(&s->shub));
    memory_region_init_ram_ptr(&s->flash_reset, OBJECT(s),
                               "sgi-sn2-node.flash.reset",
                               SN2_NODE_FLASH_SIZE,
                               array + SGI_SHUB_PROM_FLASH_IMAGE);
    memory_region_set_readonly(&s->flash_reset, true);
    memory_region_add_subregion_overlap(&s->cpu_view, SN2_NODE_FLASH_BASE,
                                        &s->flash_reset, 1);
    return true;
}

static void sn2_node_add_cpus(SGISN2NodeState *s)
{
    for (unsigned i = 0; i < s->nr_cpus; i++) {
        Object *obj = object_new(s->cpu_type);
        g_autofree char *name = g_strdup_printf("cpu%u", i);
        g_autofree char *link = g_strdup_printf("slice%u-cpu", i * 2);

        /* The generic PAL_A's DSA key block, read by br.ia's image check. */
        object_property_set_uint(obj, "pal-auth-key-addr", 0xffffa1d0,
                                 &error_abort);
        /* Id 0x0100 is the second front-side bus: slice 2. */
        object_property_set_uint(obj, "sapic-id", i << 8, &error_abort);
        object_property_set_link(obj, "memory", OBJECT(&s->cpu_view),
                                 &error_abort);
        object_property_add_child(OBJECT(s), name, obj);
        s->cpu[i] = CPU(obj);
        /* Slices 0 and 2 on SHub 1. */
        object_property_set_link(OBJECT(&s->shub), link, obj, &error_abort);
        object_unref(obj);
    }
    qdev_prop_set_bit(DEVICE(&s->shub), "no-cpus", !s->nr_cpus);
}

static bool sn2_node_add_uart(SGISN2NodeState *s, Error **errp)
{
    DeviceState *uart = DEVICE(&s->uart);

    qdev_prop_set_uint32(uart, "baudbase", 115200);
    if (s->l1) {
        qdev_prop_set_chr(uart, "chardev",
                          sgi_l1_sn2_link_at(s->l1, s->l1_link));
    }
    if (!sysbus_realize(SYS_BUS_DEVICE(uart), errp)) {
        return false;
    }
    sysbus_connect_irq(SYS_BUS_DEVICE(uart), 0,
                       qdev_get_gpio_in_named(DEVICE(&s->shub), "uart-irq",
                                              0));
    return sgi_shub_map_junk_bus(&s->shub, SN2_NODE_UART_JUNK_BUS_DEVICE,
                                 sysbus_mmio_get_region(SYS_BUS_DEVICE(uart),
                                                        0), errp);
}

/* Own memory over the shared space, in the processors' view and the DMA's. */
static void sn2_node_add_views(SGISN2NodeState *s)
{
    MemoryRegion *view = &s->cpu_view;
    g_autofree char *name = NULL;
    uint64_t size = s->ram ? memory_region_size(s->ram) : 0;

    memory_region_add_subregion_overlap(view, s->map->local_mmr,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->shub), 0), 1);
    /* The device moves this window when the firmware sets its NASID. */
    memory_region_add_subregion_overlap(view, s->map->global_mmr,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->shub), 1), 1);
    /* What nothing nearer answers goes over the cables, at address = offset. */
    memory_region_add_subregion_overlap(view, 0,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->shub), 2), -2);
    memory_region_init_io(&s->hole, OBJECT(s), &sn2_node_hole_ops, s,
                          "sgi-sn2-node.compat-hole", 7ULL << 32);
    memory_region_add_subregion_overlap(view, 1ULL << 32, &s->hole, -1);
    memory_region_init_alias(&s->cpu_fabric, OBJECT(s),
                             "sgi-sn2-node.cpu-fabric", s->fabric, 0,
                             UINT64_MAX);
    memory_region_add_subregion(view, 0, &s->cpu_fabric);
    memory_region_init_alias(&s->dma_fabric, OBJECT(s),
                             "sgi-sn2-node.dma-fabric", s->fabric, 0,
                             UINT64_MAX);
    memory_region_add_subregion(&s->dma_view, 0, &s->dma_fabric);
    if (!s->ram) {
        return;
    }
    /* SAL_B builds its own early stack table at 0x1000000. */
    memory_region_init_alias(&s->cpu_ram_compat, OBJECT(s),
                             "sgi-sn2-node.ram.compat", s->ram, 0, size);
    memory_region_add_subregion_overlap(view, 0, &s->cpu_ram_compat, 1);
    /* AS 0, space id 4: local memory whatever the NASID; SAL's copy uses it. */
    memory_region_init_alias(&s->cpu_ram_local, OBJECT(s),
                             "sgi-sn2-node.ram.local", s->ram, 0, size);
    memory_region_add_subregion_overlap(view, s->map->local_memory,
                                        &s->cpu_ram_local, 1);
    memory_region_init_alias(&s->cpu_ram_cacheable, OBJECT(s),
                             "sgi-sn2-node.ram.cacheable", s->ram, 0, size);
    memory_region_add_subregion_overlap(view, s->map->cacheable,
                                        &s->cpu_ram_cacheable, 1);
    memory_region_init_alias(&s->dma_ram_cacheable, OBJECT(s),
                             "sgi-sn2-node.dma.ram.cacheable", s->ram, 0,
                             size);
    memory_region_add_subregion_overlap(&s->dma_view, s->map->cacheable,
                                        &s->dma_ram_cacheable, 1);
}

static void sn2_node_realize(DeviceState *dev, Error **errp)
{
    SGISN2NodeState *s = SGI_SN2_NODE(dev);
    g_autofree char *cpu_view = g_strdup_printf("sgi-sn2-node%u.cpu", s->index);
    g_autofree char *dma_view = g_strdup_printf("sgi-sn2-node%u.dma", s->index);

    if (!sn2_node_check(s, errp)) {
        return;
    }
    s->map = &sn2_shub1_map;
    memory_region_init(&s->cpu_view, OBJECT(s), cpu_view, UINT64_MAX);
    memory_region_init(&s->dma_view, OBJECT(s), dma_view, UINT64_MAX);
    sn2_node_add_cpus(s);
    object_property_set_link(OBJECT(&s->shub), "dma-memory",
                             OBJECT(&s->dma_view), &error_abort);
    qdev_prop_set_uint64(DEVICE(&s->shub), "scratch2-reset",
                         sgi_l1_sn2_identity_word_slab(s->rack, s->bay,
                                                       s->slab, s->partition));
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->shub), errp)) {
        return;
    }
    sn2_node_add_views(s);
    if (!sn2_node_add_uart(s, errp) || !sn2_node_add_flash(s, errp)) {
        return;
    }
    if (s->ram) {
        s->nasid_notifier.notify = sn2_node_nasid_changed;
        sgi_shub_add_nasid_notifier(&s->shub, &s->nasid_notifier);
        sn2_node_place_ram(s);
    }
    /* The CPU's architectural reset path enters the shipped PAL. */
    for (unsigned i = 0; i < s->nr_cpus; i++) {
        if (!qdev_realize(DEVICE(s->cpu[i]), NULL, errp)) {
            return;
        }
    }
}

static void sn2_node_init(Object *obj)
{
    SGISN2NodeState *s = SGI_SN2_NODE(obj);

    object_initialize_child(obj, "shub", &s->shub, TYPE_SGI_SHUB);
    object_initialize_child(obj, "uart", &s->uart, TYPE_SGI_SHUB_UART);
    /* The machine wires the SHub's two NUMAlink ports through the node. */
    object_property_add_alias(obj, "ni0-cable", OBJECT(&s->shub), "ni0-cable");
    object_property_add_alias(obj, "ni1-cable", OBJECT(&s->shub), "ni1-cable");
}

static void sn2_node_finalize(Object *obj)
{
    g_free(SGI_SN2_NODE(obj)->prom_image);
}

static const Property sn2_node_properties[] = {
    DEFINE_PROP_UINT32("index", SGISN2NodeState, index, 0),
    DEFINE_PROP_STRING("shub-type", SGISN2NodeState, shub_type),
    DEFINE_PROP_UINT32("nr-cpus", SGISN2NodeState, nr_cpus, 0),
    DEFINE_PROP_STRING("cpu-type", SGISN2NodeState, cpu_type),
    DEFINE_PROP_LINK("ram", SGISN2NodeState, ram, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_LINK("fabric", SGISN2NodeState, fabric, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_UINT32("rack", SGISN2NodeState, rack, 0),
    DEFINE_PROP_UINT32("bay", SGISN2NodeState, bay, 0),
    DEFINE_PROP_UINT32("slab", SGISN2NodeState, slab, 0),
    DEFINE_PROP_UINT32("partition", SGISN2NodeState, partition, 0),
    DEFINE_PROP_LINK("l1", SGISN2NodeState, l1, TYPE_SGI_L1_SN2,
                     SGIL1SN2State *),
    DEFINE_PROP_UINT32("l1-link", SGISN2NodeState, l1_link, 0),
    DEFINE_PROP_STRING("flash-node", SGISN2NodeState, flash_node),
};

static void sn2_node_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = sn2_node_realize;
    dc->user_creatable = false;
    device_class_set_props(dc, sn2_node_properties);
}

static const TypeInfo sn2_node_type = {
    .name = TYPE_SGI_SN2_NODE,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(SGISN2NodeState),
    .instance_init = sn2_node_init,
    .instance_finalize = sn2_node_finalize,
    .class_init = sn2_node_class_init,
};

static void sn2_node_register_types(void)
{
    type_register_static(&sn2_node_type);
}

type_init(sn2_node_register_types)
