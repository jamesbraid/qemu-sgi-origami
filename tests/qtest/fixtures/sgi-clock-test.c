/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Qtests set the vCPU CPU time; they cannot burn a known amount of it. */
#include "qemu/osdep.h"
#include "hw/core/qdev.h"
#include "hw/mips/sgi/sgi-clock.h"
#include "qapi/visitor.h"
#include "qemu/module.h"
#include "system/qtest.h"

#define TYPE_SGI_CLOCK_TEST "sgi-clock-test-fixture"

/* A lower value than before stops the clock; it does not go back. */
static void sgi_clock_test_set(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    int64_t value;

    if (!qtest_driver()) {
        error_setg(errp, "the clock fixture requires a qtest server");
        return;
    }
    if (visit_type_int(v, name, &value, errp)) {
        sgi_clock_set_test_cpu_ns(value);
    }
}

static void sgi_clock_test_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->desc = "Test fixture that sets the vCPU CPU time of the SGI clock";
    object_class_property_add(oc, "cpu-time-ns", "int", NULL, NULL,
                              sgi_clock_test_set, NULL, NULL);
}

static const TypeInfo sgi_clock_test_type = {
    .name = TYPE_SGI_CLOCK_TEST,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(DeviceState),
    .class_init = sgi_clock_test_class_init,
};

static void sgi_clock_test_register_types(void)
{
    type_register_static(&sgi_clock_test_type);
}

type_init(sgi_clock_test_register_types)
