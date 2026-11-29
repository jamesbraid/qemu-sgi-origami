/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * sgi-chip-release-fixture: realize one SGI chip that embeds child devices
 * and release it again while the machine lives on, the way a builder drops
 * a chip it has already brought up (tests/qtest/ioc3-release-fixture.c does
 * the same for an IOC3).
 *
 * -M none refuses to hot-plug onto its main system bus, so no QMP command
 * can release these chips. This fixture does it from its own realize():
 * build the chip chosen by the "kind" property, unparent it, drain the RCU
 * callbacks that finish every bus removal, and fail the realize if the
 * system bus kept any child the chip put there.
 */

#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/misc/sgi-bedrock.h"
#include "hw/misc/sgi-hub.h"
#include "hw/pci-host/sgi-xbridge.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/rcu.h"
#include "qom/object.h"

#define TYPE_SGI_CHIP_RELEASE_FIXTURE "sgi-chip-release-fixture"
OBJECT_DECLARE_SIMPLE_TYPE(SGIChipReleaseFixtureState,
                           SGI_CHIP_RELEASE_FIXTURE)

struct SGIChipReleaseFixtureState {
    SysBusDevice parent_obj;

    char *kind;
    MemoryRegion space;
    MemoryRegion view;
};

static DeviceState *build_bedrock(SGIChipReleaseFixtureState *s, Error **errp)
{
    DeviceState *chip = qdev_new(TYPE_SGI_BEDROCK);

    object_property_add_child(OBJECT(s), "chip", OBJECT(chip));
    qdev_prop_set_uint8(chip, "revision", 2);
    if (!object_property_set_link(OBJECT(chip), "dma-memory",
                                  OBJECT(&s->space), errp)) {
        return NULL;
    }
    return chip;
}

static DeviceState *build_xbridge(SGIChipReleaseFixtureState *s, Error **errp)
{
    DeviceState *chip = qdev_new(TYPE_SGI_XBRIDGE);

    object_property_add_child(OBJECT(s), "chip", OBJECT(chip));
    qdev_prop_set_uint8(chip, "host-port", 0xa);
    if (!object_property_set_link(OBJECT(chip), "fabric", OBJECT(&s->space),
                                  errp)) {
        return NULL;
    }
    return chip;
}

static DeviceState *build_hub(SGIChipReleaseFixtureState *s, Error **errp)
{
    DeviceState *chip = qdev_new(TYPE_SGI_HUB);
    SGIHubState *hub = SGI_HUB(chip);

    object_property_add_child(OBJECT(s), "chip", OBJECT(chip));
    sgi_hub_set_net_peers(hub, &hub, 1);
    qdev_prop_set_uint32(chip, "xio-widget-shift", SGI_HUB_XIO_WIDGET_SHIFT);
    qdev_prop_set_uint32(chip, "claim-node-shift", 32);
    qdev_prop_set_uint32(chip, "claim-space-shift", 48);
    qdev_prop_set_uint32(chip, "population",
                         SGI_HUB_POPULATION_I2C_CONTROLLER);
    qdev_prop_set_uint32(chip, "i2c-nvram-pages", 0);
    qdev_prop_set_bit(chip, "junk-uart", true);
    if (!object_property_set_link(OBJECT(chip), "xio", OBJECT(&s->space),
                                  errp) ||
        !object_property_set_link(OBJECT(chip), "claim-target",
                                  OBJECT(&s->space), errp) ||
        !object_property_set_link(OBJECT(chip), "claim-view0",
                                  OBJECT(&s->view), errp) ||
        !object_property_set_link(OBJECT(chip), "claim-device-view",
                                  OBJECT(&s->view), errp)) {
        return NULL;
    }
    return chip;
}

static void chip_release_fixture_realize(DeviceState *dev, Error **errp)
{
    SGIChipReleaseFixtureState *s = SGI_CHIP_RELEASE_FIXTURE(dev);
    BusState *sysbus = BUS(sysbus_get_default());
    int before = sysbus->num_children;
    DeviceState *chip;

    memory_region_init(&s->space, OBJECT(s), "sgi-chip-release-fixture.space",
                       UINT64_MAX);
    memory_region_init(&s->view, OBJECT(s), "sgi-chip-release-fixture.view",
                       UINT64_MAX);
    if (!g_strcmp0(s->kind, "bedrock")) {
        chip = build_bedrock(s, errp);
    } else if (!g_strcmp0(s->kind, "xbridge")) {
        chip = build_xbridge(s, errp);
    } else if (!g_strcmp0(s->kind, "hub")) {
        chip = build_hub(s, errp);
    } else {
        error_setg(errp, "kind must be bedrock, xbridge or hub");
        return;
    }
    if (!chip || !sysbus_realize_and_unref(SYS_BUS_DEVICE(chip), errp)) {
        return;
    }

    object_unparent(OBJECT(chip));
    drain_call_rcu();

    /* A child still on the bus belongs to storage the chip has freed. */
    if (sysbus->num_children != before) {
        error_setg(errp, "%s left %d children on the system bus", s->kind,
                   sysbus->num_children - before);
    }
}

/* Test-only harness state, not guest-visible. */
static const VMStateDescription vmstate_chip_release_fixture = {
    .name = TYPE_SGI_CHIP_RELEASE_FIXTURE,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_END_OF_LIST()
    },
};

static const Property chip_release_fixture_properties[] = {
    DEFINE_PROP_STRING("kind", SGIChipReleaseFixtureState, kind),
};

static void chip_release_fixture_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->desc = "SGI chip release test fixture";
    dc->realize = chip_release_fixture_realize;
    dc->vmsd = &vmstate_chip_release_fixture;
    device_class_set_props(dc, chip_release_fixture_properties);
    dc->user_creatable = true;
}

static const TypeInfo chip_release_fixture_types[] = {
    {
        .name = TYPE_SGI_CHIP_RELEASE_FIXTURE,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(SGIChipReleaseFixtureState),
        .class_init = chip_release_fixture_class_init,
    },
};

DEFINE_TYPES(chip_release_fixture_types)
