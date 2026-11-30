/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation boot flash: an AMD-command-set 16-bit part of 512 KiB.
 * Rated in docs/system/i386/sgi/visual-workstation.rst ("Flash").
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/block/block.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/block-backend.h"
#include "system/memory.h"
#include "sgi-visws-flash.h"
#include "trace.h"

/* The sector erase timeout window and the time the model gives an erase. */
#define WINDOW_NS   (50 * SCALE_US)
#define ERASE_NS    (512 * SCALE_US)
/* A phase that ended this long ago is a guest that waited, not a slow host. */
#define STALL_NS    (100 * SCALE_MS)
/* Status reads of each phase a polling guest is owed before it can end. */
#define WINDOW_READS 1
#define BUSY_READS   8
/* Reads before the array shows again; the generic flash's threshold. */
#define LAZY_ROMD_READS 42

enum { PHASE_NONE, PHASE_WINDOW, PHASE_BUSY };

static const struct { uint32_t base, len; } sectors[] = {
    { 0x00000, 0x10000 }, { 0x10000, 0x10000 }, { 0x20000, 0x10000 },
    { 0x30000, 0x10000 }, { 0x40000, 0x10000 }, { 0x50000, 0x10000 },
    { 0x60000, 0x10000 }, { 0x70000, 0x8000 },  { 0x78000, 0x2000 },
    { 0x7a000, 0x2000 },  { 0x7c000, 0x4000 },
};

struct SGIVisWSFlash {
    SysBusDevice parent_obj;

    MemoryRegion mem;
    BlockBackend *blk;
    uint8_t *storage;
    bool ro;

    bool rom_mode;
    uint32_t read_counter;
    uint32_t wcycle;
    uint8_t cmd;
    uint8_t status;

    uint32_t phase;
    uint32_t erasing;       /* one bit per sector */
    int64_t window_end;
    int64_t erase_end;
    uint32_t reads;         /* status reads in the current phase */
};

static int sector_of(hwaddr offset)
{
    for (int i = 0; i < ARRAY_SIZE(sectors); i++) {
        if (offset < sectors[i].base + sectors[i].len) {
            return i;
        }
    }
    g_assert_not_reached();
}

static void set_romd(SGIVisWSFlash *s, bool romd)
{
    if (s->rom_mode != romd) {
        s->rom_mode = romd;
        memory_region_rom_device_set_romd(&s->mem, romd);
    }
}

static void read_array(SGIVisWSFlash *s)
{
    s->cmd = 0;
    s->wcycle = 0;
    s->phase = PHASE_NONE;
    s->erasing = 0;
}

static void store(SGIVisWSFlash *s, uint32_t offset, uint32_t size)
{
    memory_region_flush_rom_device(&s->mem, offset, size);
    if (s->blk) {
        uint32_t begin = QEMU_ALIGN_DOWN(offset, BDRV_SECTOR_SIZE);
        uint32_t end = QEMU_ALIGN_UP(offset + size, BDRV_SECTOR_SIZE);

        if (blk_pwrite(s->blk, begin, end - begin, s->storage + begin, 0) < 0) {
            error_report("Could not update the Visual Workstation flash");
        }
    }
}

/* Phases end by the virtual clock at the next access, never by a timer. */
static void advance(SGIVisWSFlash *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->phase == PHASE_WINDOW && now >= s->window_end &&
        (s->reads >= WINDOW_READS || now - s->window_end >= STALL_NS)) {
        for (int i = 0; i < ARRAY_SIZE(sectors); i++) {
            if (s->erasing & (1u << i) && !s->ro) {
                memset(s->storage + sectors[i].base, 0xff, sectors[i].len);
                store(s, sectors[i].base, sectors[i].len);
            }
        }
        trace_sgi_visws_flash_erase(s->erasing);
        s->phase = PHASE_BUSY;
        s->status |= 0x08;
        s->erase_end = s->window_end + ctpop32(s->erasing) * ERASE_NS;
        s->reads = 0;
    }
    if (s->phase == PHASE_BUSY && now >= s->erase_end &&
        (s->reads >= BUSY_READS || now - s->erase_end >= STALL_NS)) {
        trace_sgi_visws_flash_erase_done();
        s->status ^= 0x80;
        s->status &= ~0x08;
        read_array(s);
    }
}

static uint64_t flash_data(SGIVisWSFlash *s, hwaddr offset, unsigned size)
{
    return ldn_le_p(s->storage + offset, size);
}

static uint64_t flash_read(void *opaque, hwaddr offset, unsigned size)
{
    SGIVisWSFlash *s = opaque;

    advance(s);
    if (!s->rom_mode && s->wcycle == 0 &&
        ++s->read_counter > LAZY_ROMD_READS) {
        set_romd(s, true);
    }
    switch (s->cmd) {
    case 0x90: /* autoselect: word 0 and 1 hold the ids, 2 the protection */
        switch ((offset & 0xff) >> 1) {
        case 0:
            return 0x20;
        case 1:
            return 0xd5;
        case 2:
        case 0xe:
        case 0xf:
            return 0;
        }
        break;
    case 0x30: /* sector erase: status */
        s->reads++;
        s->status ^= 0x44;
        return s->status;
    }
    return flash_data(s, offset, size);
}

static void reset_cycles(SGIVisWSFlash *s)
{
    s->cmd = 0;
    s->wcycle = 0;
}

static void flash_write(void *opaque, hwaddr offset, uint64_t value,
                        unsigned size)
{
    SGIVisWSFlash *s = opaque;
    uint32_t boff = (offset >> 1) & 0x7ff;
    uint8_t cmd = value;

    advance(s);
    if (cmd == 0xf0 && s->phase == PHASE_NONE) {
        reset_cycles(s);
        return;
    }
    if (s->wcycle == 0) {
        set_romd(s, false);
        s->read_counter = 0;
    }
    switch (s->wcycle) {
    case 0:
    case 3: /* the second unlock of an erase starts like the first */
        if (s->wcycle == 3 && s->cmd != 0x80) {
            break;
        }
        if (boff != 0x555 || cmd != 0xaa) {
            goto reset;
        }
        s->wcycle++;
        return;
    case 1:
    case 4:
        if (boff != 0x2aa || cmd != 0x55) {
            goto reset;
        }
        s->wcycle++;
        return;
    case 2:
        if (boff != 0x555 || (cmd != 0x80 && cmd != 0x90 && cmd != 0xa0)) {
            goto reset;
        }
        s->cmd = cmd;
        s->wcycle++;
        return;
    case 5:
        if (cmd != 0x30) {
            qemu_log_mask(LOG_UNIMP, "sgi-visws-flash: command 0x%02x after "
                          "an erase setup is not implemented\n", cmd);
            goto reset;
        }
        s->cmd = 0x30;
        s->wcycle = 6;
        s->phase = PHASE_WINDOW;
        s->status &= ~0x80;
        s->erasing = 0;
        QEMU_FALLTHROUGH;
    case 6:
        if (s->phase == PHASE_WINDOW) {
            if (cmd != 0x30) {
                /* Anything else in the window aborts the erase. */
                trace_sgi_visws_flash_abort(s->erasing);
                read_array(s);
                return;
            }
            s->erasing |= 1u << sector_of(offset);
            s->window_end = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + WINDOW_NS;
            s->reads = 0;
        }
        return; /* writes while the erase runs are ignored */
    }
    if (s->wcycle == 3 && s->cmd == 0xa0) {
        if (!s->ro) {
            uint64_t old = flash_data(s, offset, size);

            stn_le_p(s->storage + offset, size, old & value);
            store(s, offset, size);
        }
        reset_cycles(s);
        return;
    }
reset:
    reset_cycles(s);
}

static const MemoryRegionOps flash_ops = {
    .read = flash_read,
    .write = flash_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void flash_realize(DeviceState *dev, Error **errp)
{
    SGIVisWSFlash *s = SGI_VISWS_FLASH(dev);

    if (!memory_region_init_rom_device(&s->mem, OBJECT(s), &flash_ops, s,
                                       "visws.flash", SGI_VISWS_FLASH_SIZE,
                                       errp)) {
        return;
    }
    s->storage = memory_region_get_ram_ptr(&s->mem);
    s->rom_mode = true;
    if (s->blk) {
        s->ro = !blk_supports_write_perm(s->blk);
        if (blk_set_perm(s->blk, BLK_PERM_CONSISTENT_READ |
                         (s->ro ? 0 : BLK_PERM_WRITE), BLK_PERM_ALL,
                         errp) < 0) {
            return;
        }
        if (!blk_check_size_and_read_all(s->blk, dev, s->storage,
                                         SGI_VISWS_FLASH_SIZE, errp)) {
            return;
        }
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mem);
}

static void flash_reset_hold(Object *obj, ResetType type)
{
    SGIVisWSFlash *s = SGI_VISWS_FLASH(obj);

    read_array(s);
    s->status = 0;
    set_romd(s, true);
}

static int flash_post_load(void *opaque, int version_id)
{
    SGIVisWSFlash *s = opaque;

    memory_region_rom_device_set_romd(&s->mem, s->rom_mode);
    return 0;
}

static const VMStateDescription vmstate_flash = {
    .name = TYPE_SGI_VISWS_FLASH,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = flash_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(rom_mode, SGIVisWSFlash),
        VMSTATE_UINT32(read_counter, SGIVisWSFlash),
        VMSTATE_UINT32(wcycle, SGIVisWSFlash),
        VMSTATE_UINT8(cmd, SGIVisWSFlash),
        VMSTATE_UINT8(status, SGIVisWSFlash),
        VMSTATE_UINT32(phase, SGIVisWSFlash),
        VMSTATE_UINT32(erasing, SGIVisWSFlash),
        VMSTATE_INT64(window_end, SGIVisWSFlash),
        VMSTATE_INT64(erase_end, SGIVisWSFlash),
        VMSTATE_UINT32(reads, SGIVisWSFlash),
        VMSTATE_END_OF_LIST()
    }
};

static const Property flash_properties[] = {
    DEFINE_PROP_DRIVE("drive", SGIVisWSFlash, blk),
};

static void flash_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = flash_realize;
    rc->phases.hold = flash_reset_hold;
    dc->vmsd = &vmstate_flash;
    device_class_set_props(dc, flash_properties);
}

static const TypeInfo flash_info = {
    .name = TYPE_SGI_VISWS_FLASH,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIVisWSFlash),
    .class_init = flash_class_init,
};

static void flash_register_types(void)
{
    type_register_static(&flash_info);
}

type_init(flash_register_types)
