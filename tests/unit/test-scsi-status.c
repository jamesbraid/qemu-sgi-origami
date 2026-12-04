/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "scsi/constants.h"
#include <scsi/sg.h>
#include "test-scsi-status.h"

static void check(const int status[3])
{
    g_assert_cmpint(status[0], ==, 0x02);
    g_assert_cmpint(status[1], ==, 0x08);
    g_assert_cmpint(status[2], ==, 0x40);
}

static void test_constants_first(void)
{
    int status[3] = { CHECK_CONDITION, BUSY, TASK_ABORTED };

    check(status);
}

static void test_sg_first(void)
{
    int status[3];

    scsi_status_sg_first(status);
    check(status);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/scsi/status/constants-first", test_constants_first);
    g_test_add_func("/scsi/status/sg-first", test_sg_first);
    return g_test_run();
}
