/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef TEST_SCSI_STATUS_H
#define TEST_SCSI_STATUS_H

/*
 * CHECK_CONDITION, BUSY and TASK_ABORTED as a file that includes <scsi/sg.h>
 * before scsi/constants.h sees them.
 */
void scsi_status_sg_first(int status[3]);

#endif
