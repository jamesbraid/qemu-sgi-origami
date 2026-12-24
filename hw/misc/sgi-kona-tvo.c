/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The DG5-2's TVO option board, called by the pipe's engine for the display
 * bus accesses. Registers and ratings: vbob-hd-options.rst.
 */

#include "qemu/osdep.h"
#include "hw/core/resettable.h"
#include "hw/i2c/i2c.h"
#include "hw/misc/sgi-kona-tvo.h"
#include "hw/misc/sgi-vbob.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/lockable.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/thread.h"

#define TVO_PIXEL_MUX       0x6300
#define TVO_OPTION_MODE     0x8400
#define TVO_SERIAL_DATA     0xa000
#define TVO_SERIAL_CONTROL  0xa001

/* S1 bits as in a PCF8584 (Philips data sheet, Tables 4 and 5); inferred. */
#define CTL_PIN     0x80
#define CTL_ESO     0x40
#define CTL_STA     0x04
#define CTL_STO     0x02
/* With ESO clear, ES1 and ES2 pick the register the data word reaches. */
#define CTL_SEL_SHIFT 4
#define SEL_OWN     0
#define SEL_VECTOR  1
#define SEL_CLOCK   2
/* Status: bit 7 busy, bit 3 not acknowledged. */
#define STATUS_NACK 0x08

struct SGIKonaTvoState {
    DeviceState parent_obj;

    I2CBus *bus;
    SGIVbobState *vbob;
    /* The engine calls from its worker thread: one access at a time. */
    QemuMutex lock;

    uint32_t pixel_mux;
    uint32_t option_mode;
    uint8_t data;           /* the data word: the last byte written */
    uint8_t own;            /* the register the reset sets to 0x50 */
    uint8_t clock;          /* the register the reset sets to 0x1c */
    uint8_t vector;
    uint8_t control;
    bool active;            /* a transfer is open on the bus */
    bool recv;              /* it is a read */
    bool dummy;             /* the next data read is the dummy one */
    bool last;              /* the next byte goes unacknowledged */
    bool nack;              /* the last byte, or the address, was not taken */
    uint8_t rx;             /* the byte clocked in ahead of the next read */
};

static void tvo_stop(SGIKonaTvoState *s)
{
    if (s->active) {
        i2c_end_transfer(s->bus);
    }
    s->active = s->recv = s->dummy = s->last = false;
}

static void tvo_start(SGIKonaTvoState *s)
{
    uint8_t address = s->data;

    /* The address byte goes to the data word first, and the start sends it. */
    tvo_stop(s);
    s->recv = address & 1;
    s->nack = i2c_start_transfer(s->bus, address >> 1, s->recv);
    s->active = !s->nack;
    s->dummy = s->active && s->recv;
    s->last = false;
}

/* The register the data word reaches, or NULL when it is the bus's. */
static uint8_t *tvo_select(SGIKonaTvoState *s)
{
    if (s->control & CTL_ESO) {
        return NULL;
    }
    switch ((s->control >> CTL_SEL_SHIFT) & 3) {
    case SEL_OWN:
        return &s->own;
    case SEL_VECTOR:
        return &s->vector;
    case SEL_CLOCK:
        return &s->clock;
    }
    qemu_log_mask(LOG_UNIMP, "sgi-kona-tvo: register select %u with ESO "
                  "clear is not one the page lists; the word goes to the bus\n",
                  (s->control >> CTL_SEL_SHIFT) & 3);
    return NULL;
}

static void tvo_control_write(SGIKonaTvoState *s, uint8_t value)
{
    s->control = value;
    if ((value & (CTL_PIN | CTL_ESO)) == (CTL_PIN | CTL_ESO)) {
        if (value & CTL_STO) {
            tvo_stop(s);
        } else if (value & CTL_STA) {
            tvo_start(s);
        }
    } else if (value == CTL_ESO) {
        /* Before the last byte of a read: it is not acknowledged. */
        s->last = true;
    }
}

static void tvo_data_write(SGIKonaTvoState *s, uint8_t value)
{
    uint8_t *reg = tvo_select(s);

    if (reg) {
        *reg = value;
        return;
    }
    s->data = value;
    if (s->active && !s->recv) {
        s->nack = i2c_send(s->bus, value);
    }
}

static uint8_t tvo_data_read(SGIKonaTvoState *s)
{
    uint8_t *reg = tvo_select(s);
    uint8_t value = s->data;

    if (reg) {
        return *reg;
    }
    if (!s->active || !s->recv) {
        return value;
    }
    /* The first read of a transfer is the dummy: it clocks in a byte. */
    if (!s->dummy) {
        value = s->rx;
    }
    s->dummy = false;
    if (s->last) {
        i2c_nack(s->bus);
        s->rx = 0;
    } else {
        s->rx = i2c_recv(s->bus);
    }
    return value;
}

int sgi_kona_tvo_bus_read(void *opaque, uint32_t addr, uint32_t *data)
{
    SGIKonaTvoState *s = opaque;

    QEMU_LOCK_GUARD(&s->lock);
    switch (addr) {
    case TVO_PIXEL_MUX:
        *data = s->pixel_mux;
        return 1;
    case TVO_OPTION_MODE:
        *data = s->option_mode;
        return 1;
    case TVO_SERIAL_DATA:
        *data = tvo_data_read(s);
        return 1;
    case TVO_SERIAL_CONTROL:
        /* Never busy: the model finishes a byte as it takes it. */
        *data = s->nack ? STATUS_NACK : 0;
        return 1;
    }
    qemu_log_mask(LOG_UNIMP, "sgi-kona-tvo: read of 0x%x, which the model "
                  "does not answer\n", addr);
    return 0;
}

int sgi_kona_tvo_bus_write(void *opaque, uint32_t addr, uint32_t data)
{
    SGIKonaTvoState *s = opaque;

    QEMU_LOCK_GUARD(&s->lock);
    switch (addr) {
    case TVO_PIXEL_MUX:
        s->pixel_mux = data;
        return 1;
    case TVO_OPTION_MODE:
        s->option_mode = data;
        return 1;
    case TVO_SERIAL_DATA:
        tvo_data_write(s, data);
        return 1;
    case TVO_SERIAL_CONTROL:
        tvo_control_write(s, data);
        return 1;
    }
    qemu_log_mask(LOG_UNIMP, "sgi-kona-tvo: write of 0x%x to 0x%x, which "
                  "the model does not take\n", data, addr);
    return 0;
}

static void tvo_reset_hold(Object *obj, ResetType type)
{
    SGIKonaTvoState *s = SGI_KONA_TVO(obj);

    QEMU_LOCK_GUARD(&s->lock);
    tvo_stop(s);
    s->pixel_mux = s->option_mode = 0;
    s->data = s->control = s->own = s->clock = s->vector = 0;
    s->nack = false;
    s->rx = 0;
}

static void tvo_realize(DeviceState *dev, Error **errp)
{
    SGIKonaTvoState *s = SGI_KONA_TVO(dev);
    I2CSlave *slave;

    s->bus = i2c_init_bus(dev, "serial");
    slave = i2c_slave_new(TYPE_SGI_VBOB, SGI_VBOB_ADDRESS);
    object_property_add_child(OBJECT(s), "vbob", OBJECT(slave));
    if (!i2c_slave_realize_and_unref(slave, s->bus, errp)) {
        return;
    }
    s->vbob = SGI_VBOB(slave);
    qemu_mutex_init(&s->lock);
}

static void tvo_unrealize(DeviceState *dev)
{
    qemu_mutex_destroy(&SGI_KONA_TVO(dev)->lock);
}

/* A transfer in flight is not carried: the bus holds no state to resume. */
static int tvo_post_load(void *opaque, int version_id)
{
    SGIKonaTvoState *s = opaque;

    s->active = s->recv = s->dummy = s->last = false;
    return 0;
}

static const VMStateDescription vmstate_tvo = {
    .name = TYPE_SGI_KONA_TVO,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = tvo_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(pixel_mux, SGIKonaTvoState),
        VMSTATE_UINT32(option_mode, SGIKonaTvoState),
        VMSTATE_UINT8(data, SGIKonaTvoState),
        VMSTATE_UINT8(own, SGIKonaTvoState),
        VMSTATE_UINT8(clock, SGIKonaTvoState),
        VMSTATE_UINT8(vector, SGIKonaTvoState),
        VMSTATE_UINT8(control, SGIKonaTvoState),
        VMSTATE_BOOL(active, SGIKonaTvoState),
        VMSTATE_BOOL(recv, SGIKonaTvoState),
        VMSTATE_BOOL(dummy, SGIKonaTvoState),
        VMSTATE_BOOL(last, SGIKonaTvoState),
        VMSTATE_BOOL(nack, SGIKonaTvoState),
        VMSTATE_UINT8(rx, SGIKonaTvoState),
        VMSTATE_END_OF_LIST()
    },
};

static void tvo_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI DG5-2 TVO option board (030-1511)";
    dc->vmsd = &vmstate_tvo;
    dc->realize = tvo_realize;
    dc->unrealize = tvo_unrealize;
    /* A part of the pipe: only the KONA pipe creates it. */
    dc->user_creatable = false;
    rc->phases.hold = tvo_reset_hold;
}

static const TypeInfo tvo_types[] = {
    {
        .name = TYPE_SGI_KONA_TVO,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(SGIKonaTvoState),
        .class_init = tvo_class_init,
    },
};

DEFINE_TYPES(tvo_types)
