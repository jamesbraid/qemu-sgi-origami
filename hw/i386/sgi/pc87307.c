/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * National Semiconductor PC87307 Super I/O, in the Plug and Play motherboard
 * mode with the configuration ports at 0x2e and 0x2f.
 *
 * Modelled: the configuration registers of the nine logical devices, two
 * UARTs, the floppy controller and the parallel port (standard QEMU ISA
 * devices that the base address and activate registers move and enable), the
 * GPIO block, the power-management block and the interrupt routing of the
 * four functions to ISA IRQ outputs. The keyboard and mouse controller, the
 * real-time clock, the chip selects, the watchdog and the Plug and Play ISA
 * protocol are stored or ignored. See docs/system/i386/sgi/ns-pc87307.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "chardev/char.h"
#include "hw/block/fdc.h"
#include "hw/char/parallel-isa.h"
#include "hw/char/serial-isa.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/isa/isa.h"
#include "migration/vmstate.h"
#include "system/blockdev.h"
#include "pc87307.h"

#define CONFIG_BASE 0x2e

enum {
    LD_KBC, LD_MOUSE, LD_RTC, LD_FDC, LD_PARALLEL, LD_UART2, LD_UART1,
    LD_GPIO, LD_PM, NUM_LD
};

/* Functions that raise an interrupt, in the order of the child inputs. */
enum { FN_UART1, FN_UART2, FN_FDC, FN_PARALLEL, NUM_FN };

/* Slots of the per-device registers the model keeps. */
enum {
    R_ACT, R_IRC, R_B0H, R_B0L, R_B1H, R_B1L, R_IRQ, R_TYPE, R_DMA0, R_DMA1,
    R_CFG0, R_CFG1, NUM_R
};

/* Configuration indexes. */
#define IDX_CONFIG_CONTROL 0x02
#define IDX_CSN            0x06
#define IDX_LDN            0x07
#define IDX_SID            0x20
#define IDX_SIOC1          0x21
#define IDX_SIOC2          0x22
#define IDX_CS_INDEX       0x23
#define IDX_CS_DATA        0x24

#define SID_PC87307        0xc0
#define SIOC1_LOCK         0x20
#define SIOC2_GPIO_BANK1   0x80

/* Power-management registers. */
enum { PM_FER1, PM_FER2, PM_PMC1, PM_PMC2, PM_PMC3, PM_WDTO, PM_WDCF,
       PM_WDST, NUM_PM };
#define FER2_GPIO          0x80

typedef struct LDDef {
    uint8_t reset[NUM_R];
    uint8_t wmask[NUM_R];
    uint16_t present;   /* bit per slot */
} LDDef;

#define P(r) (1 << (r))
#define P_COMMON (P(R_ACT) | P(R_IRC) | P(R_B0H) | P(R_B0L))
#define P_IRQ (P(R_IRQ) | P(R_TYPE))
#define P_DMA (P(R_DMA0) | P(R_DMA1))

/* Reset values and writable bits: datasheet Tables 2-12 to 2-20. */
static const LDDef ld_defs[NUM_LD] = {
    [LD_KBC] = {
        .reset = { 0, 0, 0x00, 0x60, 0x00, 0x64, 0x01, 0x02, 0x04, 0x04,
                   0x40 },
        .wmask = { 1, 3, 0xff, 0xfb, 0xff, 0xfb, 0x0f, 0x03, 0, 0, 0xc0 },
        .present = P_COMMON | P(R_B1H) | P(R_B1L) | P_IRQ | P_DMA | P(R_CFG0),
    },
    [LD_MOUSE] = {
        .reset = { 0, 0, 0, 0, 0, 0, 0x0c, 0x02, 0x04, 0x04 },
        .wmask = { 1, 3, 0, 0, 0, 0, 0x0f, 0x03, 0, 0 },
        .present = P(R_ACT) | P(R_IRC) | P_IRQ | P_DMA,
    },
    [LD_RTC] = {
        .reset = { 0, 0, 0x00, 0x70, 0, 0, 0x08, 0x00, 0x04, 0x04 },
        .wmask = { 1, 3, 0xff, 0xfe, 0, 0, 0x0f, 0x02, 0, 0 },
        .present = P_COMMON | P_IRQ | P_DMA,
    },
    [LD_FDC] = {
        .reset = { 0, 0, 0x03, 0xf2, 0, 0, 0x06, 0x03, 0x02, 0x04, 0x20,
                   0x00 },
        .wmask = { 1, 3, 0xff, 0xfa, 0, 0, 0x0f, 0x02, 0x07, 0, 0xff, 0xff },
        .present = P_COMMON | P_IRQ | P_DMA | P(R_CFG0) | P(R_CFG1),
    },
    [LD_PARALLEL] = {
        .reset = { 0, 0, 0x02, 0x78, 0, 0, 0x07, 0x00, 0x04, 0x04, 0xf2 },
        .wmask = { 1, 3, 0x03, 0xfc, 0, 0, 0x0f, 0x02, 0x07, 0, 0xff },
        .present = P_COMMON | P_IRQ | P_DMA | P(R_CFG0),
    },
    [LD_UART2] = {
        .reset = { 0, 0, 0x02, 0xf8, 0, 0, 0x03, 0x03, 0x04, 0x04, 0x02 },
        .wmask = { 1, 3, 0xff, 0xf8, 0, 0, 0x0f, 0x02, 0x07, 0x07, 0xfb },
        .present = P_COMMON | P_IRQ | P_DMA | P(R_CFG0),
    },
    [LD_UART1] = {
        .reset = { 0, 0, 0x03, 0xf8, 0, 0, 0x04, 0x03, 0x04, 0x04, 0x02 },
        .wmask = { 1, 3, 0xff, 0xf8, 0, 0, 0x0f, 0x02, 0, 0, 0xfb },
        .present = P_COMMON | P_IRQ | P_DMA | P(R_CFG0),
    },
    [LD_GPIO] = {
        .reset = { 0, 0, 0x00, 0x00, 0, 0, 0, 0, 0x04, 0x04 },
        .wmask = { 1, 3, 0xff, 0xf8 },
        .present = P_COMMON | P_DMA,
    },
    [LD_PM] = {
        .reset = { 0, 0, 0x00, 0x00, 0, 0, 0, 0, 0x04, 0x04 },
        .wmask = { 1, 3, 0xff, 0xfe },
        .present = P_COMMON | P_DMA,
    },
};

/* Where a bit of FER1 (or FER2 for the GPIO) gates each device. */
static const uint8_t ld_fer1_bit[NUM_LD] = {
    [LD_KBC] = 0x01, [LD_MOUSE] = 0x01, [LD_RTC] = 0x04, [LD_FDC] = 0x08,
    [LD_PARALLEL] = 0x10, [LD_UART2] = 0x20, [LD_UART1] = 0x40,
};

typedef struct PC87307State {
    ISADevice parent_obj;

    MemoryRegion config_io;
    MemoryRegion gpio_io;
    MemoryRegion pm_io;
    ISADevice *uart[2];
    ISADevice *fdc;
    ISADevice *parallel;
    hwaddr fdc_base;        /* where the child windows sit now */
    hwaddr parallel_base;
    qemu_irq fn_irq[NUM_FN];
    qemu_irq irq_out[PC87307_NUM_IRQS];

    uint8_t gpio_value;

    uint8_t index;
    uint8_t ldn;
    uint8_t csn;
    uint8_t sioc1;
    uint8_t sioc2;
    uint8_t cs_index;
    uint8_t cs[16];
    uint8_t ld[NUM_LD][NUM_R];
    uint8_t pm_index;
    uint8_t pm[NUM_PM];
    uint8_t gpio[8];
    uint8_t gpio_lock;
    bool fn_level[NUM_FN];
} PC87307State;

OBJECT_DECLARE_SIMPLE_TYPE(PC87307State, PC87307)

static int reg_slot(uint8_t index)
{
    switch (index) {
    case 0x30:
        return R_ACT;
    case 0x31:
        return R_IRC;
    case 0x60 ... 0x63:
        return R_B0H + (index - 0x60);
    case 0x70:
        return R_IRQ;
    case 0x71:
        return R_TYPE;
    case 0x74:
        return R_DMA0;
    case 0x75:
        return R_DMA1;
    case 0xf0:
        return R_CFG0;
    case 0xf1:
        return R_CFG1;
    default:
        return -1;
    }
}

static bool ld_active(PC87307State *s, int ld)
{
    if (!(s->ld[ld][R_ACT] & 1)) {
        return false;
    }
    if (ld == LD_GPIO) {
        return s->pm[PM_FER2] & FER2_GPIO;
    }
    return ld == LD_PM || (s->pm[PM_FER1] & ld_fer1_bit[ld]);
}

static uint16_t ld_base(PC87307State *s, int ld)
{
    return s->ld[ld][R_B0H] << 8 | s->ld[ld][R_B0L];
}

/* The ISA IRQ line a device maps to, or -1 for none. */
static int ld_irq(PC87307State *s, int ld)
{
    int n = s->ld[ld][R_IRQ] & 0xf;

    return (n == 1 || (n >= 3 && n <= 12) || n == 14 || n == 15) ? n : -1;
}

static void pc87307_update_irqs(PC87307State *s)
{
    static const uint8_t fn_ld[NUM_FN] = {
        [FN_UART1] = LD_UART1, [FN_UART2] = LD_UART2, [FN_FDC] = LD_FDC,
        [FN_PARALLEL] = LD_PARALLEL,
    };
    bool level[PC87307_NUM_IRQS] = {};

    for (int f = 0; f < NUM_FN; f++) {
        int ld = fn_ld[f];
        int n = ld_irq(s, ld);
        bool v = s->fn_level[f];

        if (n < 0 || !ld_active(s, ld)) {
            continue;
        }
        /* The parallel port's interrupt ignores the polarity bit. */
        if (f != FN_PARALLEL && !(s->ld[ld][R_TYPE] & 2)) {
            v = !v;
        }
        level[n] |= v;
    }
    for (int n = 0; n < PC87307_NUM_IRQS; n++) {
        qemu_set_irq(s->irq_out[n], level[n]);
    }
}

static void pc87307_fn_irq(void *opaque, int n, int level)
{
    PC87307State *s = opaque;

    s->fn_level[n] = level;
    pc87307_update_irqs(s);
}

typedef struct PortMove {
    hwaddr from, to;
} PortMove;

static int move_region(Object *child, void *opaque)
{
    PortMove *m = opaque;
    MemoryRegion *mr = MEMORY_REGION(object_dynamic_cast(child,
                                                         TYPE_MEMORY_REGION));

    if (mr) {
        memory_region_set_address(mr, mr->addr - m->from + m->to);
    }
    return 0;
}

/*
 * Move a child's I/O windows. portio_list_set_address() leaves the port
 * offsets of the windows stale, so the relocated windows answer nowhere.
 */
static void move_ports(ISADevice *child, hwaddr *cur, hwaddr base)
{
    PortMove m = { *cur, base };

    object_child_foreach(OBJECT(child), move_region, &m);
    *cur = base;
}

static void ld_apply(PC87307State *s, int ld)
{
    bool on = ld_active(s, ld);
    uint16_t base = ld_base(s, ld);

    /* The decoders ignore the low bits of the base. */
    switch (ld) {
    case LD_UART1:
    case LD_UART2: {
        ISADevice *uart = s->uart[ld == LD_UART2];

        isa_serial_set_iobase(uart, base & ~7);
        isa_serial_set_enabled(uart, on);
        break;
    }
    case LD_FDC:
        move_ports(s->fdc, &s->fdc_base, base & ~7);
        isa_fdc_set_enabled(s->fdc, on);
        break;
    case LD_PARALLEL:
        move_ports(s->parallel, &s->parallel_base, base & ~3);
        isa_parallel_set_enabled(s->parallel, on);
        break;
    case LD_GPIO:
        memory_region_set_address(&s->gpio_io, base & ~7);
        memory_region_set_enabled(&s->gpio_io, on);
        break;
    case LD_PM:
        memory_region_set_address(&s->pm_io, base & ~1);
        memory_region_set_enabled(&s->pm_io, on);
        break;
    }
}

static void apply_all(PC87307State *s)
{
    for (int ld = 0; ld < NUM_LD; ld++) {
        ld_apply(s, ld);
    }
    pc87307_update_irqs(s);
}

static void ld_reset(PC87307State *s, int ld, bool keep_cfg)
{
    for (int r = 0; r < NUM_R; r++) {
        if (keep_cfg && (r == R_CFG0 || r == R_CFG1)) {
            continue;
        }
        s->ld[ld][r] = ld_defs[ld].reset[r];
    }
}

static void pc87307_reset_hold(Object *obj, ResetType type)
{
    PC87307State *s = PC87307(obj);

    s->index = 0;
    s->ldn = 0;
    s->csn = 0;
    s->sioc1 = 0x06;
    s->sioc2 = 0x03;
    s->cs_index = 0;
    memset(s->cs, 0, sizeof(s->cs));
    for (int ld = 0; ld < NUM_LD; ld++) {
        ld_reset(s, ld, false);
    }
    s->pm_index = 0;
    s->pm[PM_FER1] = 0xff;
    s->pm[PM_FER2] = 0xff;
    s->pm[PM_PMC1] = 0x00;
    s->pm[PM_PMC2] = 0x87;
    s->pm[PM_PMC3] = 0x0e;
    s->pm[PM_WDTO] = 0x00;
    s->pm[PM_WDCF] = 0x00;
    s->pm[PM_WDST] = 0x01;
    memset(s->gpio, 0, sizeof(s->gpio));
    s->gpio[0] = 0xff;
    s->gpio[3] = 0xff;
    s->gpio[4] = 0xff;
    s->gpio[7] = 0xff;
    s->gpio_lock = 0;
    apply_all(s);
}

static uint8_t ld_read(PC87307State *s, uint8_t index)
{
    int slot = reg_slot(index);

    if (s->ldn >= NUM_LD || slot < 0 ||
        !(ld_defs[s->ldn].present & P(slot))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "pc87307: read of device %u index 0x%02x: no such "
                      "register\n", s->ldn, index);
        return 0;
    }
    return s->ld[s->ldn][slot];
}

static void ld_write(PC87307State *s, uint8_t index, uint8_t val)
{
    int slot = reg_slot(index);
    const LDDef *def;
    uint8_t old, new;
    bool unmodelled;

    if (s->ldn >= NUM_LD || slot < 0 ||
        !(ld_defs[s->ldn].present & P(slot))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "pc87307: write of 0x%02x to device %u index 0x%02x: "
                      "no such register\n", val, s->ldn, index);
        return;
    }
    def = &ld_defs[s->ldn];
    old = s->ld[s->ldn][slot];
    new = (old & ~def->wmask[slot]) | (val & def->wmask[slot]);
    s->ld[s->ldn][slot] = new;

    /* Registers whose function the model does not provide. */
    unmodelled = slot == R_IRC || slot == R_CFG0 || slot == R_CFG1 ||
                 slot == R_DMA1 ||
                 (slot == R_DMA0 && (s->ldn != LD_FDC ||
                                     new != def->reset[R_DMA0]));
    if (new != old && unmodelled) {
        qemu_log_mask(LOG_UNIMP,
                      "pc87307: device %u index 0x%02x written 0x%02x has no "
                      "effect\n", s->ldn, index, new);
    }
    ld_apply(s, s->ldn);
    pc87307_update_irqs(s);
}

static uint64_t config_read(void *opaque, hwaddr addr, unsigned size)
{
    PC87307State *s = opaque;

    if (addr == 0) {
        return s->index;
    }
    switch (s->index) {
    case IDX_CSN:
        return s->csn;
    case IDX_LDN:
        return s->ldn;
    case IDX_SID:
        return SID_PC87307;
    case IDX_SIOC1:
        return s->sioc1;
    case IDX_SIOC2:
        return s->sioc2;
    case IDX_CS_INDEX:
        return s->cs_index;
    case IDX_CS_DATA:
        return s->cs[s->cs_index];
    case 0x00 ... 0x05:
        qemu_log_mask(LOG_UNIMP, "pc87307: Plug and Play ISA register "
                      "0x%02x read\n", s->index);
        return 0;
    case 0x30 ... 0xff:
        return ld_read(s, s->index);
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "pc87307: read of undefined index 0x%02x\n", s->index);
        return 0;
    }
}

static void config_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    PC87307State *s = opaque;
    uint8_t mask;

    if (addr == 0) {
        s->index = val;
        return;
    }
    switch (s->index) {
    case IDX_CONFIG_CONTROL:
        if (val & 1) {
            for (int ld = 0; ld < NUM_LD; ld++) {
                ld_reset(s, ld, true);
            }
            apply_all(s);
        }
        if (val & 6) {
            qemu_log_mask(LOG_UNIMP, "pc87307: Plug and Play ISA state "
                          "change 0x%02x\n", (unsigned)val & 6);
        }
        break;
    case IDX_CSN:
        s->csn = val;
        break;
    case IDX_LDN:
        s->ldn = val;
        break;
    case IDX_SIOC1:
        /* Bit 4 is a strap. Bit 5 locks bits 7 and 6; only reset clears it. */
        mask = 0x2f | ((s->sioc1 & SIOC1_LOCK) ? 0 : 0xc0);
        val |= s->sioc1 & SIOC1_LOCK;
        s->sioc1 = (s->sioc1 & ~mask) | (val & mask);
        break;
    case IDX_SIOC2:
        if ((val & 3) != 3) {
            qemu_log_mask(LOG_UNIMP, "pc87307: configuration ports stay at "
                          "0x2e and 0x2f\n");
        }
        s->sioc2 = val;
        break;
    case IDX_CS_INDEX:
        s->cs_index = val & 0x0f;
        break;
    case IDX_CS_DATA:
        if (s->cs_index == 3 || s->cs_index == 7 || s->cs_index > 10) {
            qemu_log_mask(LOG_GUEST_ERROR, "pc87307: write to reserved chip "
                          "select register 0x%02x\n", s->cs_index);
            break;
        }
        if (val) {
            qemu_log_mask(LOG_UNIMP, "pc87307: chip select outputs are not "
                          "modelled\n");
        }
        s->cs[s->cs_index] = val;
        break;
    case IDX_SID:
        break;
    case 0x00 ... 0x01:
    case 0x03 ... 0x05:
        qemu_log_mask(LOG_UNIMP, "pc87307: Plug and Play ISA register "
                      "0x%02x written\n", s->index);
        break;
    case 0x30 ... 0xff:
        ld_write(s, s->index, val);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "pc87307: write of 0x%02x to undefined index 0x%02x\n",
                      (unsigned)val, s->index);
        break;
    }
}

/* A 16-bit access is split into the index and data byte cycles. */
static const MemoryRegionOps config_ops = {
    .read = config_read,
    .write = config_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 2 },
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

static uint8_t gpio_pins(PC87307State *s, int port)
{
    uint8_t dir = s->gpio[port * 4 + 1];
    uint8_t pins = port ? 0xff : s->gpio_value;

    return (s->gpio[port * 4] & dir) | (pins & ~dir);
}

static uint64_t gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    PC87307State *s = opaque;

    if (s->sioc2 & SIOC2_GPIO_BANK1) {
        return addr == 0 ? s->gpio_lock : 0;
    }
    return (addr & 3) == 0 ? gpio_pins(s, addr >> 2) : s->gpio[addr];
}

static void gpio_write(void *opaque, hwaddr addr, uint64_t val,
                       unsigned size)
{
    PC87307State *s = opaque;
    uint8_t mask = 0xff;

    if (s->sioc2 & SIOC2_GPIO_BANK1) {
        if (addr == 0) {
            s->gpio_lock |= val & 0xc0;
        }
        return;
    }
    /* Port 1's lock bits freeze GPIO17 and GPIO16; data only if output. */
    if (addr == 0) {
        mask &= ~(s->gpio_lock & s->gpio[1]);
    } else if (addr < 4) {
        mask &= ~s->gpio_lock;
    }
    s->gpio[addr] = (s->gpio[addr] & ~mask) | (val & mask);
}

static const MemoryRegionOps gpio_ops = {
    .read = gpio_read,
    .write = gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 1 },
};

static uint64_t pm_read(void *opaque, hwaddr addr, unsigned size)
{
    PC87307State *s = opaque;

    return addr == 0 ? s->pm_index : s->pm[s->pm_index];
}

static void pm_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    static const uint8_t pm_wmask[NUM_PM] = {
        [PM_FER1] = 0xff, [PM_FER2] = 0xff, [PM_PMC1] = 0x78,
        [PM_PMC2] = 0x07, [PM_PMC3] = 0x0e, [PM_WDTO] = 0xff,
        [PM_WDCF] = 0x0f,
    };
    PC87307State *s = opaque;
    uint8_t mask = pm_wmask[s->pm_index];

    if (addr == 0) {
        s->pm_index = val & 7;
        return;
    }
    if ((s->pm_index == PM_WDTO || s->pm_index == PM_WDCF) && val) {
        qemu_log_mask(LOG_UNIMP, "pc87307: the watchdog is not modelled\n");
    }
    s->pm[s->pm_index] = (s->pm[s->pm_index] & ~mask) | (val & mask);
    if (s->pm_index == PM_FER1 || s->pm_index == PM_FER2) {
        apply_all(s);
    }
}

static const MemoryRegionOps pm_ops = {
    .read = pm_read,
    .write = pm_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 2 },
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

static int pc87307_post_load(void *opaque, int version_id)
{
    PC87307State *s = opaque;

    apply_all(s);
    return 0;
}

static const VMStateDescription vmstate_pc87307 = {
    .name = "pc87307",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = pc87307_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(index, PC87307State),
        VMSTATE_UINT8(ldn, PC87307State),
        VMSTATE_UINT8(csn, PC87307State),
        VMSTATE_UINT8(sioc1, PC87307State),
        VMSTATE_UINT8(sioc2, PC87307State),
        VMSTATE_UINT8(cs_index, PC87307State),
        VMSTATE_UINT8_ARRAY(cs, PC87307State, 16),
        VMSTATE_UINT8_2DARRAY(ld, PC87307State, NUM_LD, NUM_R),
        VMSTATE_UINT8(pm_index, PC87307State),
        VMSTATE_UINT8_ARRAY(pm, PC87307State, NUM_PM),
        VMSTATE_UINT8_ARRAY(gpio, PC87307State, 8),
        VMSTATE_UINT8(gpio_lock, PC87307State),
        VMSTATE_BOOL_ARRAY(fn_level, PC87307State, NUM_FN),
        VMSTATE_END_OF_LIST()
    }
};

static ISADevice *new_child(Object *obj, const char *type, const char *name)
{
    ISADevice *child = isa_new(type);

    object_property_add_child(obj, name, OBJECT(child));
    object_unref(OBJECT(child));
    return child;
}

static void pc87307_init(Object *obj)
{
    PC87307State *s = PC87307(obj);
    DeviceState *dev = DEVICE(obj);

    memory_region_init_io(&s->config_io, obj, &config_ops, s,
                          "pc87307-config", 2);
    memory_region_init_io(&s->gpio_io, obj, &gpio_ops, s, "pc87307-gpio", 8);
    memory_region_init_io(&s->pm_io, obj, &pm_ops, s, "pc87307-pm", 2);
    qdev_init_gpio_in_named(dev, pc87307_fn_irq, "function-irq", NUM_FN);
    qdev_init_gpio_out(dev, s->irq_out, PC87307_NUM_IRQS);

    s->uart[0] = new_child(obj, TYPE_ISA_SERIAL, "uart1");
    s->uart[1] = new_child(obj, TYPE_ISA_SERIAL, "uart2");
    s->fdc = new_child(obj, TYPE_ISA_FDC, "floppy");
    s->parallel = new_child(obj, TYPE_ISA_PARALLEL, "parallel");
    object_property_add_alias(obj, "uart1-chardev", OBJECT(s->uart[0]),
                              "chardev");
    object_property_add_alias(obj, "uart2-chardev", OBJECT(s->uart[1]),
                              "chardev");
    object_property_add_alias(obj, "parallel-chardev", OBJECT(s->parallel),
                              "chardev");
}

/* The window a child is realised at: its reset base, low bits ignored. */
static uint16_t reset_base(int ld)
{
    return (ld_defs[ld].reset[R_B0H] << 8 | ld_defs[ld].reset[R_B0L]) & ~7;
}

static bool realize_child(DeviceState *child, ISABus *bus, int fn,
                          int ld, Error **errp)
{
    qdev_prop_set_uint32(child, "irq", fn);
    qdev_prop_set_uint32(child, "iobase", reset_base(ld));
    return qdev_realize(child, BUS(bus), errp);
}

static void pc87307_realize(DeviceState *dev, Error **errp)
{
    PC87307State *s = PC87307(dev);
    ISADevice *isa = ISA_DEVICE(dev);
    ISABus *bus = isa_bus_from_device(isa);
    qemu_irq *board_irqs = bus->irqs_in;
    ISAParallelState *par = ISA_PARALLEL(s->parallel);
    DriveInfo *fd[MAX_FD];
    bool ok;

    for (int f = 0; f < NUM_FN; f++) {
        s->fn_irq[f] = qdev_get_gpio_in_named(dev, "function-irq", f);
    }
    isa_register_ioport(isa, &s->config_io, CONFIG_BASE);
    memory_region_set_enabled(&s->gpio_io, false);
    memory_region_add_subregion(isa_address_space_io(isa), 0, &s->gpio_io);
    memory_region_set_enabled(&s->pm_io, false);
    memory_region_add_subregion(isa_address_space_io(isa), 0, &s->pm_io);

    /*
     * The children take their interrupt from the bus's input array. Give
     * them this device's four function inputs so it can route them.
     */
    isa_bus_register_input_irqs(bus, s->fn_irq);
    qdev_prop_set_uint32(DEVICE(s->uart[0]), "index", 0);
    qdev_prop_set_uint32(DEVICE(s->uart[1]), "index", 1);
    if (!qemu_chr_fe_backend_connected(&par->state.chr)) {
        qdev_prop_set_chr(DEVICE(s->parallel), "chardev",
                          qemu_chr_new("discarding-parallel", "null", NULL));
    }
    ok = realize_child(DEVICE(s->uart[0]), bus, FN_UART1, LD_UART1, errp) &&
         realize_child(DEVICE(s->uart[1]), bus, FN_UART2, LD_UART2, errp) &&
         realize_child(DEVICE(s->fdc), bus, FN_FDC, LD_FDC, errp) &&
         realize_child(DEVICE(s->parallel), bus, FN_PARALLEL, LD_PARALLEL,
                       errp);
    isa_bus_register_input_irqs(bus, board_irqs);
    if (!ok) {
        return;
    }
    s->fdc_base = reset_base(LD_FDC);
    s->parallel_base = reset_base(LD_PARALLEL);
    for (int i = 0; i < MAX_FD; i++) {
        fd[i] = drive_get(IF_FLOPPY, 0, i);
    }
    isa_fdc_init_drives(s->fdc, fd);
}

static const Property pc87307_properties[] = {
    DEFINE_PROP_UINT8("gpio-value", PC87307State, gpio_value, 0xff),
};

static void pc87307_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = pc87307_realize;
    dc->vmsd = &vmstate_pc87307;
    rc->phases.hold = pc87307_reset_hold;
    device_class_set_props(dc, pc87307_properties);
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static const TypeInfo pc87307_info = {
    .name = TYPE_PC87307,
    .parent = TYPE_ISA_DEVICE,
    .instance_size = sizeof(PC87307State),
    .instance_init = pc87307_init,
    .class_init = pc87307_class_init,
};

static void pc87307_register_types(void)
{
    type_register_static(&pc87307_info);
}

type_init(pc87307_register_types)
