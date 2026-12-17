/* generated from devices/gbe/registers.toml by defs-gen - do not edit, change
 * the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 85b085ae83bf6b0342cf4d016b7b338a34e29e78f28b4ea6ccfd364135967f5a */
/* O2 GBE display back end register words */
/* Names are GBE_*; name source: ours. */
#ifndef HW_GBE_REGS_H
#define HW_GBE_REGS_H

#include "hw/core/registerfields.h"

REG32(GBE_CTRLSTAT, 0x0) /* established */
FIELD(GBE_CTRLSTAT, PCLK_SELECT, 28, 2) /* established */
#define GBE_CTRLSTAT_PCLK_SELECT_EXTERNAL 0 /* established */
#define GBE_CTRLSTAT_PCLK_SELECT_DIFFERENTIAL 1 /* established */
#define GBE_CTRLSTAT_PCLK_SELECT_INTERNAL 3 /* established */
FIELD(GBE_CTRLSTAT, CSYNC_POLARITY, 27, 1) /* established */
FIELD(GBE_CTRLSTAT, HALF_PHASE, 26, 1) /* established */
FIELD(GBE_CTRLSTAT, IO9_OE_N, 25, 1) /* established */
FIELD(GBE_CTRLSTAT, IO9_DATA, 24, 1) /* established */
FIELD(GBE_CTRLSTAT, IO8_OE_N, 23, 1) /* established */
FIELD(GBE_CTRLSTAT, IO8_DATA, 22, 1) /* established */
FIELD(GBE_CTRLSTAT, IO7_OE_N, 21, 1) /* established */
FIELD(GBE_CTRLSTAT, IO7_DATA, 20, 1) /* established */
FIELD(GBE_CTRLSTAT, IO6_OE_N, 19, 1) /* established */
FIELD(GBE_CTRLSTAT, IO6_DATA, 18, 1) /* established */
FIELD(GBE_CTRLSTAT, IO5_OE_N, 17, 1) /* established */
FIELD(GBE_CTRLSTAT, IO5_DATA, 16, 1) /* established */
FIELD(GBE_CTRLSTAT, IO4_OE_N, 15, 1) /* established */
FIELD(GBE_CTRLSTAT, IO4_DATA, 14, 1) /* established */
FIELD(GBE_CTRLSTAT, IO3_OE_N, 13, 1) /* established */
FIELD(GBE_CTRLSTAT, IO3_DATA, 12, 1) /* established */
FIELD(GBE_CTRLSTAT, IO2_OE_N, 11, 1) /* established */
FIELD(GBE_CTRLSTAT, IO2_DATA, 10, 1) /* established */
FIELD(GBE_CTRLSTAT, IO1_OE_N, 9, 1) /* established */
FIELD(GBE_CTRLSTAT, IO1_DATA, 8, 1) /* established */
FIELD(GBE_CTRLSTAT, IO0_OE_N, 7, 1) /* established */
FIELD(GBE_CTRLSTAT, IO0_DATA, 6, 1) /* established */
FIELD(GBE_CTRLSTAT, MONITOR_SENSE, 4, 1) /* established */
FIELD(GBE_CTRLSTAT, CHIP_REV, 0, 4) /* established */

REG32(GBE_DOTCLOCK, 0x4) /* established */
FIELD(GBE_DOTCLOCK, TEST, 24, 2) /* established */
FIELD(GBE_DOTCLOCK, OUT_OF_LOCK, 23, 1) /* established */
FIELD(GBE_DOTCLOCK, OUT_OF_RANGE, 22, 1) /* established */
FIELD(GBE_DOTCLOCK, RUN, 20, 1) /* established */
FIELD(GBE_DOTCLOCK, P, 14, 2) /* established */
FIELD(GBE_DOTCLOCK, N_MINUS_1, 8, 6) /* established */
FIELD(GBE_DOTCLOCK, M_MINUS_1, 0, 8) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_I2C, 0x8)
FIELD(GBE_I2C, SDC, 1, 1) /* established */
FIELD(GBE_I2C, SDA, 0, 1) /* established */

REG32(GBE_SYSCLK, 0xc) /* established */
FIELD(GBE_SYSCLK, DIVIDER, 12, 3) /* established */
FIELD(GBE_SYSCLK, CURRENT_GAIN, 10, 2) /* established */
FIELD(GBE_SYSCLK, VOLTAGE_GAIN, 8, 2) /* established */
FIELD(GBE_SYSCLK, TM, 0, 4) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_I2CFP, 0x10)
FIELD(GBE_I2CFP, SDC, 1, 1) /* established */
FIELD(GBE_I2CFP, SDA, 0, 1) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_DEVICE_ID, 0x14)

REG32(GBE_VT_XY, 0x10000) /* established */
#define GBE_VT_XY_RESET 0x80000000u /* established */
FIELD(GBE_VT_XY, FREEZE, 31, 1) /* established */
FIELD(GBE_VT_XY, Y, 12, 12) /* established */
FIELD(GBE_VT_XY, X, 0, 12) /* established */

REG32(GBE_VT_XYMAX, 0x10004) /* established */
FIELD(GBE_VT_XYMAX, VTOTAL, 12, 12) /* established */
FIELD(GBE_VT_XYMAX, HTOTAL, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_VSYNC, 0x10008)
FIELD(GBE_VT_VSYNC, ON, 12, 12) /* established */
FIELD(GBE_VT_VSYNC, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_HSYNC, 0x1000c)
FIELD(GBE_VT_HSYNC, ON, 12, 12) /* established */
FIELD(GBE_VT_HSYNC, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_VBLANK, 0x10010)
FIELD(GBE_VT_VBLANK, ON, 12, 12) /* established */
FIELD(GBE_VT_VBLANK, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_HBLANK, 0x10014)
FIELD(GBE_VT_HBLANK, ON, 12, 12) /* established */
FIELD(GBE_VT_HBLANK, OFF, 0, 12) /* established */

REG32(GBE_VT_FLAGS, 0x10018) /* established */
FIELD(GBE_VT_FLAGS, STEREO_FORCED_HIGH, 6, 1) /* established */
FIELD(GBE_VT_FLAGS, SYNC_LOW, 5, 1) /* established */
FIELD(GBE_VT_FLAGS, COMPOSITE_SYNC_HIGH, 4, 1) /* established */
FIELD(GBE_VT_FLAGS, HORIZONTAL_FORCED_LOW, 3, 1) /* established */
FIELD(GBE_VT_FLAGS, HORIZONTAL_INVERT, 2, 1) /* established */
FIELD(GBE_VT_FLAGS, VERTICAL_FORCED_LOW, 1, 1) /* established */
FIELD(GBE_VT_FLAGS, VERTICAL_INVERT, 0, 1) /* established */

REG32(GBE_VT_F2RF_LOCK, 0x1001c) /* established */
FIELD(GBE_VT_F2RF_LOCK, FRAME_LOCK_Y, 12, 12) /* established */
FIELD(GBE_VT_F2RF_LOCK, STEREO_TOGGLE_Y, 0, 12) /* established */

REG32(GBE_VT_INTR01, 0x10020) /* established */
FIELD(GBE_VT_INTR01, LINE0, 12, 12) /* established */
FIELD(GBE_VT_INTR01, LINE1, 0, 12) /* established */

REG32(GBE_VT_INTR23, 0x10024) /* established */
FIELD(GBE_VT_INTR23, LINE2, 12, 12) /* established */
FIELD(GBE_VT_INTR23, LINE3, 0, 12) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_FP_HDRV, 0x10028)
FIELD(GBE_FP_HDRV, ON, 12, 12) /* established */
FIELD(GBE_FP_HDRV, OFF, 0, 12) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_FP_VDRV, 0x1002c)
FIELD(GBE_FP_VDRV, ON, 12, 12) /* established */
FIELD(GBE_FP_VDRV, OFF, 0, 12) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_FP_DE, 0x10030)
FIELD(GBE_FP_DE, ON, 12, 12) /* established */
FIELD(GBE_FP_DE, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_HPIXEN, 0x10034)
FIELD(GBE_VT_HPIXEN, ON, 12, 12) /* established */
FIELD(GBE_VT_HPIXEN, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_VPIXEN, 0x10038)
FIELD(GBE_VT_VPIXEN, ON, 12, 12) /* established */
FIELD(GBE_VT_VPIXEN, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_HCMAP, 0x1003c)
FIELD(GBE_VT_HCMAP, ON, 12, 12) /* established */
FIELD(GBE_VT_HCMAP, OFF, 0, 12) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_VT_VCMAP, 0x10040)
FIELD(GBE_VT_VCMAP, ON, 12, 12) /* established */
FIELD(GBE_VT_VCMAP, OFF, 0, 12) /* established */

REG32(GBE_DID_START_XY, 0x10044) /* established */
#define GBE_DID_START_XY_RESET 0x0u /* established */
FIELD(GBE_DID_START_XY, STARTY, 12, 12) /* established */
FIELD(GBE_DID_START_XY, STARTX, 0, 12) /* established */

REG32(GBE_CRS_START_XY, 0x10048) /* established */
FIELD(GBE_CRS_START_XY, STARTY, 12, 12) /* established */
FIELD(GBE_CRS_START_XY, STARTX, 0, 12) /* established */

REG32(GBE_VC_START_XY, 0x1004c) /* established */
FIELD(GBE_VC_START_XY, STARTY, 12, 12) /* established */
FIELD(GBE_VC_START_XY, STARTX, 0, 12) /* established */

REG32(GBE_OVR_WIDTH_TILE, 0x20000) /* established */
#define GBE_OVR_WIDTH_TILE_RESET 0x0u /* established */
FIELD(GBE_OVR_WIDTH_TILE, FIFO_RESET, 13, 1) /* established */
FIELD(GBE_OVR_WIDTH_TILE, WIDTH_TILES, 5, 8) /* established */
FIELD(GBE_OVR_WIDTH_TILE, REMAINDER, 0, 5) /* established */

REG32(GBE_OVR_INHWCTRL, 0x20004) /* established */
#define GBE_OVR_INHWCTRL_RESET 0x0u /* established */
FIELD(GBE_OVR_INHWCTRL, DMA_ENABLE, 0, 1) /* established */

REG32(GBE_OVR_CONTROL, 0x20008) /* established */
#define GBE_OVR_CONTROL_RESET 0x0u /* established */
FIELD(GBE_OVR_CONTROL, TILE_LIST_PTR, 5, 27) /* established */
FIELD(GBE_OVR_CONTROL, DMA_ENABLE, 0, 1) /* established */

REG32(GBE_FRM_SIZE_TILE, 0x30000) /* established */
#define GBE_FRM_SIZE_TILE_RESET 0x0u /* established */
FIELD(GBE_FRM_SIZE_TILE, FIFO_RESET, 15, 1) /* established */
FIELD(GBE_FRM_SIZE_TILE, DEPTH, 13, 2) /* established */
#define GBE_FRM_SIZE_TILE_DEPTH_BITS8 0 /* established */
#define GBE_FRM_SIZE_TILE_DEPTH_BITS16 1 /* established */
#define GBE_FRM_SIZE_TILE_DEPTH_BITS32 2 /* established */
FIELD(GBE_FRM_SIZE_TILE, WIDTH_TILES, 5, 8) /* established */
FIELD(GBE_FRM_SIZE_TILE, REMAINDER, 0, 5) /* established */

REG32(GBE_FRM_SIZE_PIXEL, 0x30004) /* established */
#define GBE_FRM_SIZE_PIXEL_RESET 0x0u /* established */
FIELD(GBE_FRM_SIZE_PIXEL, HEIGHT, 16, 16) /* established */

REG32(GBE_FRM_INHWCTRL, 0x30008) /* established */
#define GBE_FRM_INHWCTRL_RESET 0x0u /* established */
FIELD(GBE_FRM_INHWCTRL, DMA_ENABLE, 0, 1) /* established */

REG32(GBE_FRM_CONTROL, 0x3000c) /* established */
#define GBE_FRM_CONTROL_RESET 0x0u /* established */
FIELD(GBE_FRM_CONTROL, TILE_LIST_PTR, 5, 27) /* established */
FIELD(GBE_FRM_CONTROL, DMA_ENABLE, 0, 1) /* established */

REG32(GBE_DID_INHWCTRL, 0x40000) /* established */
#define GBE_DID_INHWCTRL_RESET 0x0u /* established */
FIELD(GBE_DID_INHWCTRL, DMA_ENABLE, 16, 1) /* established */
FIELD(GBE_DID_INHWCTRL, DID_BASE, 0, 16) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_DID_CONTROL, 0x40004)
#define GBE_DID_CONTROL_RESET 0x0u /* established */
FIELD(GBE_DID_CONTROL, DMA_ENABLE, 16, 1) /* established */
FIELD(GBE_DID_CONTROL, DID_BASE, 0, 16) /* established */

REG32(GBE_WID, 0x48000) /* established */
#define GBE_WID_COUNT 32
#define GBE_WID_STRIDE 0x4
FIELD(GBE_WID, AUX, 11, 2) /* established */
FIELD(GBE_WID, GM, 10, 1) /* established */
FIELD(GBE_WID, CM, 5, 5) /* established */
FIELD(GBE_WID, TYP, 2, 3) /* established */
#define GBE_WID_TYP_I8 0 /* established */
#define GBE_WID_TYP_I12 1 /* established */
#define GBE_WID_TYP_RG3B2 2 /* established */
#define GBE_WID_TYP_RGB4 3 /* established */
#define GBE_WID_TYP_RGB5 4 /* established */
#define GBE_WID_TYP_RGB8 5 /* established */
#define GBE_WID_TYP_RGBA5 6 /* inferred */
#define GBE_WID_TYP_RGB10 7 /* inferred */
FIELD(GBE_WID, BUF, 0, 2) /* established */
#define GBE_WID_BUF_LOWER 1 /* established */
#define GBE_WID_BUF_UPPER 2 /* established */
#define GBE_WID_BUF_BOTH 3 /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_CMAP, 0x50000)
#define GBE_CMAP_COUNT 4608
#define GBE_CMAP_STRIDE 0x4
FIELD(GBE_CMAP, R, 24, 8) /* established */
FIELD(GBE_CMAP, G, 16, 8) /* established */
FIELD(GBE_CMAP, B, 8, 8) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_CMAP_FIFO, 0x58000)
FIELD(GBE_CMAP_FIFO, FREE, 0, 6) /* established */

/* established; name source: public (public Linux gbefb.c and NetBSD sgimips
 * crmfbreg.h register macro names) */
REG32(GBE_GMAP, 0x60000)
#define GBE_GMAP_COUNT 256
#define GBE_GMAP_STRIDE 0x4

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_CRS_POS, 0x70000)
#define GBE_CRS_POS_RESET 0x0u /* established */
FIELD(GBE_CRS_POS, Y, 16, 16) /* established */
FIELD(GBE_CRS_POS, X, 0, 16) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_CRS_CTL, 0x70004)
FIELD(GBE_CRS_CTL, CROSSHAIR, 1, 1) /* established */
FIELD(GBE_CRS_CTL, ENABLE, 0, 1) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_CRS_CM, 0x70008)
#define GBE_CRS_CM_COUNT 3
#define GBE_CRS_CM_STRIDE 0x4

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_CRS_GLY, 0x78000)
#define GBE_CRS_GLY_COUNT 64
#define GBE_CRS_GLY_STRIDE 0x4

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_VC_0, 0x80000)
#define GBE_VC_0_RESET 0x0u /* established */
FIELD(GBE_VC_0, RIGHT, 12, 12) /* established */
FIELD(GBE_VC_0, LEFT, 0, 12) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables) */
REG32(GBE_VC_1, 0x80004)
#define GBE_VC_1_RESET 0x0u /* established */
FIELD(GBE_VC_1, BOTTOM, 12, 12) /* established */
FIELD(GBE_VC_1, TOP, 0, 12) /* established */

REG32(GBE_VC_2, 0x80008) /* established */
#define GBE_VC_2_RESET 0x6u /* established */
FIELD(GBE_VC_2, CS_BYPASS, 4, 1) /* established */
FIELD(GBE_VC_2, FULL_SCREEN, 3, 1) /* established */
FIELD(GBE_VC_2, AUTO_FIELD, 2, 1) /* established */
FIELD(GBE_VC_2, FLICKER_FILTER, 1, 1) /* established */
FIELD(GBE_VC_2, DMA_ENABLE, 0, 1) /* established */

REG32(GBE_VC_3, 0x8000c) /* established */
#define GBE_VC_3_RESET 0x10u /* established */
FIELD(GBE_VC_3, DESCR_PTR, 5, 27) /* established */
FIELD(GBE_VC_3, CURRENT_FIELD, 4, 1) /* established */
FIELD(GBE_VC_3, END_OF_FIELD, 3, 1) /* established */
FIELD(GBE_VC_3, FIELD_CORRUPT, 2, 1) /* established */
FIELD(GBE_VC_3, DESCR_DMA_ENABLE, 1, 1) /* established */
FIELD(GBE_VC_3, FIELD_SELECT, 0, 1) /* established */

REG32(GBE_VC_TILES, 0x80010) /* established */
#define GBE_VC_TILES_COUNT 5
#define GBE_VC_TILES_STRIDE 0x4
FIELD(GBE_VC_TILES, TILE_FIRST, 16, 16) /* established */
FIELD(GBE_VC_TILES, TILE_SECOND, 0, 16) /* established */

/* established; name source: public (GBE specification (18 July 1996), memory
 * map and register tables); word */
#define GBE_DID_FRAME_WIDTH 32
FIELD(GBE_DID_FRAME, BLOCK, 19, 7) /* established */
FIELD(GBE_DID_FRAME, OFFSET, 11, 8) /* established */
FIELD(GBE_DID_FRAME, YEND, 0, 11) /* established */

#define GBE_DID_LINE_WIDTH 32 /* established; word */
FIELD(GBE_DID_LINE, DID, 11, 5) /* established */
FIELD(GBE_DID_LINE, XEND, 0, 11) /* established */

#define GBE_TILE_LIST_ENTRY_WIDTH 32 /* established; word */
FIELD(GBE_TILE_LIST_ENTRY, TILE, 0, 13) /* established */

#define GBE_CMAP_ENTRIES_REV1 0x1200u /* established */
#define GBE_CMAP_ENTRIES_REV2 0x1800u /* inferred */
#define GBE_CMAP_FIFO_DEPTH_REV1 0x40u /* established */
#define GBE_CMAP_FIFO_DEPTH_REV2 0x3fu /* established */
#define GBE_CMAP_FIFO_EMPTY_REV2 0x3fu /* established */
#define GBE_CMAP_FIFO_FULL_REV2 0x0u /* established */
#define GBE_CMAP_FIFO_LOW_WATER 0x30u /* established */
#define GBE_CMAP_FIFO_ROOM_ABOVE 0x10u /* established */
#define GBE_CMFIFO_BATCH 0x21u /* established */
#define GBE_DEVICE_ID_VALUE 0x666u /* established */
#define GBE_DID_BLOCK_BYTES 0x200u /* established */
#define GBE_DID_BLOCK_ENTRIES 0x100u /* established */
#define GBE_DID_END_BLOCK 0x80u /* established */
#define GBE_DID_LAST_XEND 0x7ffu /* established */
#define GBE_DID_LINE_TABLE_OFFSET 0x2000u /* established */
#define GBE_DID_TABLE_BYTES 0x10000u /* established */
#define GBE_DOTCLK_SETTLE_MS 0xbu /* established */
#define GBE_GBE_LINE_IRQ_BASE 0x10u /* established */
#define GBE_GMAP_ENTRIES 0x100u /* established */
#define GBE_MODE_ENTRIES 0x20u /* established */
#define GBE_MODE_ENTRY_STRIDE 0x4u /* established */
#define GBE_OPT_CMD_CLOCK_KHZ 0x186a0u /* established */
#define GBE_OPT_CMD_ID_HIGH 0xffu /* established */
#define GBE_OPT_CMD_ID_LOW 0x7fu /* established */
#define GBE_OPT_DELAY_SMALL 0x2u /* established */
#define GBE_OPT_ID_MASK 0x60u /* established */
#define GBE_OPT_ID_RESTORE 0x70u /* established */
#define GBE_OPT_INSTALLED_LIMIT 0x9u /* established */
#define GBE_OPT_PORT_ADDR 0x7eu /* established */
#define GBE_OVERLAY_TRANSPARENT_INDEX 0x0u /* inferred */
#define GBE_REF_CLOCK_KHZ 0x4e20u /* inferred */
#define GBE_REV2_BIST_OFFSET 0x1cu /* inferred */
#define GBE_REV2_CONFIG_OFFSET 0x18u /* inferred */
#define GBE_REV2_FRM_LINEAR_BIT 0x1u /* inferred */
#define GBE_REV2_GMAP10_ENTRIES 0x400u /* inferred */
#define GBE_REV2_GMAP10_OFFSET 0x68000u /* inferred */
#define GBE_TILE_LIST_ALIGN_BYTES 0x20u /* established */
#define GBE_TILE_LIST_BYTES_UNIT 0x20u /* established */
#define GBE_TILE_LIST_OUTSTANDING 0x8u /* inferred */
#define GBE_TILE_LIST_PAGE_BYTES 0x2000u /* inferred */
#define GBE_TILE_NUMBER_MASK 0x1fffu /* established */
#define GBE_TWO_WIRE_WAIT_BIT 0x1u /* established */
#define GBE_TWO_WIRE_WAIT_LIMIT 0x3cu /* established */
#define GBE_VC_TILE_REGS 0x5u /* established */
#define GBE_VT_XY_FREEZE 0x80000000u /* established */

#endif /* HW_GBE_REGS_H */
