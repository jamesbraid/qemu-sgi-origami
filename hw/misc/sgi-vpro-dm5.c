/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The DM5 option of a VPro board: the option port's transfers reach the
 * breakout box's slave. Ratings: vbob-hd-options.rst.
 */

#include "qemu/osdep.h"
#include "hw/i2c/i2c.h"
#include "hw/misc/sgi-vbob.h"
#include "hw/misc/sgi-vpro-dm5.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/lockable.h"
#include "qemu/module.h"
#include "qemu/thread.h"

struct SGIVproDm5State {
    DeviceState parent_obj;

    I2CBus *bus;
    SGIVbobState *vbob;
    /* The engine calls from processor threads: one transfer at a time. */
    QemuMutex lock;
    bool active;            /* a transfer is open on the bus */
    bool recv;              /* it is a read */
};

/* Called with the lock held. */
static void dm5_end(SGIVproDm5State *s)
{
    if (s->active) {
        if (s->recv) {
            i2c_nack(s->bus);
        }
        i2c_end_transfer(s->bus);
    }
    s->active = s->recv = false;
}

int sgi_vpro_dm5_start(void *opaque, uint8_t byte)
{
    SGIVproDm5State *s = opaque;
    bool nack;

    QEMU_LOCK_GUARD(&s->lock);
    dm5_end(s);
    s->recv = byte & 1;
    nack = i2c_start_transfer(s->bus, byte >> 1, s->recv);
    s->active = !nack;
    return !nack;
}

int sgi_vpro_dm5_send(void *opaque, uint8_t byte)
{
    SGIVproDm5State *s = opaque;

    QEMU_LOCK_GUARD(&s->lock);
    return s->active && !s->recv && !i2c_send(s->bus, byte);
}

int sgi_vpro_dm5_receive(void *opaque, uint8_t *byte)
{
    SGIVproDm5State *s = opaque;

    QEMU_LOCK_GUARD(&s->lock);
    if (!s->active || !s->recv) {
        return 0;
    }
    *byte = i2c_recv(s->bus);
    return 1;
}

void sgi_vpro_dm5_stop(void *opaque)
{
    SGIVproDm5State *s = opaque;

    QEMU_LOCK_GUARD(&s->lock);
    dm5_end(s);
}

static void dm5_reset_hold(Object *obj, ResetType type)
{
    SGIVproDm5State *s = SGI_VPRO_DM5(obj);

    QEMU_LOCK_GUARD(&s->lock);
    dm5_end(s);
}

static void dm5_realize(DeviceState *dev, Error **errp)
{
    SGIVproDm5State *s = SGI_VPRO_DM5(dev);
    I2CSlave *slave;

    s->bus = i2c_init_bus(dev, "option");
    slave = i2c_slave_new(TYPE_SGI_VBOB, SGI_VBOB_ADDRESS);
    object_property_add_child(OBJECT(s), "vbob", OBJECT(slave));
    if (!i2c_slave_realize_and_unref(slave, s->bus, errp)) {
        return;
    }
    s->vbob = SGI_VBOB(slave);
    qemu_mutex_init(&s->lock);
}

static void dm5_unrealize(DeviceState *dev)
{
    qemu_mutex_destroy(&SGI_VPRO_DM5(dev)->lock);
}

static void dm5_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI VPro DM5 option (video breakout box)";
    dc->realize = dm5_realize;
    dc->unrealize = dm5_unrealize;
    /* A part of the VPro board: only it creates the device. */
    dc->user_creatable = false;
    rc->phases.hold = dm5_reset_hold;
}

static const TypeInfo dm5_types[] = {
    {
        .name = TYPE_SGI_VPRO_DM5,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(SGIVproDm5State),
        .class_init = dm5_class_init,
    },
};

DEFINE_TYPES(dm5_types)
