/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * The chips of the O2 analog video module and the O2Cam, as I2C slaves.
 * See docs/system/mips/sgi/hardware/mace.rst, "The analog video module".
 */
#include "qemu/osdep.h"
#include "mace-av.h"
#include "hw/core/qdev-properties.h"
#include "hw/i2c/i2c-wire.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/module.h"

#define TYPE_MACE_AV "sgi-o2av-chip"
OBJECT_DECLARE_TYPE(MACEAVChip, MACEAVClass, MACE_AV)

#define TYPE_MACE_AV_ENCODER  "sgi-o2av-encoder"
#define TYPE_MACE_AV_DECODER  "sgi-o2av-decoder"
#define TYPE_MACE_AV_CAMERA   "sgi-o2av-camera"
#define TYPE_MACE_AV_EXPANDER "sgi-o2av-expander"

/* Decoder status: not locked, and a 60 Hz field rate. */
#define DECODER_STATUS      0x1f
#define DECODER_HLCK        0x40
#define DECODER_FIDT        0x20
/* The encoder's status byte: version code 100, field counter zero. */
#define ENCODER_STATUS      0x80

struct MACEAVChip {
    I2CSlave parent_obj;
    uint8_t regs[0x80];
    uint8_t subaddress;
    bool addressing;            /* the next byte written is the subaddress */
    uint8_t signal;             /* MACEAVSignal, for the decoder */
};

struct MACEAVClass {
    I2CSlaveClass parent_class;
    uint8_t address;
    uint8_t registers;          /* 0: one latch with no subaddress */
    bool (*read_only)(uint8_t reg);
};

static bool decoder_read_only(uint8_t reg)
{
    return reg >= 0x1a;
}

static bool camera_read_only(uint8_t reg)
{
    return reg == 0x03 || reg == 0x0e || (reg >= 0x10 && reg <= 0x14);
}

static uint64_t mace_av_profile(I2CSlave *slave)
{
    MACEAVChip *s = MACE_AV(slave);

    return 1 + (MACE_AV_GET_CLASS(s)->address << 8) + s->signal;
}

static int mace_av_event(I2CSlave *slave, enum i2c_event event)
{
    MACEAVChip *s = MACE_AV(slave);

    if (event == I2C_START_SEND) {
        s->addressing = MACE_AV_GET_CLASS(s)->registers;
    }
    return 0;
}

static int mace_av_send(I2CSlave *slave, uint8_t data)
{
    MACEAVChip *s = MACE_AV(slave);
    MACEAVClass *k = MACE_AV_GET_CLASS(s);

    if (!k->registers) {
        s->regs[0] = data;
    } else if (s->addressing) {
        s->subaddress = data;
        s->addressing = false;
    } else {
        if (s->subaddress >= k->registers) {
            qemu_log_mask(LOG_UNIMP, "%s: no register 0x%02x\n",
                          object_get_typename(OBJECT(s)), s->subaddress);
        } else if (!k->read_only || !k->read_only(s->subaddress)) {
            s->regs[s->subaddress] = data;
        }
        s->subaddress++;
    }
    return 0;
}

static uint8_t mace_av_recv(I2CSlave *slave)
{
    MACEAVChip *s = MACE_AV(slave);
    MACEAVClass *k = MACE_AV_GET_CLASS(s);
    uint8_t reg = s->subaddress;

    if (!k->registers) {
        return s->regs[0];
    }
    s->subaddress++;
    return reg < k->registers ? s->regs[reg] : 0;
}

static uint8_t decoder_recv(I2CSlave *slave)
{
    MACEAVChip *s = MACE_AV(slave);

    if (s->subaddress != DECODER_STATUS) {
        return mace_av_recv(slave);
    }
    s->subaddress++;
    return s->signal == MACE_AV_NO_SIGNAL ? DECODER_HLCK :
           s->signal == MACE_AV_525 ? DECODER_FIDT : 0;
}

/* The encoder's registers are write-only. */
static uint8_t encoder_recv(I2CSlave *slave)
{
    return ENCODER_STATUS;
}

static void mace_av_reset_hold(Object *obj, ResetType type)
{
    MACEAVChip *s = MACE_AV(obj);

    memset(s->regs, 0, sizeof(s->regs));
    s->subaddress = 0;
    s->addressing = false;
}

static const VMStateDescription vmstate_mace_av = {
    .name = TYPE_MACE_AV,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj, MACEAVChip),
        VMSTATE_UINT8_ARRAY(regs, MACEAVChip, 0x80),
        VMSTATE_UINT8(subaddress, MACEAVChip),
        VMSTATE_BOOL(addressing, MACEAVChip),
        VMSTATE_END_OF_LIST()
    },
};

static const Property mace_av_properties[] = {
    DEFINE_PROP_UINT8("signal", MACEAVChip, signal, MACE_AV_NO_SIGNAL),
};

static void mace_av_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    sc->event = mace_av_event;
    sc->send = mace_av_send;
    sc->recv = mace_av_recv;
    I2C_WIRE_ENDPOINT_CLASS(oc)->untimed_profile = mace_av_profile;
    RESETTABLE_CLASS(oc)->phases.hold = mace_av_reset_hold;
    dc->vmsd = &vmstate_mace_av;
    /* Fitted by the MACE's av-module properties. */
    dc->user_creatable = false;
    device_class_set_props(dc, mace_av_properties);
}

static void encoder_class_init(ObjectClass *oc, const void *data)
{
    MACEAVClass *k = MACE_AV_CLASS(oc);

    k->address = 0x44;
    k->registers = 0x7e;
    I2C_SLAVE_CLASS(oc)->recv = encoder_recv;
}

static void decoder_class_init(ObjectClass *oc, const void *data)
{
    MACEAVClass *k = MACE_AV_CLASS(oc);

    k->address = 0x24;
    k->registers = 0x20;
    k->read_only = decoder_read_only;
    I2C_SLAVE_CLASS(oc)->recv = decoder_recv;
}

static void camera_class_init(ObjectClass *oc, const void *data)
{
    MACEAVClass *k = MACE_AV_CLASS(oc);

    k->address = 0x2b;
    k->registers = 0x16;
    k->read_only = camera_read_only;
}

static void expander_class_init(ObjectClass *oc, const void *data)
{
    MACE_AV_CLASS(oc)->address = 0x38;
}

static const TypeInfo mace_av_types[] = {
    {
        .name = TYPE_MACE_AV,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(MACEAVChip),
        .class_size = sizeof(MACEAVClass),
        .class_init = mace_av_class_init,
        .abstract = true,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_I2C_WIRE_ENDPOINT },
            { },
        },
    }, {
        .name = TYPE_MACE_AV_ENCODER,
        .parent = TYPE_MACE_AV,
        .class_init = encoder_class_init,
    }, {
        .name = TYPE_MACE_AV_DECODER,
        .parent = TYPE_MACE_AV,
        .class_init = decoder_class_init,
    }, {
        .name = TYPE_MACE_AV_CAMERA,
        .parent = TYPE_MACE_AV,
        .class_init = camera_class_init,
    }, {
        .name = TYPE_MACE_AV_EXPANDER,
        .parent = TYPE_MACE_AV,
        .class_init = expander_class_init,
    },
};

DEFINE_TYPES(mace_av_types)

static bool mace_av_add(I2CBus *bus, const char *type, MACEAVSignal signal,
                        Error **errp)
{
    MACEAVClass *k = MACE_AV_CLASS(object_class_by_name(type));
    I2CSlave *chip = i2c_slave_new(type, k->address);

    qdev_prop_set_uint8(DEVICE(chip), "signal", signal);
    return i2c_slave_realize_and_unref(chip, bus, errp);
}

bool mace_av_attach(I2CBus *bus, MACEAVSignal signal, bool camera,
                    Error **errp)
{
    return mace_av_add(bus, TYPE_MACE_AV_ENCODER, MACE_AV_NO_SIGNAL, errp) &&
           mace_av_add(bus, TYPE_MACE_AV_DECODER, signal, errp) &&
           (!camera ||
            (mace_av_add(bus, TYPE_MACE_AV_CAMERA, MACE_AV_NO_SIGNAL, errp) &&
             mace_av_add(bus, TYPE_MACE_AV_EXPANDER, MACE_AV_NO_SIGNAL,
                         errp)));
}
