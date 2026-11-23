/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Cobalt, the Visual Workstation system chip.
 *
 * Every register is rated in docs/system/i386/sgi/cobalt.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/i386/apic-msidef.h"
#include "migration/vmstate.h"
#include "sgi-cobalt.h"

#define COBALT_APIC_BASE 0xfee00000
#define COBALT_BLOCK_SIZE 0x1000

/* Entry n is the words at 0x10 * n and 0x10 * n + 4. */
#define IC_ID 0xffc
#define IC_VECTOR 0xff
#define IC_MODE 0x700
#define IC_LOGICAL BIT(11)
#define IC_LEVEL BIT(15)
#define IC_MASK BIT(16)
#define IC_KEPT (IC_VECTOR | IC_MODE | IC_LOGICAL | IC_LEVEL | IC_MASK)
#define IC_DEST_SHIFT 24
#define ID_ENABLE BIT(8)
#define ID_FIELD 0x0f000000

#define PB_REVISION 0x08
#define PB_CONTROL 0x10
#define PB_RESET 0x18
#define PB_STATUS 0x20
#define PB_RELOAD 0x30
#define PB_COUNT 0x38
#define PB_CACHEOP 0x40
#define PB_CACHEOP_ADDR 0x48
#define PB_CACHEOP_BUSY 0x50
#define CACHEOP_START BIT(16)
#define COBALT_REVISION 0xa4
#define CTL_RUN BIT(2)
#define CTL_TIMER_MASK BIT(3)
#define STATUS_TIMER BIT(1)
#define TIMER_LINE 28
#define TICK_NS 10      /* the timer counts at 100 MHz */

#define MC_ECC 0x00
#define MC_PERIOD 0x08
#define MC_COUNTER 0x10
#define MC_ERROR 0x18
#define MC_ADDRESS 0x28
#define MC_SYNDROME 0x30
#define MC_SPEED 0x48   /* fixed on every revision, bit 16 reads 1 */
#define MC_SPEED_VALUE BIT(16)
#define MC_BANK 0x50    /* revisions other than 0xa0 and 0xa8 */
#define MC_BANKS 16
#define MC_BANK_SPAN (128 * MiB)
#define MC_PERIOD_TICKS 0x00100000
#define MC_BANK_POPULATED 3

struct SGICobaltState {
    SysBusDevice parent_obj;

    MemoryRegion ic_mr;
    MemoryRegion cpu_mr;
    MemoryRegion mc_mr;
    MemoryRegion *apic_mr;
    AddressSpace apic_as;

    uint32_t lo[SGI_COBALT_LINES];
    uint32_t hi[SGI_COBALT_LINES];
    uint32_t id;
    uint32_t level;     /* the wires, by entry */
    uint32_t active;    /* entries already delivered while still on */

    QEMUTimer *timer;
    uint32_t control;
    uint32_t reset_reg;
    uint32_t cacheop;
    uint32_t cacheop_addr;
    uint32_t reload;
    uint32_t held;      /* the count while the timer is stopped */
    uint32_t period;    /* the reload value of the count in progress */
    int64_t load_ns;    /* when that count started */
    bool pending;       /* the status bit, until software writes 0 */
    bool timer_line;    /* the interrupt, until the controller delivers it */

    uint64_t ram_size;
    uint32_t mc_ecc;
    uint32_t mc_error;
    uint32_t bank[MC_BANKS];
    int64_t mc_epoch_ns;    /* the counter's last reload */
};

static void cobalt_unimp(const char *what, hwaddr addr, unsigned size,
                         bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-cobalt: %s %s of %u bytes at 0x%"
                  HWADDR_PRIx " is not modelled\n", what,
                  write ? "write" : "read", size, addr);
}

/* The timer drives entry 28 while its interrupt is pending and unmasked. */
static uint32_t cobalt_lines(SGICobaltState *s)
{
    bool timer = s->timer_line && !(s->control & CTL_TIMER_MASK);

    return s->level | (timer ? BIT(TIMER_LINE) : 0);
}

/* One fixed, level-triggered message to the local APIC the entry names. */
static void cobalt_deliver(SGICobaltState *s, unsigned n)
{
    uint32_t dest = s->hi[n] >> IC_DEST_SHIFT;
    uint32_t lo = s->lo[n];
    /* Destination 0 is the boot processor whatever the mode bit says. */
    bool logical = dest && (lo & IC_LOGICAL);
    uint64_t addr = COBALT_APIC_BASE |
                    (uint64_t)dest << MSI_ADDR_DEST_ID_SHIFT |
                    (uint64_t)logical << MSI_ADDR_DEST_MODE_SHIFT;
    uint32_t data = (lo & IC_VECTOR) | BIT(MSI_DATA_TRIGGER_SHIFT);

    address_space_stl_le(&s->apic_as, addr, data, MEMTXATTRS_UNSPECIFIED,
                         NULL);
    if (n == TIMER_LINE) {
        s->timer_line = false;
    }
}

static bool cobalt_entry_on(SGICobaltState *s, unsigned n)
{
    return extract32(cobalt_lines(s), n, 1) && (s->id & ID_ENABLE) &&
           !(s->lo[n] & IC_MASK);
}

/* Delivery follows the line level and the mask: one message per rise. */
static void cobalt_ic_update(SGICobaltState *s)
{
    for (unsigned n = 0; n < SGI_COBALT_LINES; n++) {
        bool on = cobalt_entry_on(s, n);

        if (on == extract32(s->active, n, 1)) {
            continue;
        }
        if (on) {
            cobalt_deliver(s, n);
            on = cobalt_entry_on(s, n);
        }
        s->active = deposit32(s->active, n, 1, on);
    }
}

static void cobalt_set_line(void *opaque, int n, int level)
{
    SGICobaltState *s = opaque;

    s->level = deposit32(s->level, n, 1, level != 0);
    cobalt_ic_update(s);
}

static uint64_t cobalt_ic_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltState *s = opaque;
    unsigned n = addr >> 4;

    if (size == 4 && addr == IC_ID) {
        return s->id;
    }
    if (size == 4 && n < SGI_COBALT_LINES && !(addr & 0xb)) {
        return addr & 4 ? s->hi[n] : s->lo[n];
    }
    /* The firmware tests a byte of an entry's high word. */
    if (size == 1 && n < SGI_COBALT_LINES && (addr & 0xc) == 4) {
        return extract32(s->hi[n], (addr & 3) * 8, 8);
    }
    cobalt_unimp("interrupt controller", addr, size, false);
    return 0;
}

static void cobalt_ic_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    SGICobaltState *s = opaque;
    unsigned n = addr >> 4;

    if (size == 4 && addr == IC_ID) {
        s->id = val & (ID_ENABLE | ID_FIELD);
    } else if (size == 4 && n < SGI_COBALT_LINES && !(addr & 0xb)) {
        if (addr & 4) {
            s->hi[n] = val;
        } else {
            s->lo[n] = val & IC_KEPT;
        }
    } else {
        cobalt_unimp("interrupt controller", addr, size, true);
        return;
    }
    cobalt_ic_update(s);
}

static const MemoryRegionOps cobalt_ic_ops = {
    .read = cobalt_ic_read,
    .write = cobalt_ic_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void cobalt_timer_arm(SGICobaltState *s)
{
    if (s->period) {
        timer_mod(s->timer, s->load_ns + (int64_t)s->period * TICK_NS);
    }
}

static uint32_t cobalt_timer_count(SGICobaltState *s)
{
    int64_t ticks;

    if (!(s->control & CTL_RUN)) {
        return s->held;
    }
    if (!s->period) {
        return 0;
    }
    ticks = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->load_ns) / TICK_NS;
    return s->period - ticks % s->period;
}

/* The count reloads on reaching zero and sets the pending bit. */
static void cobalt_timer_expire(void *opaque)
{
    SGICobaltState *s = opaque;
    int64_t span = (int64_t)s->period * TICK_NS;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    /* Whole periods missed while the clock jumped are one pending bit. */
    s->load_ns += (now - s->load_ns) / span * span;
    s->period = s->reload;
    s->pending = true;
    s->timer_line = true;
    cobalt_timer_arm(s);
    cobalt_ic_update(s);
}

static void cobalt_timer_start(SGICobaltState *s)
{
    s->period = s->reload;
    s->load_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    timer_del(s->timer);
    cobalt_timer_arm(s);
}

static void cobalt_set_control(SGICobaltState *s, uint32_t val)
{
    bool was = s->control & CTL_RUN;
    bool run = val & CTL_RUN;

    if (was && !run) {
        s->held = cobalt_timer_count(s);
        timer_del(s->timer);
    }
    s->control = val;
    if (!was && run) {
        cobalt_timer_start(s);
    }
}

static uint64_t cobalt_cpu_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltState *s = opaque;

    /* The PROM reads the revision a byte at a time. */
    if (addr >= PB_REVISION && addr + size <= PB_REVISION + 4) {
        return extract32(COBALT_REVISION, (addr - PB_REVISION) * 8,
                         size * 8);
    }
    if (size == 4) {
        switch (addr) {
        case PB_CONTROL:
            return s->control;
        case PB_RESET:
            return s->reset_reg;
        case PB_STATUS:
            return s->pending ? STATUS_TIMER : 0;
        case PB_RELOAD:
            return s->reload;
        case PB_COUNT:
            return cobalt_timer_count(s);
        case PB_CACHEOP:
            return s->cacheop;
        case PB_CACHEOP_ADDR:
            return s->cacheop_addr;
        case PB_CACHEOP_BUSY:
            return 0;
        }
    }
    cobalt_unimp("processor block", addr, size, false);
    return 0;
}

static void cobalt_cpu_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    SGICobaltState *s = opaque;

    if (size == 4) {
        switch (addr) {
        case PB_REVISION:
        case PB_COUNT:
        case PB_CACHEOP_BUSY:
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-cobalt: write to the "
                          "read-only processor block register 0x%"
                          HWADDR_PRIx "\n", addr);
            return;
        case PB_CONTROL:
            cobalt_set_control(s, val);
            break;
        case PB_CACHEOP:
            /* An operation does nothing and is over at once. */
            s->cacheop = val & ~CACHEOP_START;
            return;
        case PB_CACHEOP_ADDR:
            s->cacheop_addr = val;
            return;
        case PB_RESET:
            /* A write of 1 resets the real machine; the model only keeps it. */
            s->reset_reg = val;
            return;
        case PB_STATUS:
            /* Only a 0 written to the timer bit has an effect. */
            if (!(val & STATUS_TIMER)) {
                s->pending = false;
                s->timer_line = false;
            }
            break;
        case PB_RELOAD:
            /* The calibration writes a running timer and expects it to take. */
            s->reload = val;
            if (s->control & CTL_RUN) {
                cobalt_timer_start(s);
            }
            return;
        default:
            cobalt_unimp("processor block", addr, size, true);
            return;
        }
        cobalt_ic_update(s);
        return;
    }
    cobalt_unimp("processor block", addr, size, true);
}

static const MemoryRegionOps cobalt_cpu_ops = {
    .read = cobalt_cpu_read,
    .write = cobalt_cpu_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* The counter pair is only a delay for the firmware's memory self-test. */
static uint32_t cobalt_mc_counter(SGICobaltState *s)
{
    int64_t ticks = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->mc_epoch_ns) /
                    TICK_NS;

    return MC_PERIOD_TICKS - ticks % MC_PERIOD_TICKS;
}

static bool cobalt_mc_bank(hwaddr addr, unsigned *i)
{
    if (addr < MC_BANK || addr >= MC_BANK + MC_BANKS * 8 || (addr & 7)) {
        return false;
    }
    *i = (addr - MC_BANK) / 8;
    return true;
}

static uint64_t cobalt_mc_read(void *opaque, hwaddr addr, unsigned size)
{
    SGICobaltState *s = opaque;
    unsigned i;

    if (size == 4) {
        switch (addr) {
        case MC_ECC:
            return s->mc_ecc;
        case MC_PERIOD:
            return MC_PERIOD_TICKS;
        case MC_COUNTER:
            return cobalt_mc_counter(s);
        case MC_ERROR:
            return s->mc_error;
        case MC_SPEED:
            return MC_SPEED_VALUE;
        case MC_ADDRESS:
        case MC_SYNDROME:
            /* The model never reports a memory error. */
            return 0;
        }
        if (cobalt_mc_bank(addr, &i)) {
            return s->bank[i];
        }
    }
    cobalt_unimp("memory controller", addr, size, false);
    return 0;
}

static void cobalt_mc_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    SGICobaltState *s = opaque;
    unsigned i;

    if (size == 4) {
        switch (addr) {
        case MC_ECC:
            s->mc_ecc = val;
            return;
        case MC_ERROR:
            s->mc_error = val;
            return;
        case MC_PERIOD:
        case MC_COUNTER:
        case MC_SPEED:
        case MC_ADDRESS:
        case MC_SYNDROME:
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-cobalt: write to the "
                          "read-only memory controller register 0x%"
                          HWADDR_PRIx "\n", addr);
            return;
        }
        if (cobalt_mc_bank(addr, &i)) {
            s->bank[i] = val;
            return;
        }
    }
    cobalt_unimp("memory controller", addr, size, true);
}

static const MemoryRegionOps cobalt_mc_ops = {
    .read = cobalt_mc_read,
    .write = cobalt_mc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void cobalt_reset_hold(Object *obj, ResetType type)
{
    SGICobaltState *s = SGI_COBALT(obj);

    for (unsigned n = 0; n < SGI_COBALT_LINES; n++) {
        s->lo[n] = IC_MASK;
        s->hi[n] = 0;
    }
    s->id = 0;
    s->active = 0;
    timer_del(s->timer);
    s->control = 0;
    s->reset_reg = 0;
    s->cacheop = 0;
    s->cacheop_addr = 0;
    s->reload = 0;
    s->held = 0;
    s->period = 0;
    s->load_ns = 0;
    s->pending = false;
    s->timer_line = false;
    s->mc_ecc = 0;
    s->mc_error = 0;
    for (unsigned i = 0; i < MC_BANKS; i++) {
        s->bank[i] = (uint64_t)i * MC_BANK_SPAN < s->ram_size ?
                     MC_BANK_POPULATED : 0;
    }
    s->mc_epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void cobalt_init(Object *obj)
{
    SGICobaltState *s = SGI_COBALT(obj);

    memory_region_init_io(&s->ic_mr, obj, &cobalt_ic_ops, s,
                          "sgi-cobalt.ic", COBALT_BLOCK_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->ic_mr);
    memory_region_init_io(&s->cpu_mr, obj, &cobalt_cpu_ops, s,
                          "sgi-cobalt.cpu", COBALT_BLOCK_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->cpu_mr);
    memory_region_init_io(&s->mc_mr, obj, &cobalt_mc_ops, s,
                          "sgi-cobalt.mc", COBALT_BLOCK_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mc_mr);
    qdev_init_gpio_in(DEVICE(obj), cobalt_set_line, SGI_COBALT_LINES);
}

static void cobalt_realize(DeviceState *dev, Error **errp)
{
    SGICobaltState *s = SGI_COBALT(dev);

    if (!s->ram_size || s->ram_size % MC_BANK_SPAN ||
        s->ram_size > MC_BANKS * MC_BANK_SPAN) {
        error_setg(errp, "sgi-cobalt: ram-size must be a multiple of "
                   "128 MiB from 128 MiB to 2 GiB");
        return;
    }
    if (!s->apic_mr) {
        error_setg(errp, "sgi-cobalt: the apic-memory link is not set");
        return;
    }
    address_space_init(&s->apic_as, s->apic_mr, "sgi-cobalt.apic");
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cobalt_timer_expire, s);
}

static void cobalt_finalize(Object *obj)
{
    SGICobaltState *s = SGI_COBALT(obj);

    timer_free(s->timer);
    if (s->apic_as.root) {
        address_space_destroy(&s->apic_as);
    }
}

static const Property cobalt_properties[] = {
    DEFINE_PROP_UINT64("ram-size", SGICobaltState, ram_size, 0),
    DEFINE_PROP_LINK("apic-memory", SGICobaltState, apic_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
};

static const VMStateDescription cobalt_vmstate = {
    .name = "sgi-cobalt",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(lo, SGICobaltState, SGI_COBALT_LINES),
        VMSTATE_UINT32_ARRAY(hi, SGICobaltState, SGI_COBALT_LINES),
        VMSTATE_UINT32(id, SGICobaltState),
        VMSTATE_UINT32(level, SGICobaltState),
        VMSTATE_UINT32(active, SGICobaltState),
        VMSTATE_TIMER_PTR(timer, SGICobaltState),
        VMSTATE_UINT32(control, SGICobaltState),
        VMSTATE_UINT32(reset_reg, SGICobaltState),
        VMSTATE_UINT32(cacheop, SGICobaltState),
        VMSTATE_UINT32(cacheop_addr, SGICobaltState),
        VMSTATE_UINT32(reload, SGICobaltState),
        VMSTATE_UINT32(held, SGICobaltState),
        VMSTATE_UINT32(period, SGICobaltState),
        VMSTATE_INT64(load_ns, SGICobaltState),
        VMSTATE_BOOL(pending, SGICobaltState),
        VMSTATE_BOOL(timer_line, SGICobaltState),
        VMSTATE_UINT32(mc_ecc, SGICobaltState),
        VMSTATE_UINT32(mc_error, SGICobaltState),
        VMSTATE_UINT32_ARRAY(bank, SGICobaltState, MC_BANKS),
        VMSTATE_INT64(mc_epoch_ns, SGICobaltState),
        VMSTATE_END_OF_LIST()
    }
};

static void cobalt_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Cobalt system chip";
    dc->realize = cobalt_realize;
    dc->vmsd = &cobalt_vmstate;
    device_class_set_props(dc, cobalt_properties);
    rc->phases.hold = cobalt_reset_hold;
}

static const TypeInfo cobalt_type = {
    .name = TYPE_SGI_COBALT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGICobaltState),
    .instance_init = cobalt_init,
    .instance_finalize = cobalt_finalize,
    .class_init = cobalt_class_init,
};

static void cobalt_register_types(void)
{
    type_register_static(&cobalt_type);
}

type_init(cobalt_register_types)
