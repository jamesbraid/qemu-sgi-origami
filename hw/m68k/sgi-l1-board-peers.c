/*
 * The polled devices of an Origin 3000 C-brick L1 board.
 *
 * Bus select, expanders and monitors the firmware's C-brick tables name;
 * the board page rates every choice.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "monitor/qdev.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/core/sysbus.h"
#include "hw/i2c/i2c-wire.h"
#include "hw/m68k/sgi-l1-board-peers.h"
#include "hw/misc/sgi-l1-identity.h"
#include "migration/vmstate.h"
#include "trace.h"

#define TYPE_SGI_L1_SEGMENT_TARGET "sgi-l1-segment-target"
OBJECT_DECLARE_SIMPLE_TYPE(SegmentTarget, SGI_L1_SEGMENT_TARGET)

#define TYPE_SGI_L1_EXPANDER "sgi-l1-expander"
OBJECT_DECLARE_SIMPLE_TYPE(Expander, SGI_L1_EXPANDER)

#define TYPE_SGI_L1_MONITOR "sgi-l1-monitor"
OBJECT_DECLARE_SIMPLE_TYPE(EnvMonitor, SGI_L1_MONITOR)

#define TYPE_SGI_L1_SEGMENT_ROM "sgi-l1-segment-rom"
OBJECT_DECLARE_SIMPLE_TYPE(SegmentRom, SGI_L1_SEGMENT_ROM)

#define TYPE_SGI_L1_BUS_SELECT "sgi-l1-bus-select"
OBJECT_DECLARE_SIMPLE_TYPE(BusSelect, SGI_L1_BUS_SELECT)

#define TYPE_SGI_L1_DISPLAY "sgi-l1-display"
OBJECT_DECLARE_SIMPLE_TYPE(Display, SGI_L1_DISPLAY)

#define TYPE_SGI_L1_CBRICK_SIGNALS "sgi-l1-cbrick-signals"
OBJECT_DECLARE_SIMPLE_TYPE(CBrickSignals, SGI_L1_CBRICK_SIGNALS)

#define TYPE_SGI_L1_SCAN_TAP "sgi-l1-scan-tap"
OBJECT_DECLARE_SIMPLE_TYPE(ScanTap, SGI_L1_SCAN_TAP)

#define SELECT_ADDR7        0x27    /* wire address 0x4e */
#define SELECT_OFF          0xff    /* every segment off */

/* A device on one segment of the board's two-wire bus. */
struct SegmentTarget {
    I2CSlave parent_obj;

    /* 0 is the controller's own bus; 2 to 13 are behind the select. */
    uint8_t segment;
    BusSelect *select;
};

/* A byte-wide quasi-bidirectional expander: no register byte. */
struct Expander {
    SegmentTarget parent_obj;

    uint8_t input_mask;
    /* What the outside drives on the input pins. */
    uint8_t input_pins;
    uint8_t latch;
    /* Each write drives this with the whole byte as its level. */
    qemu_irq out;
};

struct BusSelect {
    Expander parent_obj;
};

/* A monitor: 256 registers behind a pointer byte; a read returns *pointer. */
struct EnvMonitor {
    SegmentTarget parent_obj;

    uint8_t regs[256];
    uint8_t pointer;
    bool have_pointer;
    /* Registers 0x20 to 0x25 at reset, one byte each, low byte first. */
    uint64_t rail_counts;
    /* Registers 0x27 (temperature) and 0x28, 0x29 (fan counts) at reset. */
    uint8_t temperature;
    uint8_t fan_count;
};

/* A read-only record EEPROM behind a segment select: address, then data. */
#define ROM_SIZE    256

struct SegmentRom {
    SegmentTarget parent_obj;

    uint8_t data[ROM_SIZE];
    uint8_t pointer;
    bool have_pointer;
};

/* The front-panel display: a byte sink that keeps its last write. */
#define DISPLAY_ADDR7       0x78    /* wire 0xf0 to write, 0xf1 to read */
#define DISPLAY_MAX_WRITE   73      /* the longest command: '6' and 72 bytes */

struct Display {
    SegmentTarget parent_obj;

    uint8_t last[DISPLAY_MAX_WRITE];
    unsigned len;
    bool fresh;     /* the next byte starts a new write */
};

/* Bits 7-4 low enable segments 2-5; bit 3 low and bits 2:0 give 6-13. */
static bool select_reaches(uint8_t sel, unsigned segment)
{
    if (segment >= 2 && segment <= 5) {
        return !(sel & (0x80 >> (segment - 2)));
    }
    if (segment >= 6 && segment <= 13) {
        return !(sel & 0x08) && (sel & 7) == segment - 6;
    }
    return false;
}

static bool segment_target_match(I2CSlave *candidate, uint8_t address,
                                 bool broadcast, I2CNodeList *current_devs)
{
    SegmentTarget *t = SGI_L1_SEGMENT_TARGET(candidate);
    I2CNode *node;

    if (t->segment && !(t->select &&
        select_reaches(t->select->parent_obj.latch, t->segment))) {
        return broadcast;
    }
    if (candidate->address != address && !broadcast) {
        return false;
    }
    node = g_new(I2CNode, 1);
    node->elt = candidate;
    QLIST_INSERT_HEAD(current_devs, node, next);
    return true;
}

static int segment_target_event(I2CSlave *s, enum i2c_event event)
{
    switch (event) {
    case I2C_START_RECV:
    case I2C_START_SEND:
    case I2C_FINISH:
    case I2C_NACK:
    case I2C_RESTART:
        return 0;
    default:
        return -1;
    }
}

static void segment_target_realize(DeviceState *dev, Error **errp)
{
    SegmentTarget *t = SGI_L1_SEGMENT_TARGET(dev);

    if (t->segment == 1 || t->segment > 13) {
        error_setg(errp, "segment is 0, or 2 to 13");
    } else if (t->segment && !t->select) {
        error_setg(errp, "a device on segment %u needs a bus-select",
                   t->segment);
    }
}

static const Property segment_target_props[] = {
    DEFINE_PROP_UINT8("segment", SegmentTarget, segment, 0),
    DEFINE_PROP_LINK("bus-select", SegmentTarget, select,
                     TYPE_SGI_L1_BUS_SELECT, BusSelect *),
};

static void segment_target_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    sc->match_and_add = segment_target_match;
    sc->event = segment_target_event;
    DEVICE_CLASS(oc)->realize = segment_target_realize;
    device_class_set_props(DEVICE_CLASS(oc), segment_target_props);
}

static int expander_send(I2CSlave *s, uint8_t data)
{
    Expander *e = SGI_L1_EXPANDER(s);

    e->latch = data;
    trace_sgi_l1_expander_write(s->address << 1,
                                SGI_L1_SEGMENT_TARGET(s)->segment, data);
    qemu_set_irq(e->out, data);
    return 0;
}

/* A pin reads low if the latch or the outside drives it low. */
static uint8_t expander_recv(I2CSlave *s)
{
    Expander *e = SGI_L1_EXPANDER(s);
    uint8_t val = e->latch & (e->input_pins | ~e->input_mask);

    trace_sgi_l1_expander_read(s->address << 1,
                               SGI_L1_SEGMENT_TARGET(s)->segment, val);
    return val;
}

/*
 * Latches power on at 0xff and nothing resets them: an approximation, the
 * supply tie to the controller reset is unknown.
 */
static void expander_init(Object *obj)
{
    Expander *e = SGI_L1_EXPANDER(obj);

    e->latch = 0xff;
    e->input_pins = 0xff;
    /* Settable while running: a peer attached or a regulator failing. */
    object_property_add_uint8_ptr(obj, "input-pins", &e->input_pins,
                                  OBJ_PROP_FLAG_READWRITE);
    qdev_init_gpio_out_named(DEVICE(obj), &e->out, "latch", 1);
}

/* The board refuses migration, but a timed wire bus needs a vmsd. */
static const VMStateDescription vmstate_expander = {
    .name = TYPE_SGI_L1_EXPANDER,
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj.parent_obj, Expander),
        VMSTATE_UINT8(latch, Expander),
        VMSTATE_UINT8(input_pins, Expander),
        VMSTATE_END_OF_LIST()
    },
};

static const Property expander_props[] = {
    DEFINE_PROP_UINT8("input-mask", Expander, input_mask, 0),
};

static void expander_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    sc->send = expander_send;
    sc->recv = expander_recv;
    device_class_set_props(DEVICE_CLASS(oc), expander_props);
    DEVICE_CLASS(oc)->desc = "SGI L1 board byte-wide expander";
    DEVICE_CLASS(oc)->vmsd = &vmstate_expander;
}

/* The enabled segments as a mask, bit n for segment n: a test hook. */
static void bus_select_get_segments(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    uint8_t sel = SGI_L1_EXPANDER(obj)->latch;
    uint16_t mask = 0;
    unsigned seg;

    for (seg = 2; seg <= 13; seg++) {
        if (select_reaches(sel, seg)) {
            mask |= 1u << seg;
        }
    }
    visit_type_uint16(v, name, &mask, errp);
}

static void bus_select_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->desc = "SGI L1 board bus select expander";
    object_class_property_add(oc, "enabled-segments", "uint16", NULL,
                              bus_select_get_segments, NULL, NULL, NULL);
}

static int monitor_event(I2CSlave *s, enum i2c_event event)
{
    EnvMonitor *m = SGI_L1_MONITOR(s);

    /* A repeated START keeps the pointer: a read finds its register by it. */
    if (event == I2C_START_SEND || event == I2C_FINISH) {
        m->have_pointer = false;
    }
    return segment_target_event(s, event);
}

static int monitor_send(I2CSlave *s, uint8_t data)
{
    EnvMonitor *m = SGI_L1_MONITOR(s);

    if (!m->have_pointer) {
        m->pointer = data;
        m->have_pointer = true;
        return 0;
    }
    m->regs[m->pointer] = data;
    trace_sgi_l1_monitor_write(s->address << 1,
                               SGI_L1_SEGMENT_TARGET(s)->segment,
                               m->pointer, data);
    return 0;
}

static uint8_t monitor_recv(I2CSlave *s)
{
    EnvMonitor *m = SGI_L1_MONITOR(s);
    uint8_t val = m->regs[m->pointer];

    trace_sgi_l1_monitor_read(s->address << 1,
                              SGI_L1_SEGMENT_TARGET(s)->segment,
                              m->pointer, val);
    return val;
}

static void monitor_reset_hold(Object *obj, ResetType type)
{
    EnvMonitor *m = SGI_L1_MONITOR(obj);

    memset(m->regs, 0, sizeof(m->regs));
    for (int i = 0; i < 6; i++) {
        m->regs[0x20 + i] = m->rail_counts >> (8 * i);
    }
    m->regs[0x27] = m->temperature;
    m->regs[0x28] = m->regs[0x29] = m->fan_count;
    m->pointer = 0;
    m->have_pointer = false;
}

static int rom_event(I2CSlave *s, enum i2c_event event)
{
    SegmentRom *r = SGI_L1_SEGMENT_ROM(s);

    /* A repeated START keeps the word address a read starts from. */
    if (event == I2C_START_SEND || event == I2C_FINISH) {
        r->have_pointer = false;
    }
    return segment_target_event(s, event);
}

static int rom_send(I2CSlave *s, uint8_t data)
{
    SegmentRom *r = SGI_L1_SEGMENT_ROM(s);

    if (!r->have_pointer) {
        r->pointer = data;
        r->have_pointer = true;
    } else {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: write to a read-only record EEPROM ignored\n",
                      object_get_typename(OBJECT(s)));
    }
    return 0;
}

static uint8_t rom_recv(I2CSlave *s)
{
    SegmentRom *r = SGI_L1_SEGMENT_ROM(s);

    return r->data[r->pointer++];
}

static const VMStateDescription vmstate_rom = {
    .name = TYPE_SGI_L1_SEGMENT_ROM,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj.parent_obj, SegmentRom),
        VMSTATE_UINT8(pointer, SegmentRom),
        VMSTATE_BOOL(have_pointer, SegmentRom),
        VMSTATE_END_OF_LIST()
    },
};

static void rom_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    sc->event = rom_event;
    sc->send = rom_send;
    sc->recv = rom_recv;
    dc->desc = "SGI L1 board record EEPROM behind a bus segment";
    dc->vmsd = &vmstate_rom;
}

static const VMStateDescription vmstate_monitor = {
    .name = TYPE_SGI_L1_MONITOR,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj.parent_obj, EnvMonitor),
        VMSTATE_UINT8_ARRAY(regs, EnvMonitor, 256),
        VMSTATE_UINT8(pointer, EnvMonitor),
        VMSTATE_BOOL(have_pointer, EnvMonitor),
        VMSTATE_END_OF_LIST()
    },
};

static const Property monitor_props[] = {
    DEFINE_PROP_UINT64("rail-counts", EnvMonitor, rail_counts, 0),
    DEFINE_PROP_UINT8("temperature", EnvMonitor, temperature, 0),
    DEFINE_PROP_UINT8("fan-count", EnvMonitor, fan_count, 0),
};

static void monitor_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    sc->event = monitor_event;
    sc->send = monitor_send;
    sc->recv = monitor_recv;
    dc->desc = "SGI L1 board voltage and temperature monitor";
    dc->vmsd = &vmstate_monitor;
    device_class_set_props(dc, monitor_props);
    RESETTABLE_CLASS(oc)->phases.hold = monitor_reset_hold;
}

static int display_event(I2CSlave *s, enum i2c_event event)
{
    if (event == I2C_START_SEND) {
        SGI_L1_DISPLAY(s)->fresh = true;
    }
    return segment_target_event(s, event);
}

static int display_send(I2CSlave *s, uint8_t data)
{
    Display *d = SGI_L1_DISPLAY(s);

    if (d->fresh) {
        d->len = 0;
        d->fresh = false;
    }
    if (d->len < DISPLAY_MAX_WRITE) {
        d->last[d->len++] = data;
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-l1-display: write longer than "
                      "%d bytes, the rest is not kept\n", DISPLAY_MAX_WRITE);
    }
    trace_sgi_l1_display_write(data);
    return 0;
}

/* The reset read's value is unknown; zero leaves the one-character form off. */
static uint8_t display_recv(I2CSlave *s)
{
    return 0;
}

/* The last write as hex bytes, command first: a test hook. */
static char *display_get_last_write(Object *obj, Error **errp)
{
    Display *d = SGI_L1_DISPLAY(obj);
    GString *str = g_string_new(NULL);
    unsigned i;

    for (i = 0; i < d->len; i++) {
        g_string_append_printf(str, i ? " %02x" : "%02x", d->last[i]);
    }
    return g_string_free(str, false);
}

static void display_reset_hold(Object *obj, ResetType type)
{
    Display *d = SGI_L1_DISPLAY(obj);

    d->len = 0;
    d->fresh = false;
}

static const VMStateDescription vmstate_display = {
    .name = TYPE_SGI_L1_DISPLAY,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj.parent_obj, Display),
        VMSTATE_UINT8_ARRAY(last, Display, DISPLAY_MAX_WRITE),
        VMSTATE_UINT32(len, Display),
        VMSTATE_BOOL(fresh, Display),
        VMSTATE_END_OF_LIST()
    },
};

static void display_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    sc->event = display_event;
    sc->send = display_send;
    sc->recv = display_recv;
    dc->desc = "SGI L1 board front-panel display";
    dc->vmsd = &vmstate_display;
    RESETTABLE_CLASS(oc)->phases.hold = display_reset_hold;
    object_class_property_add_str(oc, "last-write", display_get_last_write,
                                  NULL);
}

/* The C-brick's signal decode: logical events, the pins are unknown. */
#define SIG_FAN         0
#define SIG_BEDROCK1    1
#define SIG_BEDROCK2    2
#define SIG_REGS        3

#define SIG_NODE_POWER  0
#define SIG_RESET_HOLD  1
#define SIG_SOFT_RESET  2
#define SIG_NMI         3
#define SIG_LINES       4

static const char *const signal_reg_names[SIG_REGS] = {
    "fan", "bedrock1", "bedrock2"
};
static const char *const signal_line_names[SIG_LINES] = {
    "node-power", "reset-hold", "soft-reset", "nmi"
};

typedef struct SignalReg {
    CBrickSignals *d;
    uint8_t val;
} SignalReg;

/* A sysbus device so the machine reset reaches it; it has no registers. */
struct CBrickSignals {
    SysBusDevice parent_obj;

    SignalReg reg[SIG_REGS];
    qemu_irq out[SIG_LINES];
    int8_t level[SIG_LINES];    /* last driven; -1 before the first reset */
    bool b1_written;            /* soft reset is idle until the first write */
};

static void signals_update(CBrickSignals *d)
{
    uint8_t fan = d->reg[SIG_FAN].val;
    uint8_t b1 = d->reg[SIG_BEDROCK1].val;
    uint8_t b2 = d->reg[SIG_BEDROCK2].val;
    bool level[SIG_LINES];
    int i;

    /* FAN bit 7 enables the 48 V supply; low is on. */
    level[SIG_NODE_POWER] = !(fan & 0x80);
    /* Held while any of the three bits the firmware clears is clear. */
    level[SIG_RESET_HOLD] = !(b1 & 0x01) || !(b1 & 0x02) || !(b2 & 0x01);
    /* Idle low until written: all ones would assert it, which is unknown. */
    level[SIG_SOFT_RESET] = d->b1_written && (b1 & 0x80);
    level[SIG_NMI] = !(b1 & 0x40);
    for (i = 0; i < SIG_LINES; i++) {
        if (d->level[i] != level[i]) {
            d->level[i] = level[i];
            trace_sgi_l1_signal_decode(signal_line_names[i], level[i],
                                       fan, b1, b2);
            qemu_set_irq(d->out[i], level[i]);
        }
    }
}

static void signals_reg_in(void *opaque, int n, int level)
{
    SignalReg *r = opaque;

    r->val = level;
    if (r == &r->d->reg[SIG_BEDROCK1]) {
        r->d->b1_written = true;
    }
    signals_update(r->d);
}

static void signals_init(Object *obj)
{
    CBrickSignals *d = SGI_L1_CBRICK_SIGNALS(obj);
    DeviceState *dev = DEVICE(obj);
    int i;

    for (i = 0; i < SIG_REGS; i++) {
        d->reg[i].d = d;
        d->reg[i].val = 0xff;   /* the expanders' power-on state */
        qdev_init_gpio_in_named_with_opaque(dev, signals_reg_in, &d->reg[i],
                                            signal_reg_names[i], 1);
    }
    for (i = 0; i < SIG_LINES; i++) {
        d->level[i] = -1;
        qdev_init_gpio_out_named(dev, &d->out[i], signal_line_names[i], 1);
    }
}

/* The first reset drives the power-on levels; later ones keep the outputs. */
static void signals_reset_hold(Object *obj, ResetType type)
{
    CBrickSignals *d = SGI_L1_CBRICK_SIGNALS(obj);

    if (d->level[0] < 0) {
        signals_update(d);
    }
}

static void signals_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->desc = "SGI L1 board C-brick signal decode";
    RESETTABLE_CLASS(oc)->phases.hold = signals_reset_hold;
}

/* The scan master's pins on the parallel port, and the only input. */
#define PP_PSI      0x08
#define PP_TRST     0x10    /* active low */
#define PP_TMS      0x20
#define PP_TCK      0x40
#define PP_TDI      0x80
#define PP_TDO      0x01
#define TAP_IR_BITS 12
/* The instruction after which an 8-bit data scan selects the scan chip. */
#define TAP_IR_SELECT   0x004

enum {
    TAP_TLR, TAP_RTI, TAP_SELDR, TAP_CAPDR, TAP_SHDR, TAP_EX1DR, TAP_PAUDR,
    TAP_EX2DR, TAP_UPDR, TAP_SELIR, TAP_CAPIR, TAP_SHIR, TAP_EX1IR,
    TAP_PAUIR, TAP_EX2IR, TAP_UPIR,
};

static const char *const tap_state_names[] = {
    "Test-Logic-Reset", "Run-Test/Idle", "Select-DR", "Capture-DR",
    "Shift-DR", "Exit1-DR", "Pause-DR", "Exit2-DR", "Update-DR", "Select-IR",
    "Capture-IR", "Shift-IR", "Exit1-IR", "Pause-IR", "Exit2-IR", "Update-IR",
};

/* The IEEE 1149.1 state machine: the next state for TMS low and high. */
static const uint8_t tap_next[16][2] = {
    [TAP_TLR] = { TAP_RTI, TAP_TLR },
    [TAP_RTI] = { TAP_RTI, TAP_SELDR },
    [TAP_SELDR] = { TAP_CAPDR, TAP_SELIR },
    [TAP_CAPDR] = { TAP_SHDR, TAP_EX1DR },
    [TAP_SHDR] = { TAP_SHDR, TAP_EX1DR },
    [TAP_EX1DR] = { TAP_PAUDR, TAP_UPDR },
    [TAP_PAUDR] = { TAP_PAUDR, TAP_EX2DR },
    [TAP_EX2DR] = { TAP_SHDR, TAP_UPDR },
    [TAP_UPDR] = { TAP_RTI, TAP_SELDR },
    [TAP_SELIR] = { TAP_CAPIR, TAP_TLR },
    [TAP_CAPIR] = { TAP_SHIR, TAP_EX1IR },
    [TAP_SHIR] = { TAP_SHIR, TAP_EX1IR },
    [TAP_EX1IR] = { TAP_PAUIR, TAP_UPIR },
    [TAP_PAUIR] = { TAP_PAUIR, TAP_EX2IR },
    [TAP_EX2IR] = { TAP_SHIR, TAP_UPIR },
    [TAP_UPIR] = { TAP_RTI, TAP_SELDR },
};

/*
 * A 12-bit instruction register and a 1-bit bypass. The instruction register
 * captures 1 and the selected chip's address (bits 4 to 11) for the firmware.
 */
struct ScanTap {
    SysBusDevice parent_obj;

    qemu_irq pins_out;      /* PPDAT's input byte: only TDO is driven */
    uint8_t pins;           /* the last output byte seen */
    uint8_t state;
    uint16_t ir_shift;
    uint16_t ir;
    bool bypass;
    bool tdo;
    uint8_t sel;            /* the address the last select scan shifted in */
    /* The data of the scan in progress, in time order. */
    uint64_t din, dout;
    unsigned nbits;
};

static void tap_set_tdo(ScanTap *t, bool tdo)
{
    t->tdo = tdo;
    qemu_set_irq(t->pins_out, 0xfe | tdo);
}

static void tap_enter(ScanTap *t, unsigned state)
{
    if (state != t->state) {
        trace_sgi_l1_tap_state(tap_state_names[t->state],
                                 tap_state_names[state]);
    }
    t->state = state;
    switch (state) {
    case TAP_TLR:
        t->ir = (1u << TAP_IR_BITS) - 1;
        break;
    case TAP_CAPIR:
        t->ir_shift = 1 | t->sel << 4;
        break;
    case TAP_CAPDR:
        t->bypass = false;
        break;
    case TAP_UPIR:
        t->ir = t->ir_shift;
        /* fall through */
    case TAP_UPDR:
        if (state == TAP_UPDR && t->ir == TAP_IR_SELECT && t->nbits == 8) {
            t->sel = revbit8(t->din);
        }
        trace_sgi_l1_tap_scan(state == TAP_UPIR, t->nbits, t->din, t->dout);
        t->nbits = 0;
        t->din = t->dout = 0;
        break;
    default:
        break;
    }
}

/* TDI and TMS are taken on the rising TCK edge. */
static void tap_clock(ScanTap *t, bool tms, bool tdi)
{
    if (t->state == TAP_SHIR || t->state == TAP_SHDR) {
        t->din = t->din << 1 | tdi;
        t->dout = t->dout << 1 | t->tdo;
        t->nbits++;
        if (t->state == TAP_SHIR) {
            t->ir_shift = (t->ir_shift >> 1) | tdi << (TAP_IR_BITS - 1);
        } else {
            t->bypass = tdi;
        }
    }
    tap_enter(t, tap_next[t->state][tms]);
}

/*
 * With TCK low TDO shows the low bit the next rising edge shifts out, so a
 * read before that edge sees it.
 */
static void tap_settle(ScanTap *t)
{
    bool tdo = false;

    if (t->state == TAP_SHIR) {
        tdo = t->ir_shift & 1;
    } else if (t->state == TAP_SHDR) {
        tdo = t->bypass;
    }
    tap_set_tdo(t, tdo);
}

static void tap_pins_in(void *opaque, int n, int level)
{
    ScanTap *t = opaque;
    uint8_t old = t->pins;

    t->pins = level;
    if ((old ^ level) & ~PP_TCK) {
        trace_sgi_l1_tap_pins(level);
    }
    if (!(level & PP_TRST)) {
        tap_enter(t, TAP_TLR);
    } else if (!(old & PP_TCK) && (level & PP_TCK)) {
        tap_clock(t, level & PP_TMS, level & PP_TDI);
    }
    if (old & PP_TCK && !(level & PP_TCK)) {
        tap_settle(t);
    }
}

static void tap_init(Object *obj)
{
    ScanTap *t = SGI_L1_SCAN_TAP(obj);
    DeviceState *dev = DEVICE(obj);

    qdev_init_gpio_in_named(dev, tap_pins_in, "pins", 1);
    qdev_init_gpio_out_named(dev, &t->pins_out, "tdo", 1);
}

static void tap_reset_hold(Object *obj, ResetType type)
{
    ScanTap *t = SGI_L1_SCAN_TAP(obj);

    t->pins = 0;
    t->state = TAP_TLR;
    t->ir = t->ir_shift = (1u << TAP_IR_BITS) - 1;
    t->bypass = false;
    t->sel = 0;
    t->nbits = 0;
    t->din = t->dout = 0;
    tap_set_tdo(t, false);
}

static void tap_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->desc = "SGI L1 board scan chain";
    DEVICE_CLASS(oc)->user_creatable = false;
    RESETTABLE_CLASS(oc)->phases.hold = tap_reset_hold;
}

/* Chip select 3: the probe's registers and the activity bit. */
#define USB_WINDOW_SIZE     (64 * KiB)
#define USB_REVISION_REG    0x18
#define USB_SCRATCH_REG     0x1b
#define USB_MCSR_REG        0x1c
/* Of the three revisions the firmware passes quietly, the newest. */
#define USB_REVISION        0x13

OBJECT_DECLARE_SIMPLE_TYPE(USBWindow, SGI_L1_USB_WINDOW)

struct USBWindow {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    uint8_t scratch;
    uint8_t mcsr;       /* only bit 0 is kept */
};

static uint64_t usb_window_read(void *opaque, hwaddr addr, unsigned size)
{
    USBWindow *u = opaque;
    uint8_t val = 0;

    switch (addr) {
    case USB_REVISION_REG:
        val = USB_REVISION;
        break;
    case USB_SCRATCH_REG:
        val = u->scratch;
        break;
    case USB_MCSR_REG:
        val = u->mcsr;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "usb-controller-slot0: read of offset 0x%"
                      HWADDR_PRIx " is not modelled, reads zero\n", addr);
        return 0;
    }
    trace_sgi_l1_usb_read(addr, val);
    return val;
}

static void usb_window_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    USBWindow *u = opaque;

    switch (addr) {
    case USB_REVISION_REG:
        qemu_log_mask(LOG_GUEST_ERROR, "usb-controller-slot0: write to the "
                      "read-only revision register, ignored\n");
        return;
    case USB_SCRATCH_REG:
        u->scratch = val;
        trace_sgi_l1_usb_write(addr, val);
        return;
    case USB_MCSR_REG:
        u->mcsr = val & 1;
        trace_sgi_l1_usb_write(addr, val);
        return;
    default:
        qemu_log_mask(LOG_UNIMP, "usb-controller-slot0: write of offset 0x%"
                      HWADDR_PRIx " = 0x%" PRIx64 " is not modelled, "
                      "ignored\n", addr, val);
    }
}

static const MemoryRegionOps usb_window_ops = {
    .read = usb_window_read,
    .write = usb_window_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static void usb_window_init(Object *obj)
{
    USBWindow *u = SGI_L1_USB_WINDOW(obj);

    memory_region_init_io(&u->mmio, obj, &usb_window_ops, u,
                          "usb-controller-slot0", USB_WINDOW_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &u->mmio);
}

static void usb_window_reset_hold(Object *obj, ResetType type)
{
    SGI_L1_USB_WINDOW(obj)->scratch = 0;
    SGI_L1_USB_WINDOW(obj)->mcsr = 0;
}

static const VMStateDescription vmstate_usb_window = {
    .name = TYPE_SGI_L1_USB_WINDOW,
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(scratch, USBWindow),
        VMSTATE_UINT8(mcsr, USBWindow),
        VMSTATE_END_OF_LIST()
    },
};

static void usb_window_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->desc = "SGI L1 board management USB controller window";
    dc->vmsd = &vmstate_usb_window;
    RESETTABLE_CLASS(oc)->phases.hold = usb_window_reset_hold;
}

static const TypeInfo peer_types[] = {
    {
        .name          = TYPE_SGI_L1_SEGMENT_TARGET,
        .parent        = TYPE_I2C_SLAVE,
        .instance_size = sizeof(SegmentTarget),
        .class_init    = segment_target_class_init,
        .abstract      = true,
        .interfaces    = (const InterfaceInfo[]) {
            { TYPE_I2C_WIRE_ENDPOINT },
            { }
        },
    },
    {
        .name          = TYPE_SGI_L1_EXPANDER,
        .parent        = TYPE_SGI_L1_SEGMENT_TARGET,
        .instance_size = sizeof(Expander),
        .instance_init = expander_init,
        .class_init    = expander_class_init,
    },
    {
        .name          = TYPE_SGI_L1_MONITOR,
        .parent        = TYPE_SGI_L1_SEGMENT_TARGET,
        .instance_size = sizeof(EnvMonitor),
        .class_init    = monitor_class_init,
    },
    {
        .name          = TYPE_SGI_L1_SEGMENT_ROM,
        .parent        = TYPE_SGI_L1_SEGMENT_TARGET,
        .instance_size = sizeof(SegmentRom),
        .class_init    = rom_class_init,
    },
    {
        .name          = TYPE_SGI_L1_DISPLAY,
        .parent        = TYPE_SGI_L1_SEGMENT_TARGET,
        .instance_size = sizeof(Display),
        .class_init    = display_class_init,
    },
    {
        .name          = TYPE_SGI_L1_CBRICK_SIGNALS,
        .parent        = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(CBrickSignals),
        .instance_init = signals_init,
        .class_init    = signals_class_init,
    },
    {
        .name          = TYPE_SGI_L1_SCAN_TAP,
        .parent        = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(ScanTap),
        .instance_init = tap_init,
        .class_init    = tap_class_init,
    },
    {
        .name          = TYPE_SGI_L1_USB_WINDOW,
        .parent        = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(USBWindow),
        .instance_init = usb_window_init,
        .class_init    = usb_window_class_init,
    },
    {
        .name          = TYPE_SGI_L1_BUS_SELECT,
        .parent        = TYPE_SGI_L1_EXPANDER,
        .instance_size = sizeof(BusSelect),
        .class_init    = bus_select_class_init,
    },
};

DEFINE_TYPES(peer_types)

/* Wire addresses and input masks are the firmware's expander table. */
static const struct {
    uint8_t wire;
    uint8_t segment;
    uint8_t input_mask;
    const char *signal;     /* the decode input this expander feeds */
    const char *id;         /* a qdev id, for the ones a test drives */
    uint8_t pins;           /* the input pins' level with nothing attached */
} expanders[] = {
    { 0x40, 0, 0x0f },  /* display control */
    { 0x42, 2, 0xff },  /* LED 0 low */
    { 0x44, 2, 0xff },  /* LED 0 high */
    { 0x46, 2, 0xff },  /* LED 1 low */
    { 0x48, 2, 0xff },  /* LED 1 high */
    { 0x4c, 2, 0xf1 },  /* COM control */
    { 0x42, 3, 0x00, "bedrock1" },  /* Bedrock control 1 */
    { 0x44, 3, 0x00, "bedrock2" },  /* Bedrock control 2 */
    /* Remote power OK is low without a peer; the link LED bits are unknown. */
    { 0x46, 3, 0x55, NULL, "l1-port-control", 0xee },
    /* A set bit is a regulator fault, so none reads set. */
    { 0x48, 3, 0xde, NULL, "l1-power-control", 0x00 },
    { 0x4a, 3, 0xff },  /* processor module presence */
    { 0x4c, 3, 0x40, "fan" },       /* fan control */
};

/*
 * Rail, fan and temperature counts of a running brick: approximations, with
 * the values worked out in the commit that added them.
 */
#define COUNTS(r0, r1, r2, r3, r4, r5) \
    ((uint64_t)(r0) | (uint64_t)(r1) << 8 | (uint64_t)(r2) << 16 | \
     (uint64_t)(r3) << 24 | (uint64_t)(r4) << 32 | (uint64_t)(r5) << 40)
#define FAN_COUNT       141
#define TEMP_CBRICK     (25 + 4)
#define TEMP_IBRICK     25

static const struct {
    uint8_t wire;
    uint8_t segment;
    uint64_t rails;
} monitors[] = {
    /* The node monitors; the third is not started and measures nothing. */
    { 0x58, 2, COUNTS(192, 106, 192, 192, 192, 106) },
    { 0x5a, 2, COUNTS(192, 106, 192, 192, 192, 106) },
    { 0x5c, 2 },
};

/*
 * A processor module's code: its supply in mV (the firmware's nominal) and
 * whether its SRAM rail is 3.3 V (scaled by 4/3) rather than 2.5 V.
 */
static const struct {
    int8_t code;
    uint16_t vcpu_mv;
    bool sram33;
} pimm_codes[] = {
    { 0, 1900, true }, { 1, 1500 }, { 2, 1900, true }, { 3, 1600 },
    { 4, 1200 }, { 5, 1200 }, { 6, 1600 }, { 7, 1250 },
    { 8, 1900, true }, { 10, 1325 },
};

/* The I-brick's table: every part is on segment 0. */
static const struct {
    uint8_t wire;
    uint8_t input_mask;
    uint8_t pins;       /* the input pins' level with nothing attached */
} ibrick_expanders[] = {
    { 0x70, 0x00, 0xff },  /* power enable */
    { 0x72, 0x20, 0xff },  /* fan speed */
    /* A set bit is a regulator fault, so none reads set. */
    { 0x74, 0xff, 0x00 },  /* power status 1 */
    { 0x76, 0xff, 0x00 },  /* power status 2 */
    { 0x46, 0x55, 0xff },  /* port control */
    { 0x48, 0x00, 0xff },  /* bridge control */
    { 0x4a, 0x0b, 0xff },  /* PCI bus 1 slot 1 */
    { 0x4c, 0x0b, 0xff },  /* PCI bus 1 slot 2 */
    { 0x4e, 0x0b, 0xff },  /* PCI bus 1 slot 3 */
    { 0x42, 0x7f, 0xff },  /* PCI bus 1 slot 4 */
    { 0x7c, 0x0b, 0xff },  /* PCI bus 2 slot 1 */
    { 0x7e, 0x0b, 0xff },  /* PCI bus 2 slot 2 */
    { 0x40, 0x0f, 0xff },  /* display control */
};

/* A pin has a path to link by only once its device is realized. */
static void sgi_l1_scan_tap_fit(DeviceState *parallel_port)
{
    DeviceState *tap = qdev_new(TYPE_SGI_L1_SCAN_TAP);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(tap), &error_abort);
    qdev_connect_gpio_out_named(parallel_port, "pp-out", 0,
                                qdev_get_gpio_in_named(tap, "pins", 0));
    qdev_connect_gpio_out_named(tap, "tdo", 0,
        qdev_get_gpio_in_named(parallel_port, "pp-in", 0));
}

void sgi_l1_ibrick_peers_fit(I2CBus *bus, DeviceState *parallel_port)
{
    /* POWER 0 and 1 count their rails; -12 V is count 177, -12.05 V. */
    static const struct {
        uint8_t wire;
        uint64_t rails;
        uint8_t fan;
    } ibrick_monitors[] = {
        { 0x58, COUNTS(192, 0, 192, 192, 192, 0), FAN_COUNT },
        { 0x5a, COUNTS(0, 0, 192, 192, 192, 177), FAN_COUNT },
        { 0x5c },
    };
    I2CSlave *d;

    sgi_l1_scan_tap_fit(parallel_port);

    for (int i = 0; i < ARRAY_SIZE(ibrick_expanders); i++) {
        I2CSlave *e = i2c_slave_new(TYPE_SGI_L1_EXPANDER,
                                    ibrick_expanders[i].wire >> 1);

        qdev_prop_set_uint8(DEVICE(e), "input-mask",
                            ibrick_expanders[i].input_mask);
        object_property_set_uint(OBJECT(e), "input-pins",
                                 ibrick_expanders[i].pins, &error_abort);
        i2c_slave_realize_and_unref(e, bus, &error_abort);
    }
    for (int i = 0; i < ARRAY_SIZE(ibrick_monitors); i++) {
        I2CSlave *m = i2c_slave_new(TYPE_SGI_L1_MONITOR,
                                    ibrick_monitors[i].wire >> 1);

        qdev_prop_set_uint64(DEVICE(m), "rail-counts",
                             ibrick_monitors[i].rails);
        qdev_prop_set_uint8(DEVICE(m), "fan-count", ibrick_monitors[i].fan);
        if (i < 2) {
            qdev_prop_set_uint8(DEVICE(m), "temperature", TEMP_IBRICK);
        }
        i2c_slave_realize_and_unref(m, bus, &error_abort);
    }
    d = i2c_slave_new(TYPE_SGI_L1_DISPLAY, DISPLAY_ADDR7);
    qdev_set_id(DEVICE(d), g_strdup("l1-display"), &error_abort);
    i2c_slave_realize_and_unref(d, bus, &error_abort);
}

/* Whether @code is one the firmware takes for a present module. */
bool sgi_l1_pimm_code_valid(uint8_t code)
{
    for (int i = 0; i < ARRAY_SIZE(pimm_codes); i++) {
        if (pimm_codes[i].code == code) {
            return true;
        }
    }
    return false;
}

/* The expanders, monitors and record EEPROM of processor module @n. */
static void sgi_l1_pimm_fit(I2CBus *bus, BusSelect *sel, unsigned n,
                            bool present, uint8_t code, unsigned identity)
{
    static const struct {
        uint8_t wire;
        uint8_t input_mask;
        uint8_t pins;
    } expanders[] = {
        { 0x44, 0x36, 0x00 },   /* PIMM POWER */
        { 0x42, 0x3c, 0xff },   /* PIMM VCC OK */
    };
    uint8_t segment = 4 + n;
    uint64_t rails = 0;
    uint8_t temp = TEMP_CBRICK;
    I2CSlave *dev;

    if (present) {
        unsigned vcpu = 0, sram = 192;

        for (int i = 0; i < ARRAY_SIZE(pimm_codes); i++) {
            if (pimm_codes[i].code == code) {
                vcpu = (pimm_codes[i].vcpu_mv * 10 + 70) / 141;
                sram = pimm_codes[i].sram33 ? 190 : 192;
            }
        }
        rails = COUNTS(sram, vcpu, 192, 192, 192, 106);
    }
    for (int i = 0; present && i < ARRAY_SIZE(expanders); i++) {
        dev = i2c_slave_new(TYPE_SGI_L1_EXPANDER, expanders[i].wire >> 1);
        qdev_prop_set_uint8(DEVICE(dev), "segment", segment);
        qdev_prop_set_uint8(DEVICE(dev), "input-mask",
                            expanders[i].input_mask);
        /*
         * A set status bit is a regulator fault; the supply-good bits are
         * unnamed and stay high.
         */
        object_property_set_uint(OBJECT(dev), "input-pins",
                                 expanders[i].pins, &error_abort);
        object_property_set_link(OBJECT(dev), "bus-select", OBJECT(sel),
                                 &error_abort);
        i2c_slave_realize_and_unref(dev, bus, &error_abort);
    }
    /* Module 0's monitors are polled whether or not it is fitted. */
    for (int i = 0; (present || n == 0) && i < 2; i++) {
        dev = i2c_slave_new(TYPE_SGI_L1_MONITOR, 0x5c >> 1 | i);
        qdev_prop_set_uint8(DEVICE(dev), "segment", segment);
        qdev_prop_set_uint64(DEVICE(dev), "rail-counts", i ? 0 : rails);
        qdev_prop_set_uint8(DEVICE(dev), "temperature", temp);
        object_property_set_link(OBJECT(dev), "bus-select", OBJECT(sel),
                                 &error_abort);
        i2c_slave_realize_and_unref(dev, bus, &error_abort);
    }
    if (present) {
        g_autoptr(GByteArray) chassis = sgi_l1_identity_chassis_area();
        g_autoptr(GByteArray) board = sgi_l1_identity_board_area(
            "IP35PIMM", "NOTOBSERVED0", "00", NULL, 'D', identity * 2 + n,
            NULL, NULL);
        g_autofree uint8_t *image = sgi_l1_identity_board_image(
            chassis, board, ROM_SIZE, &error_abort);

        dev = i2c_slave_new(TYPE_SGI_L1_SEGMENT_ROM, 0xa8 >> 1);
        qdev_prop_set_uint8(DEVICE(dev), "segment", segment);
        object_property_set_link(OBJECT(dev), "bus-select", OBJECT(sel),
                                 &error_abort);
        memcpy(SGI_L1_SEGMENT_ROM(dev)->data, image, ROM_SIZE);
        i2c_slave_realize_and_unref(dev, bus, &error_abort);
    }
}

void sgi_l1_cbrick_peers_fit(I2CBus *bus, DeviceState *signals,
                             DeviceState *parallel_port, uint8_t pimm0,
                             uint8_t pimm1, unsigned identity)
{
    I2CSlave *sel = i2c_slave_new(TYPE_SGI_L1_BUS_SELECT, SELECT_ADDR7);
    DeviceState *decode = NULL;
    I2CSlave *d;
    int i;

    if (signals) {
        decode = qdev_new(TYPE_SGI_L1_CBRICK_SIGNALS);
        for (i = 0; i < SIG_LINES; i++) {
            qdev_connect_gpio_out_named(decode, signal_line_names[i], 0,
                qdev_get_gpio_in_named(signals, signal_line_names[i], 0));
        }
        sysbus_realize_and_unref(SYS_BUS_DEVICE(decode), &error_abort);
    }

    sgi_l1_scan_tap_fit(parallel_port);

    qdev_set_id(DEVICE(sel), g_strdup("l1-bus-select"), &error_abort);
    i2c_slave_realize_and_unref(sel, bus, &error_abort);
    for (i = 0; i < ARRAY_SIZE(expanders); i++) {
        I2CSlave *e = i2c_slave_new(TYPE_SGI_L1_EXPANDER,
                                    expanders[i].wire >> 1);
        DeviceState *dev = DEVICE(e);

        qdev_prop_set_uint8(dev, "segment", expanders[i].segment);
        qdev_prop_set_uint8(dev, "input-mask", expanders[i].input_mask);
        /* The processor module codes: PIMM 0 low, PIMM 1 high. */
        if (expanders[i].wire == 0x4a && expanders[i].segment == 3) {
            object_property_set_uint(OBJECT(e), "input-pins",
                                     (pimm1 & 0xf) << 4 | (pimm0 & 0xf),
                                     &error_abort);
        }
        if (expanders[i].id) {
            qdev_set_id(dev, g_strdup(expanders[i].id), &error_abort);
            object_property_set_uint(OBJECT(e), "input-pins",
                                     expanders[i].pins, &error_abort);
        }
        object_property_set_link(OBJECT(e), "bus-select", OBJECT(sel),
                                 &error_abort);
        if (decode && expanders[i].signal) {
            qdev_connect_gpio_out_named(dev, "latch", 0,
                qdev_get_gpio_in_named(decode, expanders[i].signal, 0));
        }
        i2c_slave_realize_and_unref(e, bus, &error_abort);
    }
    for (i = 0; i < ARRAY_SIZE(monitors); i++) {
        I2CSlave *m = i2c_slave_new(TYPE_SGI_L1_MONITOR,
                                    monitors[i].wire >> 1);

        qdev_prop_set_uint8(DEVICE(m), "segment", monitors[i].segment);
        qdev_prop_set_uint64(DEVICE(m), "rail-counts", monitors[i].rails);
        if (monitors[i].rails) {
            qdev_prop_set_uint8(DEVICE(m), "fan-count", FAN_COUNT);
        }
        object_property_set_link(OBJECT(m), "bus-select", OBJECT(sel),
                                 &error_abort);
        i2c_slave_realize_and_unref(m, bus, &error_abort);
    }
    for (i = 0; i < 2; i++) {
        uint8_t code = i ? pimm1 : pimm0;

        sgi_l1_pimm_fit(bus, SGI_L1_BUS_SELECT(sel), i, code != 0xf, code,
                        identity);
    }
    d = i2c_slave_new(TYPE_SGI_L1_DISPLAY, DISPLAY_ADDR7);
    qdev_set_id(DEVICE(d), g_strdup("l1-display"), &error_abort);
    i2c_slave_realize_and_unref(d, bus, &error_abort);
}
