/* generated from devices/mace_video_out/registers.toml by defs-gen - do not
 * edit, change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 a7f46cf5adda47f70fa717cabb6f6bd307985222fd278c9b05cc69d86016d07e */
/* O2 MACE video output channel and chip-level configuration */
/* Names are MACE_VIDEO_OUT_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_VIDEO_OUT_REGS_H
#define HW_MACE_VIDEO_OUT_REGS_H

#include "hw/core/registerfields.h"

REG64(MACE_VIDEO_OUT_CONTROL, 0x0) /* established */
#define MACE_VIDEO_OUT_CONTROL_RESET 0x0ull /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, INT_CRIME_ERROR, 8, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, INT_FIFO_UNDERFLOW, 7, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, INT_BUFFER, 4, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, INT_GENLOCK_LOST, 3, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, INT_DMA_DONE, 2, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, INT_VSYNC, 1, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONTROL, DMA_ENABLE, 0, 1) /* established */

REG64(MACE_VIDEO_OUT_STATUS, 0x8) /* established */
#define MACE_VIDEO_OUT_STATUS_RESET 0x0ull /* established */
FIELD(MACE_VIDEO_OUT_STATUS, CRIME_ERROR, 8, 1) /* established */
FIELD(MACE_VIDEO_OUT_STATUS, FIFO_UNDERFLOW, 7, 1) /* established */
FIELD(MACE_VIDEO_OUT_STATUS, BUFFER, 4, 1) /* established */
FIELD(MACE_VIDEO_OUT_STATUS, LOST_SYNC, 3, 1) /* established */
FIELD(MACE_VIDEO_OUT_STATUS, DMA_DONE, 2, 1) /* established */
FIELD(MACE_VIDEO_OUT_STATUS, VSYNC, 1, 1) /* established */
FIELD(MACE_VIDEO_OUT_STATUS, DMA_ACTIVE, 0, 1) /* established */

REG64(MACE_VIDEO_OUT_CONFIG, 0x10) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, SOF_COUNT_EVEN, 22, 4) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, MEM_MODE, 21, 1) /* established */
#define MACE_VIDEO_OUT_CONFIG_MEM_MODE_LINEAR 0 /* established */
#define MACE_VIDEO_OUT_CONFIG_MEM_MODE_TILED 1 /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, INTERLEAVED, 20, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, CLAMPING, 18, 2) /* established */
#define MACE_VIDEO_OUT_CONFIG_CLAMPING_NONE 0 /* established */
#define MACE_VIDEO_OUT_CONFIG_CLAMPING_EXTENDED 1 /* established */
#define MACE_VIDEO_OUT_CONFIG_CLAMPING_LEGAL 2 /* established */
#define MACE_VIDEO_OUT_CONFIG_CLAMPING_SPECIAL_EXPANSION 3 /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, NOTCH_FILTER, 17, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, PIXEL_FORMAT, 14, 3) /* established */
#define MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_RGBA32 0 /* established */
#define MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_RGBA5551 1 /* established */
#define MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUV422_8 2 /* established */
#define MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUV422_10 3 /* established */
#define MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_ABGR32 4 /* established */
#define MACE_VIDEO_OUT_CONFIG_PIXEL_FORMAT_YUVA4224 5 /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, SOF_COUNT_ODD, 10, 4) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, GENLOCK_ECC, 9, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, GENLOCK_PRECISION, 8, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, GENLOCK_SOURCE, 6, 2) /* established */
#define MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_NONE 0 /* established */
#define MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_EXTERNAL 1 /* established */
#define MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_PORT_AB 2 /* established */
#define MACE_VIDEO_OUT_CONFIG_GENLOCK_SOURCE_PORT_CD 3 /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, GENLOCK_RESET, 5, 1) /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, PORT_F_SOURCE, 3, 2) /* established */
#define MACE_VIDEO_OUT_CONFIG_PORT_F_SOURCE_DISABLED 0 /* established */
/* established */
#define MACE_VIDEO_OUT_CONFIG_PORT_F_SOURCE_GENLOCK_PASSTHROUGH 1
#define MACE_VIDEO_OUT_CONFIG_PORT_F_SOURCE_YUV 2 /* established */
#define MACE_VIDEO_OUT_CONFIG_PORT_F_SOURCE_ALPHA 3 /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, PORT_E_SOURCE, 1, 2) /* established */
#define MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_DISABLED 0 /* established */
/* established */
#define MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_GENLOCK_PASSTHROUGH 1
#define MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_YUV 2 /* established */
#define MACE_VIDEO_OUT_CONFIG_PORT_E_SOURCE_ALPHA 3 /* established */
FIELD(MACE_VIDEO_OUT_CONFIG, CHANNEL_ENABLE, 0, 1) /* established */

REG64(MACE_VIDEO_OUT_NEXT_DESC, 0x18) /* established */
FIELD(MACE_VIDEO_OUT_NEXT_DESC, TABLE_ADDRESS, 6, 26) /* established */
FIELD(MACE_VIDEO_OUT_NEXT_DESC, VALID, 2, 1) /* established */
FIELD(MACE_VIDEO_OUT_NEXT_DESC, BIT1, 1, 1) /* established */
FIELD(MACE_VIDEO_OUT_NEXT_DESC, FIELD_TO_SEND, 0, 1) /* established */
#define MACE_VIDEO_OUT_NEXT_DESC_FIELD_TO_SEND_ODD 0 /* established */
#define MACE_VIDEO_OUT_NEXT_DESC_FIELD_TO_SEND_EVEN 1 /* established */

REG64(MACE_VIDEO_OUT_FLD_OFFSET, 0x20) /* established */
FIELD(MACE_VIDEO_OUT_FLD_OFFSET, BYTE_OFFSET, 3, 13) /* established */

REG64(MACE_VIDEO_OUT_FIELD_SIZE, 0x28) /* established */
FIELD(MACE_VIDEO_OUT_FIELD_SIZE, LINES, 12, 10) /* established */
FIELD(MACE_VIDEO_OUT_FIELD_SIZE, BYTES, 3, 9) /* established */

REG64(MACE_VIDEO_OUT_HPAD_ODD, 0x30) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_ODD, FILTER_MODE, 40, 2) /* established */
#define MACE_VIDEO_OUT_HPAD_ODD_FILTER_MODE_NONE 0 /* established */
#define MACE_VIDEO_OUT_HPAD_ODD_FILTER_MODE_PAL_11_12 1 /* established */
#define MACE_VIDEO_OUT_HPAD_ODD_FILTER_MODE_NTSC_11_10 2 /* established */
#define MACE_VIDEO_OUT_HPAD_ODD_FILTER_MODE_DOUBLE_WIDTH 3 /* established */
FIELD(MACE_VIDEO_OUT_HPAD_ODD, FILTER_COUNT, 30, 10) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_ODD, EAV_IMAGE, 20, 10) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_ODD, EAV_EAV, 10, 10) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_ODD, EAV_SAV, 0, 10) /* established */

REG64(MACE_VIDEO_OUT_VPAD_ODD, 0x38) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_ODD, IMAGE_START, 30, 10) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_ODD, FIELD_END, 20, 10) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_ODD, TRAILING_BLANK_START, 10, 10) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_ODD, LEADING_BLANK_END, 0, 10) /* established */

REG64(MACE_VIDEO_OUT_HPAD_EVEN, 0x40) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_EVEN, FILTER_MODE, 40, 2) /* established */
#define MACE_VIDEO_OUT_HPAD_EVEN_FILTER_MODE_NONE 0 /* established */
#define MACE_VIDEO_OUT_HPAD_EVEN_FILTER_MODE_PAL_11_12 1 /* established */
#define MACE_VIDEO_OUT_HPAD_EVEN_FILTER_MODE_NTSC_11_10 2 /* established */
#define MACE_VIDEO_OUT_HPAD_EVEN_FILTER_MODE_DOUBLE_WIDTH 3 /* established */
FIELD(MACE_VIDEO_OUT_HPAD_EVEN, FILTER_COUNT, 30, 10) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_EVEN, EAV_IMAGE, 20, 10) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_EVEN, EAV_EAV, 10, 10) /* established */
FIELD(MACE_VIDEO_OUT_HPAD_EVEN, EAV_SAV, 0, 10) /* established */

REG64(MACE_VIDEO_OUT_VPAD_EVEN, 0x48) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_EVEN, IMAGE_START, 30, 10) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_EVEN, FIELD_END, 20, 10) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_EVEN, TRAILING_BLANK_START, 10, 10) /* established */
FIELD(MACE_VIDEO_OUT_VPAD_EVEN, LEADING_BLANK_END, 0, 10) /* established */

REG64(MACE_VIDEO_OUT_GEN_DLY, 0x50) /* established */

/* established; name source: public (MACE I/O ASIC Specification, chip revision
 * 2.0, table 23 (VHW_CFG)) */
REG64(MACE_VIDEO_OUT_VHW_CFG, 0x58)
FIELD(MACE_VIDEO_OUT_VHW_CFG, REVISION, 32, 4) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, SOF_COUNT_EVEN, 19, 4) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, GPIBO, 18, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, SOF_COUNT_ODD, 14, 4) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, GBE_FRAMELOCK_D1_ECC, 13, 1) /* established */
/* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, GBE_FRAMELOCK_D1_PRECISION, 12, 1)
FIELD(MACE_VIDEO_OUT_VHW_CFG, GBE_FRAMELOCK_D1_SOURCE, 10, 2) /* established */
/* established */
#define MACE_VIDEO_OUT_VHW_CFG_GBE_FRAMELOCK_D1_SOURCE_OUTPUT_EF 0
/* established */
#define MACE_VIDEO_OUT_VHW_CFG_GBE_FRAMELOCK_D1_SOURCE_EXTERNAL 1
/* established */
#define MACE_VIDEO_OUT_VHW_CFG_GBE_FRAMELOCK_D1_SOURCE_PORT_AB 2
/* established */
#define MACE_VIDEO_OUT_VHW_CFG_GBE_FRAMELOCK_D1_SOURCE_PORT_CD 3
FIELD(MACE_VIDEO_OUT_VHW_CFG, GBE_FRAMELOCK_RESET, 9, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, AUDIO_SYNC_D1_ECC, 8, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, AUDIO_SYNC_D1_PRECISION, 7, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, AUDIO_SYNC_D1_SOURCE, 5, 2) /* established */
#define MACE_VIDEO_OUT_VHW_CFG_AUDIO_SYNC_D1_SOURCE_NONE 0 /* established */
#define MACE_VIDEO_OUT_VHW_CFG_AUDIO_SYNC_D1_SOURCE_EXTERNAL 1 /* established */
#define MACE_VIDEO_OUT_VHW_CFG_AUDIO_SYNC_D1_SOURCE_PORT_AB 2 /* established */
#define MACE_VIDEO_OUT_VHW_CFG_AUDIO_SYNC_D1_SOURCE_PORT_CD 3 /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, AUDIO_SYNC_RESET, 4, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, PORT_CD_SELECT, 3, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, PORT_CD_RESET, 2, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, PORT_AB_SELECT, 1, 1) /* established */
FIELD(MACE_VIDEO_OUT_VHW_CFG, PORT_AB_RESET, 0, 1) /* established */

REG64(MACE_VIDEO_OUT_DMA_DESC, 0x80) /* established */
#define MACE_VIDEO_OUT_DMA_DESC_COUNT 8
#define MACE_VIDEO_OUT_DMA_DESC_STRIDE 0x8

#define MACE_VIDEO_OUT_BASE 0x1f200000u /* established */

#endif /* HW_MACE_VIDEO_OUT_REGS_H */
