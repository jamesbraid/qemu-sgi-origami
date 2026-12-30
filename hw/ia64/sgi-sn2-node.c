/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * An SN2 node: one SHub of either generation, its processors, memory and
 * boot flash, and the address views its processors and its SHub's DMA see.
 * What a board or brick adds (PIC riser, L1, claims) is the machine's.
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
#include "system/ramblock.h"
#include "system/reset.h"

/* The node's 16550 is device 4 on the SHub junk bus (offset 0x7fed40000). */
#define SN2_NODE_UART_JUNK_BUS_DEVICE 4
#define SN2_NODE_MAX_CPUS 2
/* The SHub 2 decode, for address mode V: shift 40 - V, 10 + V NASID bits. */
#define SN2_SHUB2_MAX_ADDRESS_MODE 4

/* The constants of one SHub generation's address decode. */
typedef struct SGISN2AddressMap {
    unsigned nasid_shift;
    unsigned nasid_bits;
    hwaddr local_mmr;
    hwaddr global_mmr;
    hwaddr cacheable;
    /* Address space 2 (AMO) of own memory; 0 when the generation has none. */
    hwaddr amo;
    hwaddr local_memory;
} SGISN2AddressMap;

static const SGISN2AddressMap sn2_shub1_map = {
    .nasid_shift = SGI_SHUB_NASID_SHIFT,
    /* The NASID is bits 48:38. */
    .nasid_bits = 11,
    .local_mmr = SGI_SHUB_LOCAL_MMR_BASE,
    .global_mmr = SGI_SHUB_GLOBAL_MMR_BASE,
    .cacheable = SGI_SHUB_CACHEABLE_BASE,
    .local_memory = SGI_SHUB_LOCAL_MEMORY_BASE,
};

/* What differs between the generations besides the address map. */
typedef struct SGISN2Generation {
    const char *shub_type;
    /* Processor i: slice i * slice_step, sapic-id i << sapic_shift. */
    unsigned slice_step;
    unsigned sapic_shift;
    hwaddr flash_base;
    uint64_t flash_size;
} SGISN2Generation;

static const SGISN2Generation sn2_generations[] = {
    { TYPE_SGI_SHUB, 2, 8, 0xffa00000ULL, 6 * MiB },
    { TYPE_SGI_SHUB2, 1, 7, 0xff400000ULL, 12 * MiB },
};

struct SGISN2NodeState {
    DeviceState parent_obj;

    uint32_t index;
    char *shub_type;
    uint32_t nr_cpus;
    char *cpu_type;
    MemoryRegion *ram;
    bool reset_seen;
    MemoryRegion *fabric;
    uint32_t rack;
    uint32_t bay;
    uint32_t slot;
    uint32_t slab;
    uint32_t partition;
    SGIL1SN2State *l1;
    char *flash_node;
    /* SHub 2 only: the address mode V, which sets the NASID shift. */
    uint8_t address_mode;
    SGINetCableState *ni_cable[2];

    /* Realize drops the generation the node does not build. */
    SGIShubState shub;
    SGIShub2State shub2;
    SGIShubUartState uart;
    CPUState *cpu[SN2_NODE_MAX_CPUS];
    void *prom_image;
    size_t prom_image_len;
    const SGISN2AddressMap *map;
    SGISN2AddressMap shub2_map;

    /* The processors' root and the SHub's DMA root, each over the fabric. */
    MemoryRegion cpu_view;
    MemoryRegion dma_view;
    MemoryRegion cpu_fabric;
    MemoryRegion dma_fabric;
    MemoryRegion cpu_ram_cacheable;
    MemoryRegion cpu_ram_amo;
    MemoryRegion cpu_ram_local;
    MemoryRegion cpu_ram_compat;
    MemoryRegion dma_ram_cacheable;
    MemoryRegion hole;
    MemoryRegion remote_nasid0;
    MemoryRegion flash_reset;
    Notifier nasid_notifier;
};

static const SGISN2Generation *sn2_node_generation(const SGISN2NodeState *s)
{
    for (unsigned i = 0; i < ARRAY_SIZE(sn2_generations); i++) {
        if (!s->shub_type ? i == 0 :
            !strcmp(s->shub_type, sn2_generations[i].shub_type)) {
            return &sn2_generations[i];
        }
    }
    return NULL;
}

static bool sn2_node_is_shub2(const SGISN2NodeState *s)
{
    return s->shub_type && !strcmp(s->shub_type, TYPE_SGI_SHUB2);
}

static SysBusDevice *sn2_node_hub(SGISN2NodeState *s)
{
    return SYS_BUS_DEVICE(sn2_node_is_shub2(s) ? (void *)&s->shub2 :
                                                 (void *)&s->shub);
}

SGIShubState *sgi_sn2_node_shub(SGISN2NodeState *node)
{
    return sn2_node_is_shub2(node) ? NULL : &node->shub;
}

Object *sgi_sn2_node_net_port(SGISN2NodeState *node)
{
    return OBJECT(sn2_node_hub(node));
}

unsigned sgi_sn2_node_nasid(SGISN2NodeState *node)
{
    return sn2_node_is_shub2(node) ? sgi_shub2_nasid(&node->shub2) :
                                     sgi_shub_nasid(&node->shub);
}

void sgi_sn2_node_add_nasid_notifier(SGISN2NodeState *node,
                                     Notifier *notifier)
{
    if (sn2_node_is_shub2(node)) {
        sgi_shub2_add_nasid_notifier(&node->shub2, notifier);
    } else {
        sgi_shub_add_nasid_notifier(&node->shub, notifier);
    }
}

SGINetCableState *sgi_sn2_node_ni_cable(SGISN2NodeState *node, unsigned port)
{
    g_assert(port < ARRAY_SIZE(node->ni_cable));
    return node->ni_cable[port];
}

bool sgi_sn2_node_nasid_in_range(SGISN2NodeState *node)
{
    return sgi_sn2_node_nasid(node) < (1U << node->map->nasid_bits);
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

/*
 * Own memory in both views follows the SHub's NASID, as the claim does. Only
 * the processors' alias is off while the NASID has more bits than V gives it.
 */
static void sn2_node_place_ram(SGISN2NodeState *s)
{
    hwaddr addr = sgi_sn2_node_memory_address(s, sgi_sn2_node_nasid(s));
    bool valid = sgi_sn2_node_nasid_in_range(s);

    memory_region_transaction_begin();
    memory_region_set_address(&s->cpu_ram_cacheable, addr);
    memory_region_set_address(&s->dma_ram_cacheable, addr);
    memory_region_set_enabled(&s->cpu_ram_cacheable, valid);
    if (s->map->amo) {
        memory_region_set_address(&s->cpu_ram_amo,
                                  addr - s->map->cacheable + s->map->amo);
        memory_region_set_enabled(&s->cpu_ram_amo, valid);
    }
    memory_region_transaction_commit();
}

static void sn2_node_nasid_changed(Notifier *n, void *data)
{
    sn2_node_place_ram(container_of(n, SGISN2NodeState, nasid_notifier));
}

static bool sn2_node_check(SGISN2NodeState *s, Error **errp)
{
    if (!sn2_node_generation(s)) {
        error_setg(errp, "sgi-sn2-node: shub-type %s is not supported",
                   s->shub_type);
        return false;
    }
    if (!sn2_node_is_shub2(s)) {
        if (s->address_mode) {
            error_setg(errp, "sgi-sn2-node: address-mode is for sgi-shub2");
            return false;
        }
    } else if (s->address_mode > SN2_SHUB2_MAX_ADDRESS_MODE) {
        error_setg(errp, "sgi-sn2-node: address-mode %u is above %d",
                   s->address_mode, SN2_SHUB2_MAX_ADDRESS_MODE);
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
    /* The L1 answers link N as slab N. */
    if (s->l1 && !sgi_l1_sn2_link_at(s->l1, s->slab)) {
        error_setg(errp, "sgi-sn2-node: the L1 has no link for slab %u",
                   s->slab);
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
                               sn2_node_generation(s)->flash_size,
                               array + SGI_SHUB_PROM_FLASH_IMAGE);
    memory_region_set_readonly(&s->flash_reset, true);
    memory_region_add_subregion_overlap(&s->cpu_view,
                                        sn2_node_generation(s)->flash_base,
                                        &s->flash_reset, 1);
    return true;
}

/* The reset window is the top of the SHub 2's flash: image, erased past it. */
static bool sn2_node_add_reset_rom(SGISN2NodeState *s, Error **errp)
{
    const SGISN2Generation *gen = sn2_node_generation(s);
    g_autofree char *name = g_strdup_printf("sgi-sn2-node%u.flash.reset",
                                            s->index);
    MemoryRegion *flash = sgi_shub2_flash(&s->shub2);
    uint8_t *array = memory_region_get_ram_ptr(flash);

    QEMU_BUILD_BUG_ON(SGI_SHUB2_FLASH_IMAGE + 12 * MiB != SGI_SHUB2_FLASH_SIZE);
    if (s->prom_image_len > gen->flash_size) {
        error_setg(errp, "sgi-sn2-node: the firmware image does not fit the "
                   "%" PRIu64 " MiB reset window", gen->flash_size / MiB);
        return false;
    }
    if (s->prom_image_len) {
        memcpy(array + SGI_SHUB2_FLASH_IMAGE, s->prom_image,
               s->prom_image_len);
    }
    memory_region_init_alias(&s->flash_reset, OBJECT(s), name, flash,
                             SGI_SHUB2_FLASH_IMAGE, gen->flash_size);
    memory_region_add_subregion_overlap(&s->cpu_view, gen->flash_base,
                                        &s->flash_reset, 1);
    return true;
}

static void sn2_node_add_cpus(SGISN2NodeState *s)
{
    const SGISN2Generation *gen = sn2_node_generation(s);
    Object *hub = OBJECT(sn2_node_hub(s));

    for (unsigned i = 0; i < s->nr_cpus; i++) {
        Object *obj = object_new(s->cpu_type);
        g_autofree char *name = g_strdup_printf("cpu%u", i);
        g_autofree char *link = g_strdup_printf("slice%u-cpu",
                                                i * gen->slice_step);

        /* The generic PAL_A's DSA key block, read by br.ia's image check. */
        object_property_set_uint(obj, "pal-auth-key-addr", 0xffffa1d0,
                                 &error_abort);
        /* The slice is in id bits 8:7: SHub 1's second bus is 0x0100. */
        object_property_set_uint(obj, "sapic-id", i << gen->sapic_shift,
                                 &error_abort);
        object_property_set_link(obj, "memory", OBJECT(&s->cpu_view),
                                 &error_abort);
        object_property_add_child(OBJECT(s), name, obj);
        s->cpu[i] = CPU(obj);
        object_property_set_link(hub, link, obj, &error_abort);
        object_unref(obj);
    }
    if (!sn2_node_is_shub2(s)) {
        qdev_prop_set_bit(DEVICE(hub), "no-cpus", !s->nr_cpus);
    }
}

static bool sn2_node_add_uart(SGISN2NodeState *s, Error **errp)
{
    DeviceState *uart = DEVICE(&s->uart);

    qdev_prop_set_uint32(uart, "baudbase", 115200);
    if (s->l1) {
        qdev_prop_set_chr(uart, "chardev",
                          sgi_l1_sn2_link_at(s->l1, s->slab));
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
    SysBusDevice *hub = sn2_node_hub(s);
    uint64_t size = s->ram ? memory_region_size(s->ram) : 0;

    memory_region_add_subregion_overlap(view, s->map->local_mmr,
        sysbus_mmio_get_region(hub, 0), 1);
    /* The device moves this window when the firmware sets its NASID. */
    memory_region_add_subregion_overlap(view, s->map->global_mmr,
        sysbus_mmio_get_region(hub, 1), 1);
    /* Over the cables what nothing nearer answers, at address = offset. */
    memory_region_add_subregion_overlap(view, 0,
        sysbus_mmio_get_region(hub, 2), -2);
    memory_region_init_io(&s->hole, OBJECT(s), &sn2_node_hole_ops, s,
                          "sgi-sn2-node.compat-hole", 7ULL << 32);
    memory_region_add_subregion_overlap(view, 1ULL << 32, &s->hole, -1);
    if (sn2_node_is_shub2(s)) {
        /* NASID 0's global window lies in the hole: another node may own it. */
        memory_region_init_alias(&s->remote_nasid0, OBJECT(s),
                                 "sgi-sn2-node.remote-nasid0",
                                 sysbus_mmio_get_region(hub, 2),
                                 s->map->global_mmr, SGI_SHUB2_MMR_SIZE);
        memory_region_add_subregion_overlap(view, s->map->global_mmr,
                                            &s->remote_nasid0, 0);
    }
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
    if (s->map->local_memory) {
        /* AS 0, space id 4: local memory whatever the NASID; SAL copies it. */
        memory_region_init_alias(&s->cpu_ram_local, OBJECT(s),
                                 "sgi-sn2-node.ram.local", s->ram, 0, size);
        memory_region_add_subregion_overlap(view, s->map->local_memory,
                                            &s->cpu_ram_local, 1);
    }
    memory_region_init_alias(&s->cpu_ram_cacheable, OBJECT(s),
                             "sgi-sn2-node.ram.cacheable", s->ram, 0, size);
    memory_region_add_subregion_overlap(view, s->map->cacheable,
                                        &s->cpu_ram_cacheable, 1);
    if (s->map->amo) {
        /* The PROM zeroes the first lines of RAM here; no AMO operations. */
        memory_region_init_alias(&s->cpu_ram_amo, OBJECT(s),
                                 "sgi-sn2-node.ram.amo", s->ram, 0, size);
        memory_region_add_subregion_overlap(view, s->map->amo,
                                            &s->cpu_ram_amo, 1);
    }
    memory_region_init_alias(&s->dma_ram_cacheable, OBJECT(s),
                             "sgi-sn2-node.dma.ram.cacheable", s->ram, 0,
                             size);
    memory_region_add_subregion_overlap(&s->dma_view, s->map->cacheable,
                                        &s->dma_ram_cacheable, 1);
}

static void sn2_node_link_cables(SGISN2NodeState *s)
{
    for (unsigned i = 0; i < ARRAY_SIZE(s->ni_cable); i++) {
        g_autofree char *link = g_strdup_printf("ni%u-cable", i);

        if (s->ni_cable[i]) {
            object_property_set_link(OBJECT(sn2_node_hub(s)), link,
                                     OBJECT(s->ni_cable[i]), &error_abort);
        }
    }
}

/* The SHub 1 gets its inputs and realizes; its UART and flash follow. */
static bool sn2_node_realize_shub1(SGISN2NodeState *s, Error **errp)
{
    s->map = &sn2_shub1_map;
    object_property_set_link(OBJECT(&s->shub), "dma-memory",
                             OBJECT(&s->dma_view), &error_abort);
    sn2_node_link_cables(s);
    qdev_prop_set_uint64(DEVICE(&s->shub), "scratch2-reset",
                         sgi_l1_sn2_identity_word_slab(s->rack, s->bay,
                                                       s->slab, s->partition));
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->shub), errp)) {
        return false;
    }
    sn2_node_add_views(s);
    return sn2_node_add_uart(s, errp) && sn2_node_add_flash(s, errp);
}

/* The SHub 2's decode is the node's: derived from the address mode V. */
static bool sn2_node_realize_shub2(SGISN2NodeState *s, Error **errp)
{
    unsigned v = s->address_mode;
    DeviceState *hub = DEVICE(&s->shub2);
    BlockBackend *blk;
    bool owned;

    s->shub2_map = (SGISN2AddressMap) {
        .nasid_shift = 40 - v,
        .nasid_bits = 10 + v,
        .local_mmr = SGI_SHUB2_LOCAL_MMR_BASE,
        .global_mmr = SGI_SHUB2_GLOBAL_MMR_BASE,
        .cacheable = 3ULL << (38 - v),
        .amo = 2ULL << (38 - v),
    };
    s->map = &s->shub2_map;
    qdev_prop_set_uint8(hub, "address-mode", v);
    sn2_node_link_cables(s);
    qdev_prop_set_uint64(hub, "rack-slot",
                         sgi_l1_sn2_identity_word_blade(s->rack, s->bay,
                                                        s->slot, s->slab,
                                                        s->partition));
    object_property_set_link(OBJECT(hub), "dma-memory", OBJECT(&s->dma_view),
                             &error_abort);
    if (s->l1) {
        qdev_prop_set_chr(hub, "chardev", sgi_l1_sn2_link_at(s->l1, s->slab));
    }
    /* A bound node, else node 0's -drive if=pflash, is the LBI flash. */
    if (s->flash_node) {
        if (!object_property_set_str(OBJECT(hub), "flash", s->flash_node,
                                     errp)) {
            return false;
        }
    } else {
        blk = sn2_node_flash_blk(s, &owned, errp);
        if (blk && !qdev_prop_set_drive_err(hub, "flash", blk, errp)) {
            return false;
        }
    }
    if (!sysbus_realize(SYS_BUS_DEVICE(hub), errp)) {
        return false;
    }
    sn2_node_add_views(s);
    return sn2_node_add_reset_rom(s, errp);
}

static void sn2_node_realize(DeviceState *dev, Error **errp)
{
    SGISN2NodeState *s = SGI_SN2_NODE(dev);
    g_autofree char *cpu_view = g_strdup_printf("sgi-sn2-node%u.cpu", s->index);
    g_autofree char *dma_view = g_strdup_printf("sgi-sn2-node%u.dma", s->index);

    if (!sn2_node_check(s, errp)) {
        return;
    }
    /* The machine checks every device is realized: drop the ones not built. */
    if (sn2_node_is_shub2(s)) {
        object_unparent(OBJECT(&s->shub));
        object_unparent(OBJECT(&s->uart));
    } else {
        object_unparent(OBJECT(&s->shub2));
    }
    memory_region_init(&s->cpu_view, OBJECT(s), cpu_view, UINT64_MAX);
    memory_region_init(&s->dma_view, OBJECT(s), dma_view, UINT64_MAX);
    sn2_node_add_cpus(s);
    if (!(sn2_node_is_shub2(s) ? sn2_node_realize_shub2(s, errp) :
                                 sn2_node_realize_shub1(s, errp))) {
        return;
    }
    if (s->ram) {
        s->nasid_notifier.notify = sn2_node_nasid_changed;
        sgi_sn2_node_add_nasid_notifier(s, &s->nasid_notifier);
        sn2_node_place_ram(s);
        qemu_register_resettable(OBJECT(s));
    }
    /* The CPU's architectural reset path enters the shipped PAL. */
    for (unsigned i = 0; i < s->nr_cpus; i++) {
        if (!qdev_realize(DEVICE(s->cpu[i]), NULL, errp)) {
            return;
        }
        /* A CPU is on no bus: register it so a machine reset restarts it. */
        qemu_register_resettable(OBJECT(s->cpu[i]));
    }
}

static void sn2_node_init(Object *obj)
{
    SGISN2NodeState *s = SGI_SN2_NODE(obj);

    object_initialize_child(obj, "shub", &s->shub, TYPE_SGI_SHUB);
    object_initialize_child(obj, "shub2", &s->shub2, TYPE_SGI_SHUB2);
    object_initialize_child(obj, "uart", &s->uart, TYPE_SGI_SHUB_UART);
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
    /* The blade slot, for SHub 2 only: SHub 1's word has no such field. */
    DEFINE_PROP_UINT32("slot", SGISN2NodeState, slot, 0),
    DEFINE_PROP_UINT32("slab", SGISN2NodeState, slab, 0),
    DEFINE_PROP_UINT32("partition", SGISN2NodeState, partition, 0),
    DEFINE_PROP_LINK("l1", SGISN2NodeState, l1, TYPE_SGI_L1_SN2,
                     SGIL1SN2State *),
    DEFINE_PROP_STRING("flash-node", SGISN2NodeState, flash_node),
    DEFINE_PROP_UINT8("address-mode", SGISN2NodeState, address_mode, 0),
    /* The machine wires the SHub's two NUMAlink ports through the node. */
    DEFINE_PROP_LINK("ni0-cable", SGISN2NodeState, ni_cable[0],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
    DEFINE_PROP_LINK("ni1-cable", SGISN2NodeState, ni_cable[1],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
};

/*
 * Only Linux zeroes pages on MADV_DONTNEED, and a file-backed block would get
 * a hole punched in its file.
 */
static bool sn2_node_discard_zeroes(RAMBlock *block)
{
#ifdef CONFIG_LINUX
    return qemu_ram_get_fd(block) < 0;
#else
    return false;
#endif
}

/* The PROM's memory init zero-fills DRAM, which the model skips: clear it. */
static void sn2_node_reset_hold(Object *obj, ResetType type)
{
    SGISN2NodeState *s = SGI_SN2_NODE(obj);
    size_t size;
    ram_addr_t offset;
    RAMBlock *block;
    void *host;
    bool first = !s->reset_seen;

    s->reset_seen = true;
    if (!s->ram) {
        return;
    }
    host = memory_region_get_ram_ptr(s->ram);
    size = memory_region_size(s->ram);
    block = qemu_ram_block_from_host(host, false, &offset);
    if (sn2_node_discard_zeroes(block) &&
        !ram_block_discard_range(block, offset, size)) {
        return;
    }
    /* Not at power-on: memset would make all of the RAM resident. */
    if (!first) {
        memset(host, 0, size);
    }
}

static void sn2_node_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    RESETTABLE_CLASS(oc)->phases.hold = sn2_node_reset_hold;
    dc->realize = sn2_node_realize;
    dc->user_creatable = false;
    RESETTABLE_CLASS(oc)->phases.hold = sn2_node_reset_hold;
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
