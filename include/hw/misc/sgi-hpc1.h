/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_SGI_HPC1_H
#define HW_SGI_HPC1_H

#include "hw/core/qdev.h"

/* Output lines of the controller, for sysbus_connect_irq(). */
#define SGI_HPC1_OUT_SCSI_RESET    0
#define SGI_HPC1_OUT_SCSI_DMA_RUN  1
#define SGI_HPC1_OUT_ENET_RESET    2
#define SGI_HPC1_OUT_ENET_TX_RUN   3
#define SGI_HPC1_OUT_ENET_IRQ      4
#define SGI_HPC1_OUT_DSP_IRQ       5
#define SGI_HPC1_OUT_DSP_RESET     6   /* high while the DSP is held in reset */
#define SGI_HPC1_OUT_DSP_IRQA      7   /* the DSP's IRQA, high while asserted */
#define SGI_HPC1_OUT_DSP_WAKE      8   /* pulsed on host access to DSP state */
/* Pulsed by a store to a register the part lacks. */
#define SGI_HPC1_OUT_ABSENT        9

/* Make @hpc1 a pre-1.5 part: no endian register, and +0x194 counts. */
void sgi_hpc1_set_pre_1_5(DeviceState *hpc1);

/* The pre-1.5 counter's GIO clock: 33.3 MHz, or 25 MHz when @slow. */
void sgi_hpc1_set_slow_gio_clock(DeviceState *hpc1, bool slow);

/*
 * The serial EEPROM's store. The machine loads the 256 bytes of the store
 * file (byte 2n is the high byte of word n), then gives a hook that the
 * device calls for every word the guest programs, the station address
 * seeded by sgi_hpc1_set_eaddr() included.
 */
typedef void (*SGIHpc1NvramWriter)(void *opaque, unsigned word,
                                   uint16_t value);
void sgi_hpc1_load_nvram(DeviceState *hpc1, const uint8_t bytes[256]);
void sgi_hpc1_set_nvram_writer(DeviceState *hpc1, SGIHpc1NvramWriter fn,
                               void *opaque);
void sgi_hpc1_get_eaddr(DeviceState *hpc1, uint8_t mac[6]);
/* Hand the hook every word, so a store agrees with a migrated part. */
void sgi_hpc1_flush_nvram(DeviceState *hpc1);

/* The SCSI channel's DMA hook, a WD33C93DMAFunc; @hpc1 is the device. */
uint32_t sgi_hpc1_scsi_dma(void *hpc1, uint8_t *buf, uint32_t len,
                           bool to_memory);

/* A DSP core runs the program: the controller stops answering the probe. */
void sgi_hpc1_dsp_attach(DeviceState *hpc1);
/* The DSP's view of the registers, y:$ffe0 + @reg for @reg 0 to 13. */
uint32_t sgi_hpc1_dsp_reg_read(DeviceState *hpc1, unsigned reg);
void sgi_hpc1_dsp_reg_write(DeviceState *hpc1, unsigned reg, uint32_t value);
uint32_t sgi_hpc1_dsp_sram_load(DeviceState *hpc1, uint32_t word);
void sgi_hpc1_dsp_sram_store(DeviceState *hpc1, uint32_t word, uint32_t value);

#endif
