/* generated from devices/ds2502/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 c5f6ecccad970edfbb4964eb800e1cba273df65270d6ff060486fdd786c154e6 */
/* Maxim DS2502 1 Kbit add-only 1-Wire memory: ROM, commands, memory layout and
 * timing */
/* Names are DS2502_*; name source: ours (each register and word names its own
 * source, and a constant takes the unit's source. The command names join
 * DS2502_CMD_ to the data sheet's command names (Read ROM, Match ROM, Skip ROM,
 * Search ROM, Read Memory, Read Status, Read Data/Generate 8-bit CRC, Write
 * Memory, Write Status), which the public Linux w1 core and its w1_ds250x
 * driver also print for the ROM and CRC-read opcodes; the timing names join
 * DS2502_T_ to the data sheet's tRSTL, tRSTH, tPDH, tPDL, tSLOT, tLOW1, tLOW0,
 * tRDV and tREC with _MIN, _MAX and _US added by us; the size, CRC and
 * programming-pulse names are our coinage). */
#ifndef HW_DS2502_REGS_H
#define HW_DS2502_REGS_H

#include "hw/core/registerfields.h"

REG8(DS2502_DATA_BYTE, 0x0) /* established; name source: ours */
#define DS2502_DATA_BYTE_COUNT 128
#define DS2502_DATA_BYTE_STRIDE 0x1
#define DS2502_DATA_BYTE_RESET 0xffu /* established */
FIELD(DS2502_DATA_BYTE, VALUE, 0, 8) /* established */

/* established; name source: public (Maxim DS2502 datasheet 19-5075 rev 12/11
 * (Family Code, Figure 3); Linux drivers/w1/slaves (w1_ds250x driver)
 * W1_DS2502_FAMILY) */
REG8(DS2502_ROM_FAMILY_CODE, 0x0)
#define DS2502_ROM_FAMILY_CODE_RESET 0x9u /* established */
#define DS2502_ROM_FAMILY_CODE_RO 0xffu /* established */

/* established; name source: public (Maxim DS2502 datasheet 19-5075 rev 12/11
 * (48-bit serial number, Figure 3)) */
REG8(DS2502_ROM_SERIAL, 0x1)
#define DS2502_ROM_SERIAL_COUNT 6
#define DS2502_ROM_SERIAL_STRIDE 0x1
#define DS2502_ROM_SERIAL_RO 0xffu /* established */

/* established; name source: public (Maxim DS2502 datasheet 19-5075 rev 12/11
 * (8-bit CRC, Figure 3)) */
REG8(DS2502_ROM_CRC, 0x7)
#define DS2502_ROM_CRC_RO 0xffu /* established */

/* established; name source: public (Maxim DS2502 datasheet 19-5075 rev 12/11
 * (8-bit scratchpad, Figures 1 and 5)) */
REG8(DS2502_SCRATCHPAD, 0x0)

/* established; name source: public (Maxim DS2502 datasheet 19-5075 rev 12/11
 * (Write Protect Page bits, Figure 5)) */
REG8(DS2502_STATUS_WRITE_PROTECT, 0x0)
#define DS2502_STATUS_WRITE_PROTECT_RESET 0xffu /* established */
FIELD(DS2502_STATUS_WRITE_PROTECT, USED_PAGES, 4, 4) /* established */
FIELD(DS2502_STATUS_WRITE_PROTECT, PROTECT_PAGE3, 3, 1) /* established */
FIELD(DS2502_STATUS_WRITE_PROTECT, PROTECT_PAGE2, 2, 1) /* established */
FIELD(DS2502_STATUS_WRITE_PROTECT, PROTECT_PAGE1, 1, 1) /* established */
FIELD(DS2502_STATUS_WRITE_PROTECT, PROTECT_PAGE0, 0, 1) /* established */

/* established; name source: public (Maxim DS2502 datasheet 19-5075 rev 12/11
 * (Page Address Redirection Bytes, Figure 5)) */
REG8(DS2502_STATUS_REDIRECT, 0x1)
#define DS2502_STATUS_REDIRECT_COUNT 4
#define DS2502_STATUS_REDIRECT_STRIDE 0x1
#define DS2502_STATUS_REDIRECT_RESET 0xffu /* established */
FIELD(DS2502_STATUS_REDIRECT, NEW_PAGE_COMPLEMENT, 0, 8) /* established */

REG8(DS2502_STATUS_RESERVED, 0x5) /* established; name source: ours */
#define DS2502_STATUS_RESERVED_COUNT 2
#define DS2502_STATUS_RESERVED_STRIDE 0x1
#define DS2502_STATUS_RESERVED_RESET 0xffu /* inferred */
#define DS2502_STATUS_RESERVED_RSVD 0xffu /* established */

REG8(DS2502_STATUS_FACTORY, 0x7) /* established; name source: ours */
#define DS2502_STATUS_FACTORY_RESET 0x0u /* established */
#define DS2502_STATUS_FACTORY_RO 0xffu /* established */

#define DS2502_ADDRESS_WIDTH 16 /* established; name source: ours; word */
FIELD(DS2502_ADDRESS, FORCED_ZERO, 7, 9) /* established */
FIELD(DS2502_ADDRESS, BYTE_ADDRESS, 0, 7) /* established */

#define DS2502_ADDRESS_MAX 0x7fu /* established */
#define DS2502_BLANK_BYTE 0xffu /* established */
#define DS2502_BUS_LOW_RESET_US 0x78u /* established */
#define DS2502_BUS_RATE_MAX_BPS 0x3facu /* established */
#define DS2502_CMD_MATCH_ROM 0x55u /* established */
#define DS2502_CMD_READ_DATA_CRC 0xc3u /* established */
#define DS2502_CMD_READ_MEMORY 0xf0u /* established */
#define DS2502_CMD_READ_ROM 0x33u /* established */
#define DS2502_CMD_READ_STATUS 0xaau /* established */
#define DS2502_CMD_SEARCH_ROM 0xf0u /* established */
#define DS2502_CMD_SKIP_ROM 0xccu /* established */
#define DS2502_CMD_WRITE_MEMORY 0xfu /* established */
#define DS2502_CMD_WRITE_STATUS 0x55u /* established */
#define DS2502_CRC16_POLY 0x8005u /* inferred */
#define DS2502_CRC16_VALID 0xb001u /* inferred */
#define DS2502_CRC8_HEADER_BYTES 0x3u /* established */
#define DS2502_CRC8_POLY_REFLECTED 0x8cu /* inferred */
#define DS2502_CRC8_ROM_BYTES 0x7u /* established */
#define DS2502_CRC8_STATUS_BYTES 0x8u /* established */
#define DS2502_CRC_INIT 0x0u /* established */
#define DS2502_CRC_POLY 0x31u /* inferred */
#define DS2502_EPROM_BYTES 0x80u /* established */
#define DS2502_FAMILY_CODE 0x9u /* established */
#define DS2502_FAMILY_CODE_UNW 0x89u /* inferred */
#define DS2502_PAGE0_BASE 0x0u /* established */
#define DS2502_PAGE1_BASE 0x20u /* established */
#define DS2502_PAGE2_BASE 0x40u /* established */
#define DS2502_PAGE3_BASE 0x60u /* established */
#define DS2502_PAGE_BYTES 0x20u /* established */
#define DS2502_PAGE_COUNT 0x4u /* established */
#define DS2502_PROGRAM_CURRENT_MIN_MA 0xau /* established */
#define DS2502_PROGRAM_PULSE_US 0x1e0u /* established */
#define DS2502_REDIRECT_NONE 0xffu /* established */
#define DS2502_ROM_BITS 0x40u /* established */
#define DS2502_SERIAL_BITS 0x30u /* established */
#define DS2502_STATUS_BYTES 0x8u /* established */
#define DS2502_STATUS_FACTORY_LAST 0x0u /* established */
#define DS2502_STATUS_PROGRAMMABLE_BYTES 0x7u /* established */
#define DS2502_STATUS_WP_MASK 0xfu /* established */
#define DS2502_T_DP_MIN_US 0x5u /* established */
#define DS2502_T_DV_MIN_US 0x5u /* established */
#define DS2502_T_FP_MAX_NS 0x1388u /* established */
#define DS2502_T_FP_MIN_NS 0x1f4u /* established */
#define DS2502_T_LOW0_MIN_US 0x3cu /* established */
#define DS2502_T_LOW1_MAX_US 0xfu /* established */
#define DS2502_T_LOW1_MIN_US 0x1u /* established */
#define DS2502_T_LOWR_MAX_US 0xfu /* established */
#define DS2502_T_LOWR_MIN_US 0x1u /* established */
#define DS2502_T_PDH_MAX_US 0x3cu /* established */
#define DS2502_T_PDH_MIN_US 0xfu /* established */
#define DS2502_T_PDL_MAX_US 0xf0u /* established */
#define DS2502_T_PDL_MIN_US 0x3cu /* established */
#define DS2502_T_PP_MAX_US 0x1388u /* established */
#define DS2502_T_PP_MIN_US 0x1e0u /* established */
#define DS2502_T_RDV_US 0xfu /* established */
#define DS2502_T_REC_MIN_US 0x1u /* established */
#define DS2502_T_RELEASE_MAX_US 0x2du /* established */
#define DS2502_T_RELEASE_MIN_US 0x0u /* established */
#define DS2502_T_RELEASE_TYP_US 0xfu /* established */
#define DS2502_T_RP_MAX_NS 0x1388u /* established */
#define DS2502_T_RP_MIN_NS 0x1f4u /* established */
#define DS2502_T_RSTH_MIN_US 0x1e0u /* established */
#define DS2502_T_RSTL_MAX_US 0x3c0u /* established */
#define DS2502_T_RSTL_MIN_US 0x1e0u /* established */
#define DS2502_T_SLOT_MAX_US 0x78u /* established */
#define DS2502_T_SLOT_MIN_US 0x3cu /* established */
#define DS2502_T_SU_MAX_US 0x1u /* established */
#define DS2502_VPP_MAX_MV 0x2ee0u /* established */
#define DS2502_VPP_MIN_MV 0x2cecu /* established */
#define DS2502_VPUP_MAX_MV 0x1770u /* established */
#define DS2502_VPUP_MIN_MV 0xaf0u /* established */

#endif /* HW_DS2502_REGS_H */
