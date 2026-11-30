/* generated from devices/at29c040a/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 1dd6f62e6fb7ce9e9adc46e478b0bb16a29539e4559d4119d2bf01a88583747c */
/* Atmel AT29C040A 4-megabit 5-volt flash (512K x 8, 256-byte sectors): command
 * cycles, product identification, polling and timing (O2 system ROM) */
/* Names are AT29C040A_*; name source: ours (each register names its own source,
 * and a constant takes the unit's source. The register, field and enum names
 * join the data sheet's terms (Manufacturer Code, Device Code, DATA polling,
 * toggle bit, boot block lockout, software data protection, product
 * identification) to our prefixes; the command register names are our coinage
 * from their addresses; the size, address and timing names join AT29C040A_ to
 * the data sheet's tBLC, tWC, tWP, tAS, tAH, tDS, tDH, tWPH, tOEHP and tACC
 * with _MIN, _MAX, _US and _NS added by us). */
#ifndef HW_AT29C040A_REGS_H
#define HW_AT29C040A_REGS_H

#include "hw/core/registerfields.h"

REG8(AT29C040A_CMD_2AAA, 0x2aaa) /* established; name source: ours */
FIELD(AT29C040A_CMD_2AAA, DATA, 0, 8) /* established */

REG8(AT29C040A_CMD_5555, 0x5555) /* established; name source: ours */
FIELD(AT29C040A_CMD_5555, DATA, 0, 8) /* established */
#define AT29C040A_CMD_5555_DATA_SDP_DISABLE 32 /* established */
#define AT29C040A_CMD_5555_DATA_BOOT_LOCKOUT 64 /* established */
#define AT29C040A_CMD_5555_DATA_ERASE_PREFIX 128 /* established */
#define AT29C040A_CMD_5555_DATA_ID_ENTER 144 /* established */
#define AT29C040A_CMD_5555_DATA_SDP_ENABLE 160 /* established */
#define AT29C040A_CMD_5555_DATA_UNLOCK 170 /* established */
#define AT29C040A_CMD_5555_DATA_ID_EXIT 240 /* established */

/* established; name source: public (Atmel AT29C040A datasheet 0333I-FLASH-05/02
 * (Manufacturer Code, Product Identification)) */
REG8(AT29C040A_MANUFACTURER_CODE, 0x0)
#define AT29C040A_MANUFACTURER_CODE_RESET 0x1fu /* established */
#define AT29C040A_MANUFACTURER_CODE_RO 0xffu /* established */

/* established; name source: public (Atmel AT29C040A datasheet 0333I-FLASH-05/02
 * (Device Code, Product Identification)) */
REG8(AT29C040A_DEVICE_CODE, 0x1)
#define AT29C040A_DEVICE_CODE_RESET 0xa4u /* established */
#define AT29C040A_DEVICE_CODE_RO 0xffu /* established */

/* established; name source: public (Atmel AT29C040A datasheet 0333I-FLASH-05/02
 * (Boot Block Lockout Detection)) */
REG8(AT29C040A_BOOT_LOCK_LOWER, 0x2)
#define AT29C040A_BOOT_LOCK_LOWER_RO 0xffu /* established */
FIELD(AT29C040A_BOOT_LOCK_LOWER, STATE, 0, 8) /* established */
#define AT29C040A_BOOT_LOCK_LOWER_STATE_PROGRAMMABLE 254 /* established */
#define AT29C040A_BOOT_LOCK_LOWER_STATE_LOCKED 255 /* established */

/* established; name source: public (Atmel AT29C040A datasheet 0333I-FLASH-05/02
 * (Boot Block Lockout Detection)) */
REG8(AT29C040A_BOOT_LOCK_UPPER, 0x7fff2)
#define AT29C040A_BOOT_LOCK_UPPER_RO 0xffu /* established */
FIELD(AT29C040A_BOOT_LOCK_UPPER, STATE, 0, 8) /* established */
#define AT29C040A_BOOT_LOCK_UPPER_STATE_PROGRAMMABLE 254 /* established */
#define AT29C040A_BOOT_LOCK_UPPER_STATE_LOCKED 255 /* established */

/* established; name source: public (Atmel AT29C040A datasheet 0333I-FLASH-05/02
 * (DATA polling, toggle bit)) */
REG8(AT29C040A_POLL, 0x0)
FIELD(AT29C040A_POLL, IO7_DATA_POLL, 7, 1) /* established */
FIELD(AT29C040A_POLL, IO6_TOGGLE, 6, 1) /* established */

#define AT29C040A_ADDRESS_BITS 0x13u /* established */
#define AT29C040A_ARRAY_BYTES 0x80000u /* established */
#define AT29C040A_BOOT_BLOCK_BYTES 0x4000u /* established */
#define AT29C040A_BOOT_BLOCK_LOWER_BASE 0x0u /* established */
#define AT29C040A_BOOT_BLOCK_UPPER_BASE 0x7c000u /* inferred */
#define AT29C040A_CMD_ADDR_FIRST 0x5555u /* established */
#define AT29C040A_CMD_ADDR_MASK 0x7fffu /* established */
#define AT29C040A_CMD_ADDR_SECOND 0x2aaau /* established */
#define AT29C040A_CMD_UNLOCK_FIRST 0xaau /* established */
#define AT29C040A_CMD_UNLOCK_SECOND 0x55u /* established */
#define AT29C040A_DEVICE_CODE 0xa4u /* established */
#define AT29C040A_ENDURANCE_TYP_CYCLES 0x2710u /* established */
#define AT29C040A_HW_ID_VH_MV 0x2ee0u /* established */
#define AT29C040A_LOCKOUT_LOWER_ADDR 0x0u /* established */
#define AT29C040A_LOCKOUT_LOWER_DATA 0x0u /* established */
#define AT29C040A_LOCKOUT_LOWER_ID_ADDR 0x2u /* established */
#define AT29C040A_LOCKOUT_UPPER_ADDR 0x7ffffu /* established */
#define AT29C040A_LOCKOUT_UPPER_DATA 0xffu /* established */
#define AT29C040A_LOCKOUT_UPPER_ID_ADDR 0x7fff2u /* established */
#define AT29C040A_MANUFACTURER_CODE 0x1fu /* established */
#define AT29C040A_NOISE_FILTER_TYP_NS 0xfu /* established */
#define AT29C040A_PROGRAM_SEQUENCE_CYCLES 0x3u /* established */
#define AT29C040A_SECTOR_BYTES 0x100u /* established */
#define AT29C040A_SECTOR_COUNT 0x800u /* established */
#define AT29C040A_T_ACC_120_MAX_NS 0x78u /* established */
#define AT29C040A_T_ACC_150_MAX_NS 0x96u /* established */
#define AT29C040A_T_ACC_200_MAX_NS 0xc8u /* established */
#define AT29C040A_T_ACC_90_MAX_NS 0x5au /* established */
#define AT29C040A_T_AH_MIN_NS 0x32u /* established */
#define AT29C040A_T_AS_MIN_NS 0xau /* established */
#define AT29C040A_T_BLC_MAX_US 0x96u /* established */
#define AT29C040A_T_DH_MIN_NS 0xau /* established */
#define AT29C040A_T_DS_MIN_NS 0x32u /* established */
#define AT29C040A_T_ID_PAUSE_US 0x2710u /* established */
#define AT29C040A_T_OEHP_MIN_NS 0x96u /* established */
#define AT29C040A_T_WC_MAX_US 0x2710u /* established */
#define AT29C040A_T_WPH_MIN_NS 0x64u /* established */
#define AT29C040A_T_WP_MIN_NS 0x5au /* established */
#define AT29C040A_VCC_POWER_ON_DELAY_TYP_US 0x1388u /* established */
#define AT29C040A_VCC_SENSE_TYP_MV 0xed8u /* established */

#endif /* HW_AT29C040A_REGS_H */
