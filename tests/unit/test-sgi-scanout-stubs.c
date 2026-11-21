/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What the scanout test links hw/display/sgi/scanout.c without: the qdev
 * pin and the test tap.
 */
#include "qemu/osdep.h"
#include "hw/core/qdev.h"
#include "hw/display/sgi/scanout.h"

/* A head without a device has no vsync pin; a test points one at a counter. */
/* The names a head with a device asked for its vsync pin, for the test. */
extern GPtrArray *test_pin_names;

void qdev_init_gpio_out_named(DeviceState *dev, qemu_irq *pins,
                              const char *name, int n)
{
    g_ptr_array_add(test_pin_names, g_strdup(name));
    pins[0] = NULL;
}

void sgi_scanout_test_tap_init(SGIScanout *s, uint32_t head)
{
}

void sgi_scanout_test_tap_cleanup(SGIScanout *s)
{
}
