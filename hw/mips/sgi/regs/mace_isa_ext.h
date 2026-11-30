/* generated from devices/mace_isa_ext/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 0492c01116b988804a150b9ced6f69004851d15107c3c262332d48d6e5bc874d */
/* O2 MACE external ISA space: parallel port, ECP registers and calendar clock
 */
/* Names are MACE_ISA_EXT_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_ISA_EXT_REGS_H
#define HW_MACE_ISA_EXT_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (Linux asm/ip32/mace.h struct mace_isa
 * parallel; NetBSD sys/arch/sgimips/mace/macereg.h MACE_ISA_EPP_BASE) */
REG8(MACE_ISA_EXT_PARALLEL, 0x0)

REG8(MACE_ISA_EXT_PARALLEL_100, 0x100) /* established */

REG8(MACE_ISA_EXT_PARALLEL_200, 0x200) /* established */

REG8(MACE_ISA_EXT_PARALLEL_300, 0x300) /* established */

REG8(MACE_ISA_EXT_PARALLEL_400, 0x400) /* established */

/* established; name source: ours (The block offset joined to the name Linux
 * asm/ip32/mace.h struct mace_isa gives the ECP region (ecp1284) and NetBSD
 * MACE_ISA_ECP_BASE; neither prints a name for this register) */
REG8(MACE_ISA_EXT_ECP1284_8200, 0x8200)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_SECS)
 */
REG8(MACE_ISA_EXT_RTC_SECS, 0x20000)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_SECS_ALARM) */
REG8(MACE_ISA_EXT_RTC_SECS_ALARM, 0x20100)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_MINS)
 */
REG8(MACE_ISA_EXT_RTC_MINS, 0x20200)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_MINS_ALARM) */
REG8(MACE_ISA_EXT_RTC_MINS_ALARM, 0x20300)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_HRS) */
REG8(MACE_ISA_EXT_RTC_HRS, 0x20400)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_HRS_ALARM) */
REG8(MACE_ISA_EXT_RTC_HRS_ALARM, 0x20500)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_WDAY)
 */
REG8(MACE_ISA_EXT_RTC_WDAY, 0x20600)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_MDAY)
 */
REG8(MACE_ISA_EXT_RTC_MDAY, 0x20700)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_MONTH)
 */
REG8(MACE_ISA_EXT_RTC_MONTH, 0x20800)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_YEAR)
 */
REG8(MACE_ISA_EXT_RTC_YEAR, 0x20900)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_CTRL_A)
 */
REG8(MACE_ISA_EXT_RTC_CTRL_A, 0x20a00)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_CTRL_B)
 */
REG8(MACE_ISA_EXT_RTC_CTRL_B, 0x20b00)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock) RTC_CTRL_C)
 */
REG8(MACE_ISA_EXT_RTC_CTRL_C, 0x20c00)

REG8(MACE_ISA_EXT_RTC, 0x20e00) /* established */

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_CENTURY) */
REG8(MACE_ISA_EXT_RTC_CENTURY, 0x24800)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_MDAY_ALARM) */
REG8(MACE_ISA_EXT_RTC_MDAY_ALARM, 0x24900)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_EXT_CTRL_4A) */
REG8(MACE_ISA_EXT_RTC_EXT_CTRL_4A, 0x24a00)

/* established; name source: public (Linux include/linux/rtc/ds1685.h (the
 * DS1685 register index is the offset divided by 0x100, the register step Linux
 * arch/mips/sgi-ip32/ip32-platform.c gives the MACE calendar clock)
 * RTC_EXT_CTRL_4B) */
REG8(MACE_ISA_EXT_RTC_EXT_CTRL_4B, 0x24b00)

#define MACE_ISA_EXT_BASE 0x1f380000u /* established */
#define MACE_ISA_EXT_ECP_BASE 0x1f388000u /* established */
#define MACE_ISA_EXT_REG_STRIDE 0x100u /* established */
#define MACE_ISA_EXT_RTC_BASE 0x1f3a0000u /* established */

#endif /* HW_MACE_ISA_EXT_REGS_H */
