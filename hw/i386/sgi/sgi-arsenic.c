/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Arsenic, the Visual Workstation display back end.
 *
 * A register stub, rated in docs/system/i386/sgi/arsenic.rst: the registers
 * the PROM and the Windows drivers poll or test are modelled, every other
 * register in the 0x81000-byte block is plain storage, and nothing is
 * scanned out.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "migration/vmstate.h"
#include "sgi-arsenic.h"

#define BLOCK_SIZE 0x81000
#define R_CONTROL 0x000
#define R_IDENT 0x014
#define R_SELFTEST 0x01c
#define R_I2C_CRT 0x008
#define R_I2C_PANEL 0x010
#define R_SCAN 0x10000
#define R_TOTALS 0x10004
#define R_OVERLAY_LIVE 0x20004
#define R_OVERLAY 0x20008
#define R_NORMAL_LIVE 0x30008
#define R_NORMAL 0x3000c
#define R_DID_LIVE 0x40000
#define R_DID 0x40004
#define R_CMAP_FIFO 0x58000

#define IDENT 0x666
#define CONTROL_REVISION 2
#define CONTROL_INTERNAL_CLOCK BIT(25)
#define SCAN_FREEZE BIT(31)
#define SELFTEST_DONE BIT(31)
#define CMAP_FIFO_READY 0x3f
#define RETRACE_FRAME BIT(1)
/* 1024 by 768 at 75 Hz, the mode the PROM falls back to. */
#define LINE_NS 16667
#define DEFAULT_LINES 800

struct SGIArsenicState {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    MemoryRegion retrace_mr;
    qemu_irq irq;
    QEMUTimer *frame_timer;
    uint32_t reg[BLOCK_SIZE / 4];
    uint32_t retrace;
    uint32_t frozen_line;
    int64_t epoch_ns;
};

static unsigned arsenic_lines(SGIArsenicState *s)
{
    unsigned total = extract32(s->reg[R_TOTALS / 4], 12, 12);

    return total ? total : DEFAULT_LINES;
}

static uint32_t arsenic_line(SGIArsenicState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    return (now - s->epoch_ns) / LINE_NS % arsenic_lines(s);
}

static void arsenic_frame_arm(SGIArsenicState *s)
{
    timer_mod(s->frame_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                              (int64_t)arsenic_lines(s) * LINE_NS);
}

static void arsenic_retrace_update(SGIArsenicState *s)
{
    qemu_set_irq(s->irq, !!(s->retrace & RETRACE_FRAME));
}

/* The frame ends and the retrace bit latches until software clears it. */
static void arsenic_frame_end(void *opaque)
{
    SGIArsenicState *s = opaque;

    s->retrace |= RETRACE_FRAME;
    arsenic_retrace_update(s);
    arsenic_frame_arm(s);
}

static void arsenic_unimp(hwaddr addr, unsigned size, bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-arsenic: %s of %u bytes at 0x%" HWADDR_PRIx
                  " is not modelled\n", write ? "write" : "read", size, addr);
}

static uint64_t arsenic_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIArsenicState *s = opaque;
    uint32_t val;

    /* 32-bit loads, and the byte loads that read a freeze or live bit. */
    if (!(size == 4 && !(addr & 3)) &&
        !(size == 1 && (addr == R_SCAN + 3 || addr == R_OVERLAY_LIVE ||
                        addr == R_NORMAL_LIVE || addr == R_DID_LIVE + 2))) {
        arsenic_unimp(addr, size, false);
        return 0;
    }
    val = s->reg[addr / 4];
    switch (addr & ~3) {
    case R_CONTROL:
        val = (val & ~0xf) | CONTROL_REVISION | CONTROL_INTERNAL_CLOCK;
        break;
    case R_IDENT:
        val = IDENT;
        break;
    case R_SELFTEST:
        val = (val & ~0x0f000000) | SELFTEST_DONE;
        break;
    case R_I2C_CRT:
    case R_I2C_PANEL:
        /* No device: both lines read low. */
        val = 0;
        break;
    case R_SCAN:
        val = (val & SCAN_FREEZE) |
              ((val & SCAN_FREEZE ? s->frozen_line : arsenic_line(s)) << 12);
        break;
    case R_CMAP_FIFO:
        val = CMAP_FIFO_READY;
        break;
    }
    return extract32(val, (addr & 3) * 8, size * 8);
}

/* A live copy of a control bit takes the shadow's value at once. */
static void arsenic_follow(SGIArsenicState *s, hwaddr live, unsigned live_bit,
                           hwaddr shadow, unsigned shadow_bit)
{
    s->reg[live / 4] = deposit32(s->reg[live / 4], live_bit, 1,
                                 extract32(s->reg[shadow / 4], shadow_bit, 1));
}

static void arsenic_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    SGIArsenicState *s = opaque;

    if (size != 4 || (addr & 3)) {
        arsenic_unimp(addr, size, true);
        return;
    }
    switch (addr) {
    case R_SCAN:
        if ((val & SCAN_FREEZE) && !(s->reg[addr / 4] & SCAN_FREEZE)) {
            s->frozen_line = arsenic_line(s);
        }
        val &= SCAN_FREEZE;
        break;
    case R_IDENT:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-arsenic: write to the identification word\n");
        return;
    }
    s->reg[addr / 4] = val;
    switch (addr) {
    case R_OVERLAY:
        arsenic_follow(s, R_OVERLAY_LIVE, 0, R_OVERLAY, 0);
        break;
    case R_NORMAL:
        arsenic_follow(s, R_NORMAL_LIVE, 0, R_NORMAL, 0);
        break;
    case R_DID:
        arsenic_follow(s, R_DID_LIVE, 16, R_DID, 16);
        break;
    case R_TOTALS:
        arsenic_frame_arm(s);
        break;
    }
}

static const MemoryRegionOps arsenic_ops = {
    .read = arsenic_read,
    .write = arsenic_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 4, .unaligned = true },
};

/* Reading it clears nothing. A 0 written to a bit clears it, a 1 leaves it. */
static uint64_t retrace_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIArsenicState *s = opaque;

    return s->retrace;
}

static void retrace_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    SGIArsenicState *s = opaque;

    s->retrace &= val;
    arsenic_retrace_update(s);
}

static const MemoryRegionOps retrace_ops = {
    .read = retrace_read,
    .write = retrace_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void arsenic_reset_hold(Object *obj, ResetType type)
{
    SGIArsenicState *s = SGI_ARSENIC(obj);

    memset(s->reg, 0, sizeof(s->reg));
    s->retrace = 0;
    s->frozen_line = 0;
    s->epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    arsenic_retrace_update(s);
    arsenic_frame_arm(s);
}

static void arsenic_init(Object *obj)
{
    SGIArsenicState *s = SGI_ARSENIC(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->regs_mr, obj, &arsenic_ops, s, "sgi-arsenic",
                          BLOCK_SIZE);
    memory_region_init_io(&s->retrace_mr, obj, &retrace_ops, s,
                          "sgi-arsenic.retrace", 4);
    sysbus_init_mmio(sbd, &s->regs_mr);
    sysbus_init_mmio(sbd, &s->retrace_mr);
    sysbus_init_irq(sbd, &s->irq);
}

static void arsenic_realize(DeviceState *dev, Error **errp)
{
    SGIArsenicState *s = SGI_ARSENIC(dev);

    s->frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, arsenic_frame_end, s);
}

static void arsenic_unrealize(DeviceState *dev)
{
    timer_free(SGI_ARSENIC(dev)->frame_timer);
}

static int arsenic_post_load(void *opaque, int version_id)
{
    arsenic_retrace_update(opaque);
    return 0;
}

static const VMStateDescription arsenic_vmstate = {
    .name = TYPE_SGI_ARSENIC,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = arsenic_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(reg, SGIArsenicState, BLOCK_SIZE / 4),
        VMSTATE_UINT32(retrace, SGIArsenicState),
        VMSTATE_UINT32(frozen_line, SGIArsenicState),
        VMSTATE_INT64(epoch_ns, SGIArsenicState),
        VMSTATE_TIMER_PTR(frame_timer, SGIArsenicState),
        VMSTATE_END_OF_LIST()
    }
};

static void arsenic_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Arsenic display back end (register stub)";
    dc->realize = arsenic_realize;
    dc->unrealize = arsenic_unrealize;
    dc->vmsd = &arsenic_vmstate;
    rc->phases.hold = arsenic_reset_hold;
}

static const TypeInfo arsenic_type = {
    .name = TYPE_SGI_ARSENIC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIArsenicState),
    .instance_init = arsenic_init,
    .class_init = arsenic_class_init,
};

static void arsenic_register_types(void)
{
    type_register_static(&arsenic_type);
}

type_init(arsenic_register_types)
