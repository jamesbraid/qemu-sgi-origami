/* generated from devices/mace_video_in/registers.toml by defs-gen - do not
 * edit, change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 415227d027ac7e54ea2afb62c3821628b2d0fee3eb3aca903bcc16c303198da6 */
/* O2 MACE video input channel registers */
/* Names are MACE_VIDEO_IN_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_VIDEO_IN_REGS_H
#define HW_MACE_VIDEO_IN_REGS_H

#include "hw/core/registerfields.h"

REG64(MACE_VIDEO_IN_CONTROL, 0x0) /* established */
#define MACE_VIDEO_IN_CONTROL_RESET 0x0ull /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_GPIB, 9, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_CRIME_ERROR, 8, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_FIFO_OVERFLOW, 7, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_V_OVERFLOW, 6, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_H_OVERFLOW, 5, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_BUFFER, 4, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_LOST_SYNC, 3, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_DMA_DONE, 2, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, INT_VSYNC, 1, 1) /* established */
FIELD(MACE_VIDEO_IN_CONTROL, DMA_ENABLE, 0, 1) /* established */

REG64(MACE_VIDEO_IN_STATUS, 0x8) /* established */
#define MACE_VIDEO_IN_STATUS_RESET 0x0ull /* established */
FIELD(MACE_VIDEO_IN_STATUS, SYNC_PRESENT, 10, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, GPIB, 9, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, CRIME_ERROR, 8, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, FIFO_OVERFLOW, 7, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, V_OVERFLOW, 6, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, H_OVERFLOW, 5, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, BUFFER, 4, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, LOST_SYNC, 3, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, DMA_DONE, 2, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, VSYNC, 1, 1) /* established */
FIELD(MACE_VIDEO_IN_STATUS, DMA_ACTIVE, 0, 1) /* established */

REG64(MACE_VIDEO_IN_CONFIG, 0x10) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, INTERLEAVED, 16, 1) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, MEM_MODE, 14, 2) /* established */
#define MACE_VIDEO_IN_CONFIG_MEM_MODE_LINEAR 0 /* established */
#define MACE_VIDEO_IN_CONFIG_MEM_MODE_TILED 1 /* established */
#define MACE_VIDEO_IN_CONFIG_MEM_MODE_MIPMAP_512X128 2 /* established */
#define MACE_VIDEO_IN_CONFIG_MEM_MODE_MIPMAP_512X256 3 /* established */
FIELD(MACE_VIDEO_IN_CONFIG, DITHER, 13, 1) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, PIXEL_FORMAT, 10, 3) /* established */
#define MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_RGBA32 0 /* established */
#define MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_RGBA5551 1 /* established */
#define MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_YUV422_8 2 /* established */
#define MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_YUV422_10 3 /* established */
#define MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_ABGR32 4 /* established */
#define MACE_VIDEO_IN_CONFIG_PIXEL_FORMAT_YUVA4224 5 /* established */
FIELD(MACE_VIDEO_IN_CONFIG, SOF_COUNT, 6, 4) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, D1_ECC, 5, 1) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, D1_PRECISION, 4, 1) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, SOURCE, 2, 2) /* established */
#define MACE_VIDEO_IN_CONFIG_SOURCE_PRIMARY 0 /* established */
#define MACE_VIDEO_IN_CONFIG_SOURCE_SECONDARY 1 /* established */
#define MACE_VIDEO_IN_CONFIG_SOURCE_LOOPBACK_E 2 /* established */
#define MACE_VIDEO_IN_CONFIG_SOURCE_LOOPBACK_F 3 /* established */
FIELD(MACE_VIDEO_IN_CONFIG, D1_RESET, 1, 1) /* established */
FIELD(MACE_VIDEO_IN_CONFIG, CHANNEL_RESET, 0, 1) /* established */

REG64(MACE_VIDEO_IN_NEXT_DESC, 0x18) /* established */
FIELD(MACE_VIDEO_IN_NEXT_DESC, TABLE_ADDRESS, 6, 26) /* established */
FIELD(MACE_VIDEO_IN_NEXT_DESC, VALID, 2, 1) /* established */
FIELD(MACE_VIDEO_IN_NEXT_DESC, FIELD_SELECT, 0, 2) /* established */
#define MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_EITHER 0 /* established */
#define MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_ODD 2 /* established */
#define MACE_VIDEO_IN_NEXT_DESC_FIELD_SELECT_EVEN 3 /* established */

REG64(MACE_VIDEO_IN_FLD_OFFSET, 0x20) /* established */
FIELD(MACE_VIDEO_IN_FLD_OFFSET, BYTE_OFFSET, 3, 13) /* established */

REG64(MACE_VIDEO_IN_LINE_WIDTH, 0x28) /* established */
FIELD(MACE_VIDEO_IN_LINE_WIDTH, BYTES, 3, 9) /* established */

REG64(MACE_VIDEO_IN_HCLIP_ODD, 0x30) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_ODD, FILTER_MODE, 39, 2) /* established */
#define MACE_VIDEO_IN_HCLIP_ODD_FILTER_MODE_NONE 0 /* established */
#define MACE_VIDEO_IN_HCLIP_ODD_FILTER_MODE_PAL_NONSQUARE 1 /* established */
#define MACE_VIDEO_IN_HCLIP_ODD_FILTER_MODE_NTSC_NONSQUARE 2 /* established */
#define MACE_VIDEO_IN_HCLIP_ODD_FILTER_MODE_HALF 3 /* established */
FIELD(MACE_VIDEO_IN_HCLIP_ODD, SCALE_ON, 38, 1) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_ODD, SCALE_RATIO, 30, 8) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_ODD, FILT_COUNT, 20, 10) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_ODD, END, 10, 10) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_ODD, START, 0, 10) /* established */

REG64(MACE_VIDEO_IN_VCLIP_ODD, 0x38) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_ODD, SCALE_ON, 38, 1) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_ODD, SCALE_RATIO, 30, 8) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_ODD, END, 20, 10) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_ODD, BLANK_END, 10, 10) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_ODD, START, 0, 10) /* established */

REG64(MACE_VIDEO_IN_ALPHA_ODD, 0x40) /* inferred */

REG64(MACE_VIDEO_IN_HCLIP_EVEN, 0x48) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_EVEN, FILTER_MODE, 39, 2) /* established */
#define MACE_VIDEO_IN_HCLIP_EVEN_FILTER_MODE_NONE 0 /* established */
#define MACE_VIDEO_IN_HCLIP_EVEN_FILTER_MODE_PAL_NONSQUARE 1 /* established */
#define MACE_VIDEO_IN_HCLIP_EVEN_FILTER_MODE_NTSC_NONSQUARE 2 /* established */
#define MACE_VIDEO_IN_HCLIP_EVEN_FILTER_MODE_HALF 3 /* established */
FIELD(MACE_VIDEO_IN_HCLIP_EVEN, SCALE_ON, 38, 1) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_EVEN, SCALE_RATIO, 30, 8) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_EVEN, FILT_COUNT, 20, 10) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_EVEN, END, 10, 10) /* established */
FIELD(MACE_VIDEO_IN_HCLIP_EVEN, START, 0, 10) /* established */

REG64(MACE_VIDEO_IN_VCLIP_EVEN, 0x50) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_EVEN, SCALE_ON, 38, 1) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_EVEN, SCALE_RATIO, 30, 8) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_EVEN, END, 20, 10) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_EVEN, BLANK_END, 10, 10) /* established */
FIELD(MACE_VIDEO_IN_VCLIP_EVEN, START, 0, 10) /* established */

REG64(MACE_VIDEO_IN_ALPHA_EVEN, 0x58) /* inferred */

REG64(MACE_VIDEO_IN_DMA_DESC, 0x80) /* established */
#define MACE_VIDEO_IN_DMA_DESC_COUNT 8
#define MACE_VIDEO_IN_DMA_DESC_STRIDE 0x8

#define MACE_VIDEO_IN_BASE 0x1f100000u /* established */
#define MACE_VIDEO_IN_VIN2_BASE 0x1f180000u /* established */

#endif /* HW_MACE_VIDEO_IN_REGS_H */
