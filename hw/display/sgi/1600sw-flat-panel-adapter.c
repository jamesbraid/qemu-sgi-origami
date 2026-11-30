/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI O2 1600SW flat-panel adapter on GBE's I2C bus; the page
 * hardware/1600sw-flat-panel-adapter.rst rates every fact.
 */
#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/i2c/i2c.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "qom/object.h"

#define TYPE_SGI_O2_1600SW_FLAT_PANEL_ADAPTER "sgi-o2-1600sw-flat-panel-adapter"
#define TYPE_SGI_O2_FLATPANEL_BACKLIGHT "sgi-o2-flatpanel-backlight"
OBJECT_DECLARE_SIMPLE_TYPE(SGIO2FlatPanelState,
                           SGI_O2_1600SW_FLAT_PANEL_ADAPTER)

/* 7-bit forms of the guest's 8-bit addresses 0x70 and 0x50. */
#define PORT_ADDRESS 0x38
#define BACKLIGHT_ADDRESS 0x28
/* Bits 7:5 of a read are the panel id, 5 for a 1600SW; 4:0 are latched. */
#define PORT_ID 0xa0
#define PORT_LATCH 0x1f

struct SGIO2FlatPanelState {
    I2CSlave parent_obj;
    bool backlight;
    uint8_t port;
};

static int port_send(I2CSlave *i2c, uint8_t data)
{
    SGI_O2_1600SW_FLAT_PANEL_ADAPTER(i2c)->port = data & PORT_LATCH;
    return 0;
}

static uint8_t port_recv(I2CSlave *i2c)
{
    return PORT_ID | SGI_O2_1600SW_FLAT_PANEL_ADAPTER(i2c)->port;
}

static void port_reset_hold(Object *obj, ResetType type)
{
    SGI_O2_1600SW_FLAT_PANEL_ADAPTER(obj)->port = 0;
}

static void port_realize(DeviceState *dev, Error **errp)
{
    SGIO2FlatPanelState *s = SGI_O2_1600SW_FLAT_PANEL_ADAPTER(dev);
    I2CSlave *i2c = I2C_SLAVE(dev);

    if (i2c->address != PORT_ADDRESS) {
        error_setg(errp, "address must be 0x%x", PORT_ADDRESS);
        return;
    }
    if (s->backlight) {
        i2c_slave_create_simple(I2C_BUS(qdev_get_parent_bus(dev)),
                                TYPE_SGI_O2_FLATPANEL_BACKLIGHT,
                                BACKLIGHT_ADDRESS);
    }
}

static void port_init(Object *obj)
{
    I2C_SLAVE(obj)->address = PORT_ADDRESS;
}

static const Property port_properties[] = {
    DEFINE_PROP_BOOL("backlight", SGIO2FlatPanelState, backlight, true),
};

static const VMStateDescription vmstate_port = {
    .name = TYPE_SGI_O2_1600SW_FLAT_PANEL_ADAPTER,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj, SGIO2FlatPanelState),
        VMSTATE_UINT8(port, SGIO2FlatPanelState),
        VMSTATE_END_OF_LIST()
    }
};

static void port_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI O2 1600SW flat-panel adapter";
    dc->realize = port_realize;
    dc->vmsd = &vmstate_port;
    rc->phases.hold = port_reset_hold;
    device_class_set_props(dc, port_properties);
    sc->send = port_send;
    sc->recv = port_recv;
}

/* The backlight potentiometer stub takes instruction bytes and keeps none. */
static int backlight_send(I2CSlave *i2c, uint8_t data)
{
    return 0;
}

static uint8_t backlight_recv(I2CSlave *i2c)
{
    return 0xff;
}

static void backlight_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    dc->desc = "SGI O2 1600SW backlight potentiometer stub";
    dc->user_creatable = false;
    sc->send = backlight_send;
    sc->recv = backlight_recv;
}

static const TypeInfo flatpanel_types[] = {
    {
        .name = TYPE_SGI_O2_1600SW_FLAT_PANEL_ADAPTER,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(SGIO2FlatPanelState),
        .instance_init = port_init,
        .class_init = port_class_init,
    }, {
        .name = TYPE_SGI_O2_FLATPANEL_BACKLIGHT,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(I2CSlave),
        .class_init = backlight_class_init,
    },
};

DEFINE_TYPES(flatpanel_types)
