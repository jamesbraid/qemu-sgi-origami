/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_SGI_HPC1_H
#define HW_SGI_HPC1_H

/* Output lines of the controller, for sysbus_connect_irq(). */
#define SGI_HPC1_OUT_SCSI_RESET    0
#define SGI_HPC1_OUT_SCSI_DMA_RUN  1

/* The SCSI channel's DMA hook, a WD33C93DMAFunc; @hpc1 is the device. */
uint32_t sgi_hpc1_scsi_dma(void *hpc1, uint8_t *buf, uint32_t len,
                           bool to_memory);

#endif
