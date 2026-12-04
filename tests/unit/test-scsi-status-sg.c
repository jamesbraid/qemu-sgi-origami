/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include <scsi/sg.h>
#include "scsi/constants.h"
#include "test-scsi-status.h"

void scsi_status_sg_first(int status[3])
{
    status[0] = CHECK_CONDITION;
    status[1] = BUSY;
    status[2] = TASK_ABORTED;
}
