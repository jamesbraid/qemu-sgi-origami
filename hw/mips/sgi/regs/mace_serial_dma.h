/* generated from devices/mace_serial_dma/registers.toml by defs-gen - do not
 * edit, change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 19300f7ae4fa68e9d96bd9e29c17f5c211eaf7e783a9e5c89cb693d82aa408b4 */
/* O2 MACE serial port DMA channels: channel control, ring pointers and depth */
/* Names are MACE_SERIAL_DMA_*; name source: ours (A register carries
 * name_source public when its own name is the spelling a public document
 * prints: the NetBSD sgimips MACE headers, the Linux ip32 mace.h, the Linux
 * rtc-ds1685 header or a specification register name. Field, enum and constant
 * names are our descriptive spellings, from the specification text unless an
 * item says otherwise.). */
#ifndef HW_MACE_SERIAL_DMA_REGS_H
#define HW_MACE_SERIAL_DMA_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: ours (Descriptive spelling of the specification
 * titles S1 TX Control, S1 RX Control, S2 TX Control and S2 RX Control (table
 * 52)) */
REG64(MACE_SERIAL_DMA_CHANNEL_CONTROL, 0x0)
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_COUNT 2
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_STRIDE 0x20
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_RESET 0x400ull /* established */
FIELD(MACE_SERIAL_DMA_CHANNEL_CONTROL, CHANNEL_RESET, 10, 1) /* established */
FIELD(MACE_SERIAL_DMA_CHANNEL_CONTROL, DMA_ENABLE, 9, 1) /* established */
FIELD(MACE_SERIAL_DMA_CHANNEL_CONTROL, THRESHOLD, 5, 3) /* established */
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_OFF 0 /* established */
/* established */
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_DEPTH_QUARTER 1
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_DEPTH_HALF 2 /* established */
/* established */
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_DEPTH_THREE_QUARTER 3
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_EMPTY 4 /* established */
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_NOT_EMPTY 5 /* established */
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_FULL 6 /* established */
#define MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_NOT_FULL 7 /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * titles S1 TX Read Pointer to S2 RX Read Pointer (table 52)) */
REG64(MACE_SERIAL_DMA_CHANNEL_READ_PTR, 0x8)
#define MACE_SERIAL_DMA_CHANNEL_READ_PTR_COUNT 2
#define MACE_SERIAL_DMA_CHANNEL_READ_PTR_STRIDE 0x20
#define MACE_SERIAL_DMA_CHANNEL_READ_PTR_RESET 0x0ull /* established */
FIELD(MACE_SERIAL_DMA_CHANNEL_READ_PTR, BLOCK_INDEX, 5, 7) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * titles S1 TX Write Pointer to S2 RX Write Pointer (table 52)) */
REG64(MACE_SERIAL_DMA_CHANNEL_WRITE_PTR, 0x10)
#define MACE_SERIAL_DMA_CHANNEL_WRITE_PTR_COUNT 2
#define MACE_SERIAL_DMA_CHANNEL_WRITE_PTR_STRIDE 0x20
#define MACE_SERIAL_DMA_CHANNEL_WRITE_PTR_RESET 0x0ull /* established */
FIELD(MACE_SERIAL_DMA_CHANNEL_WRITE_PTR, BLOCK_INDEX, 5, 7) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * titles S1 TX Ring Depth to S2 RX Ring Depth (table 52)) */
REG64(MACE_SERIAL_DMA_CHANNEL_DEPTH, 0x18)
#define MACE_SERIAL_DMA_CHANNEL_DEPTH_COUNT 2
#define MACE_SERIAL_DMA_CHANNEL_DEPTH_STRIDE 0x20
#define MACE_SERIAL_DMA_CHANNEL_DEPTH_RESET 0x0ull /* established */
FIELD(MACE_SERIAL_DMA_CHANNEL_DEPTH, BLOCKS, 5, 7) /* established */

#define MACE_SERIAL_DMA_BASE 0x1f318000u /* established */
#define MACE_SERIAL_DMA_PORT2_BASE 0x1f31c000u /* established */
#define MACE_SERIAL_DMA_RING_BASE_ALIGN 0x8000u /* established */
#define MACE_SERIAL_DMA_RING_BYTES 0x1000u /* established */

#endif /* HW_MACE_SERIAL_DMA_REGS_H */
