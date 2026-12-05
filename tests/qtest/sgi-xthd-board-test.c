/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * QTest for the XT-HDIO HD I/O board: the model has no such board, so an
 * Onyx2 refuses it by name instead of starting without one. See
 * docs/system/mips/sgi/hardware/xt-hdio.rst.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-launch.h"

static void test_not_modelled(void)
{
    const char *const args[] = {
        qtest_qemu_binary(NULL), "-M", "onyx2", "-display", "none",
        "-accel", "qtest", "-qmp", "stdio",
        "-device", "sgi-xt-hdio,slot=io2", NULL,
    };

    assert_launch_rejected(args, "'sgi-xt-hdio' is not a valid device model "
                           "name");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sgi-xthd-board/not-modelled", test_not_modelled);
    return g_test_run();
}
