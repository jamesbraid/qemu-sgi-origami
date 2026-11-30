/* generated from devices/ds1685/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 cc1ddedde321ed68fc26b0e73713eef7065870d4021c96e7821b0c3c2024f0e1 */
/* Dallas DS1685/DS1687 real-time clock and battery-backed RAM (Octane and
 * Octane2 system boards) */
/* Names are DS1685_*; name source: ours (the constants, which are our own sizes
 * and timing figures; each register names its own source). */
#ifndef HW_DS1685_REGS_H
#define HW_DS1685_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: ours (Figure 5 on datasheet page 18 labels the area
 * '64 bytes user RAM'; the register name is ours) */
REG8(DS1685_USER_RAM_BANK0, 0x40)
#define DS1685_USER_RAM_BANK0_COUNT 64
#define DS1685_USER_RAM_BANK0_STRIDE 0x1

/* established; name source: public (Linux ds1685.h RTC_BANK1_SSN_MODEL and
 * RTC_MODEL_DS1685; Maxim DS1685 datasheet 19-5215 rev 10/12 bank 1 map (Model
 * Number Byte)) */
REG8(DS1685_MODEL_NUMBER, 0x40)
#define DS1685_MODEL_NUMBER_RESET 0x71u /* established */
#define DS1685_MODEL_NUMBER_RO 0xffu /* established */

/* established; name source: public (Linux ds1685.h RTC_BANK1_SSN_BYTE_1 to _6;
 * Maxim DS1685 datasheet 19-5215 rev 10/12 bank 1 map (1st to 6th Byte Serial
 * Number)) */
REG8(DS1685_SERIAL_NUMBER, 0x41)
#define DS1685_SERIAL_NUMBER_COUNT 6
#define DS1685_SERIAL_NUMBER_STRIDE 0x1
#define DS1685_SERIAL_NUMBER_RO 0xffu /* established */

/* established; name source: public (Linux ds1685.h RTC_BANK1_SSN_CRC; Maxim
 * DS1685 datasheet 19-5215 rev 10/12 bank 1 map (CRC Byte)) */
REG8(DS1685_CRC_BYTE, 0x47)
#define DS1685_CRC_BYTE_RO 0xffu /* established */

/* established; name source: public (Linux ds1685.h RTC_CENTURY; Maxim DS1685
 * datasheet 19-5215 rev 10/12 bank 1 map (Century Byte)) */
REG8(DS1685_CENTURY, 0x48)
FIELD(DS1685_CENTURY, VALUE, 0, 8) /* established */

/* established; name source: public (Linux ds1685.h RTC_MDAY_ALARM; NetBSD
 * ds1687 header DS1687_BANK1_ADATE; Maxim DS1685 datasheet 19-5215 rev 10/12
 * bank 1 map (Date Alarm)) */
REG8(DS1685_DATE_ALARM, 0x49)
FIELD(DS1685_DATE_ALARM, VALUE, 0, 6) /* established */

/* established; name source: public (Linux ds1685.h RTC_EXT_CTRL_4A; Maxim
 * DS1685 datasheet 19-5215 rev 10/12 bank 1 map (Extended Control Reg 4A);
 * NetBSD ds1687 header DS1687_X4A_KF, DS1687_X4A_PAB, DS1687_X4A_INCR) */
REG8(DS1685_EXT_CTRL_4A, 0x4a)
FIELD(DS1685_EXT_CTRL_4A, VRT2, 7, 1) /* established */
FIELD(DS1685_EXT_CTRL_4A, INCR, 6, 1) /* established */
FIELD(DS1685_EXT_CTRL_4A, RESERVED, 4, 2) /* established */
FIELD(DS1685_EXT_CTRL_4A, PAB, 3, 1) /* established */
FIELD(DS1685_EXT_CTRL_4A, RF, 2, 1) /* established */
FIELD(DS1685_EXT_CTRL_4A, WF, 1, 1) /* established */
FIELD(DS1685_EXT_CTRL_4A, KF, 0, 1) /* established */

/* established; name source: public (Linux ds1685.h RTC_EXT_CTRL_4B; Maxim
 * DS1685 datasheet 19-5215 rev 10/12 bank 1 map (Extended Control Reg 4B)) */
REG8(DS1685_EXT_CTRL_4B, 0x4b)
FIELD(DS1685_EXT_CTRL_4B, ABE, 7, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, E32K, 6, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, CS, 5, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, RCE, 4, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, PRS, 3, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, RIE, 2, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, WIE, 1, 1) /* established */
FIELD(DS1685_EXT_CTRL_4B, KSE, 0, 1) /* established */

/* established; name source: ours (Figure 5 on datasheet page 18 marks the bytes
 * reserved; the register name is ours) */
REG8(DS1685_RESERVED_4C, 0x4c)
#define DS1685_RESERVED_4C_COUNT 2
#define DS1685_RESERVED_4C_STRIDE 0x1
#define DS1685_RESERVED_4C_RESET 0x0u /* established */
#define DS1685_RESERVED_4C_RO 0xffu /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * bank 1 map (RTC Address-2, RTC Address-3) and the SMI recovery stack section)
 */
REG8(DS1685_SMI_STACK, 0x4e)
#define DS1685_SMI_STACK_COUNT 2
#define DS1685_SMI_STACK_STRIDE 0x1
FIELD(DS1685_SMI_STACK, DV0, 7, 1) /* established */
FIELD(DS1685_SMI_STACK, ADDRESS, 0, 7) /* established */

/* established; name source: public (Linux ds1685.h RTC_BANK1_RAM_ADDR; Maxim
 * DS1685 datasheet 19-5215 rev 10/12 bank 1 map (Extended RAM Address)) */
REG8(DS1685_EXTENDED_RAM_ADDRESS, 0x50)
FIELD(DS1685_EXTENDED_RAM_ADDRESS, ADDRESS, 0, 7) /* established */

/* established; name source: ours (Figure 5 on datasheet page 18 marks the bytes
 * reserved; the register name is ours) */
REG8(DS1685_RESERVED_51, 0x51)
#define DS1685_RESERVED_51_COUNT 2
#define DS1685_RESERVED_51_STRIDE 0x1
#define DS1685_RESERVED_51_RESET 0x0u /* established */
#define DS1685_RESERVED_51_RO 0xffu /* established */

/* established; name source: public (Linux ds1685.h RTC_BANK1_RAM_DATA_PORT;
 * Maxim DS1685 datasheet 19-5215 rev 10/12 bank 1 map (Extended RAM Data Port))
 */
REG8(DS1685_EXTENDED_RAM_DATA_PORT, 0x53)

/* established; name source: ours (Figure 5 on datasheet page 18 marks the bytes
 * reserved; the register name is ours) */
REG8(DS1685_RESERVED_54, 0x54)
#define DS1685_RESERVED_54_COUNT 44
#define DS1685_RESERVED_54_STRIDE 0x1
#define DS1685_RESERVED_54_RESET 0x0u /* established */
#define DS1685_RESERVED_54_RO 0xffu /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Seconds); Linux ds1685.h RTC_SECS) */
REG8(DS1685_SECONDS, 0x0)
#define DS1685_SECONDS_RO 0x80u /* established */
FIELD(DS1685_SECONDS, VALUE, 0, 7) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Seconds Alarm); Linux ds1685.h RTC_SECS_ALARM) */
REG8(DS1685_SECONDS_ALARM, 0x1)
FIELD(DS1685_SECONDS_ALARM, DONT_CARE, 6, 2) /* established */
FIELD(DS1685_SECONDS_ALARM, VALUE, 0, 6) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Minutes); Linux ds1685.h RTC_MINS) */
REG8(DS1685_MINUTES, 0x2)
FIELD(DS1685_MINUTES, VALUE, 0, 7) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Minutes Alarm); Linux ds1685.h RTC_MINS_ALARM) */
REG8(DS1685_MINUTES_ALARM, 0x3)
FIELD(DS1685_MINUTES_ALARM, DONT_CARE, 6, 2) /* established */
FIELD(DS1685_MINUTES_ALARM, VALUE, 0, 6) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Hours); Linux ds1685.h RTC_HRS) */
REG8(DS1685_HOURS, 0x4)
FIELD(DS1685_HOURS, PM, 7, 1) /* established */
FIELD(DS1685_HOURS, VALUE, 0, 7) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Hours Alarm); Linux ds1685.h RTC_HRS_ALARM) */
REG8(DS1685_HOURS_ALARM, 0x5)
FIELD(DS1685_HOURS_ALARM, DONT_CARE, 6, 2) /* established */
FIELD(DS1685_HOURS_ALARM, VALUE, 0, 6) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Day); NetBSD ds1687 header DS1687_DOW) */
REG8(DS1685_DAY, 0x6)
FIELD(DS1685_DAY, VALUE, 0, 3) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Date); NetBSD ds1687 header DS1687_DOM) */
REG8(DS1685_DATE, 0x7)
FIELD(DS1685_DATE, VALUE, 0, 6) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Month); Linux ds1685.h RTC_MONTH) */
REG8(DS1685_MONTH, 0x8)
FIELD(DS1685_MONTH, VALUE, 0, 5) /* established */

/* established; name source: public (Maxim DS1685 datasheet 19-5215 rev 10/12
 * register table (Year); Linux ds1685.h RTC_YEAR) */
REG8(DS1685_YEAR, 0x9)
FIELD(DS1685_YEAR, VALUE, 0, 8) /* established */

/* established; name source: public (Linux ds1685.h RTC_CTRL_A; NetBSD ds1687
 * header DS1687_CONTROLA; Maxim DS1685 datasheet 19-5215 rev 10/12 Register A)
 */
REG8(DS1685_CONTROL_A, 0xa)
#define DS1685_CONTROL_A_RO 0x80u /* established */
FIELD(DS1685_CONTROL_A, UIP, 7, 1) /* established */
FIELD(DS1685_CONTROL_A, DV2, 6, 1) /* established */
#define DS1685_CONTROL_A_DV2_ENABLED 0 /* established */
#define DS1685_CONTROL_A_DV2_RESET 1 /* established */
FIELD(DS1685_CONTROL_A, DV1, 5, 1) /* established */
#define DS1685_CONTROL_A_DV1_OFF 0 /* established */
#define DS1685_CONTROL_A_DV1_ON 1 /* established */
FIELD(DS1685_CONTROL_A, DV0, 4, 1) /* established */
#define DS1685_CONTROL_A_DV0_BANK0 0 /* established */
#define DS1685_CONTROL_A_DV0_BANK1 1 /* established */
FIELD(DS1685_CONTROL_A, RS, 0, 4) /* established */
#define DS1685_CONTROL_A_RS_NONE 0 /* established */
#define DS1685_CONTROL_A_RS_HZ_256_ALIAS 1 /* established */
#define DS1685_CONTROL_A_RS_HZ_128_ALIAS 2 /* established */
#define DS1685_CONTROL_A_RS_HZ_8192 3 /* established */
#define DS1685_CONTROL_A_RS_HZ_4096 4 /* established */
#define DS1685_CONTROL_A_RS_HZ_2048 5 /* established */
#define DS1685_CONTROL_A_RS_HZ_1024 6 /* established */
#define DS1685_CONTROL_A_RS_HZ_512 7 /* established */
#define DS1685_CONTROL_A_RS_HZ_256 8 /* established */
#define DS1685_CONTROL_A_RS_HZ_128 9 /* established */
#define DS1685_CONTROL_A_RS_HZ_64 10 /* established */
#define DS1685_CONTROL_A_RS_HZ_32 11 /* established */
#define DS1685_CONTROL_A_RS_HZ_16 12 /* established */
#define DS1685_CONTROL_A_RS_HZ_8 13 /* established */
#define DS1685_CONTROL_A_RS_HZ_4 14 /* established */
#define DS1685_CONTROL_A_RS_HZ_2 15 /* established */

/* established; name source: public (Linux ds1685.h RTC_CTRL_B; NetBSD ds1687
 * header DS1687_CONTROLB; Maxim DS1685 datasheet 19-5215 rev 10/12 Register B.
 * mode_24_12 is the datasheet's 24/12 bit (an identifier cannot start with a
 * digit)) */
REG8(DS1685_CONTROL_B, 0xb)
FIELD(DS1685_CONTROL_B, SET, 7, 1) /* established */
FIELD(DS1685_CONTROL_B, PIE, 6, 1) /* established */
FIELD(DS1685_CONTROL_B, AIE, 5, 1) /* established */
FIELD(DS1685_CONTROL_B, UIE, 4, 1) /* established */
FIELD(DS1685_CONTROL_B, SQWE, 3, 1) /* established */
FIELD(DS1685_CONTROL_B, DM, 2, 1) /* established */
#define DS1685_CONTROL_B_DM_BCD 0 /* established */
#define DS1685_CONTROL_B_DM_BINARY 1 /* established */
FIELD(DS1685_CONTROL_B, MODE_24_12, 1, 1) /* established */
#define DS1685_CONTROL_B_MODE_24_12_HOURS_12 0 /* established */
#define DS1685_CONTROL_B_MODE_24_12_HOURS_24 1 /* established */
FIELD(DS1685_CONTROL_B, DSE, 0, 1) /* established */

/* established; name source: public (Linux ds1685.h RTC_CTRL_C; NetBSD ds1687
 * header DS1687_CONTROLC; Maxim DS1685 datasheet 19-5215 rev 10/12 Register C)
 */
REG8(DS1685_CONTROL_C, 0xc)
#define DS1685_CONTROL_C_RO 0xffu /* established */
#define DS1685_CONTROL_C_COR 0x70u /* established */
FIELD(DS1685_CONTROL_C, IRQF, 7, 1) /* established */
FIELD(DS1685_CONTROL_C, PF, 6, 1) /* established */
FIELD(DS1685_CONTROL_C, AF, 5, 1) /* established */
FIELD(DS1685_CONTROL_C, UF, 4, 1) /* established */

/* established; name source: public (Linux ds1685.h RTC_CTRL_D; NetBSD ds1687
 * header DS1687_CONTROLD; Maxim DS1685 datasheet 19-5215 rev 10/12 Register D)
 */
REG8(DS1685_CONTROL_D, 0xd)
#define DS1685_CONTROL_D_RO 0xffu /* established */
FIELD(DS1685_CONTROL_D, VRT, 7, 1) /* established */

/* established; name source: ours (Figure 5 on datasheet page 18 labels the area
 * '50 bytes user RAM'; the register name is ours) */
REG8(DS1685_USER_RAM_COMMON, 0xe)
#define DS1685_USER_RAM_COMMON_COUNT 50
#define DS1685_USER_RAM_COMMON_STRIDE 0x1

/* established; name source: public (Linux ds1685.h NVRAM_SZ_EXTND and
 * RTC_BANK1_RAM_ADDR; Maxim DS1685 datasheet 19-5215 rev 10/12 extended RAM
 * section) */
REG8(DS1685_EXTENDED_RAM, 0x0)
#define DS1685_EXTENDED_RAM_COUNT 128
#define DS1685_EXTENDED_RAM_STRIDE 0x1

#define DS1685_ALARM_DONT_CARE_MIN 0xc0u /* established */
#define DS1685_BANK0_RAM_BYTES 0x72u /* established */
#define DS1685_BANK_WINDOW_BYTES 0x40u /* established */
#define DS1685_COMMON_BYTES 0x40u /* established */
#define DS1685_COUNTDOWN_START_DELAY_MS 0x1f4u /* established */
#define DS1685_EXT_4A_FLAG_MASK 0x7u /* established */
#define DS1685_EXT_RAM_BYTES 0x80u /* established */
#define DS1685_INCR_LEAD_US 0x7au /* established */
#define DS1685_KICKSTART_MIN_PULSE_US 0x2u /* established */
#define DS1685_MODEL_NUMBER_DS1685 0x71u /* established */
#define DS1685_POWER_ON_TIMEOUT_MIN_S 0x2u /* established */
#define DS1685_RAM_CLEAR_RECOVERY_MS 0x96u /* established */
#define DS1685_RAM_TOTAL_BYTES 0xf2u /* established */
#define DS1685_UPDATE_LEAD_US 0xf4u /* established */

#endif /* HW_DS1685_REGS_H */
