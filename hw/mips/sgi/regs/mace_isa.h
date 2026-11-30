/* generated from devices/mace_isa/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 26801b78488e46c8086b5b00826b22dd1f6d43ee54e419bc7813a08fb73f84e5 */
/* O2 MACE ISA control block: ring base, miscellaneous control, interrupt status
 * and mask, DP-RAM and parallel DMA */
/* Names are MACE_ISA_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_ISA_REGS_H
#define HW_MACE_ISA_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_ISA_RINGBASE; Linux asm/ip32/mace.h struct mace_isactrl ringbase) */
REG64(MACE_ISA_RINGBASE, 0x0)
#define MACE_ISA_RINGBASE_RESET 0x1ull /* established */
FIELD(MACE_ISA_RINGBASE, DMA_RING_BASE, 15, 17) /* established */
FIELD(MACE_ISA_RINGBASE, EXT_RESET, 0, 1) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_isactrl
 * misc; NetBSD sys/arch/sgimips/mace/macereg.h MACE_ISA_FLASH_NIC_REG) */
REG64(MACE_ISA_MISC, 0x8)
#define MACE_ISA_MISC_RESET 0x20ull /* established */
FIELD(MACE_ISA_MISC, SA20_ENABLE, 8, 1) /* established */
FIELD(MACE_ISA_MISC, TEST_UST_TIMER, 7, 1) /* established */
FIELD(MACE_ISA_MISC, DP_RAM_ENABLE, 6, 1) /* established */
FIELD(MACE_ISA_MISC, LED_GREEN, 5, 1) /* established */
FIELD(MACE_ISA_MISC, LED_RED, 4, 1) /* established */
FIELD(MACE_ISA_MISC, NIC_DATA, 3, 1) /* established */
FIELD(MACE_ISA_MISC, NIC_DEASSERT, 2, 1) /* established */
FIELD(MACE_ISA_MISC, PWD_CLEAR, 1, 1) /* established */
FIELD(MACE_ISA_MISC, FLASH_WE, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_ISA_INT_STATUS; Linux asm/ip32/mace.h struct mace_isactrl istat) */
REG64(MACE_ISA_INT_STATUS, 0x10)
FIELD(MACE_ISA_INT_STATUS, SERIAL_B_RX_OVERRUN, 31, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_B_RX_THRESHOLD, 30, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_B_TX_ERROR, 29, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_B_TX_PAIR, 28, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_B_TX_THRESHOLD, 27, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_B, 26, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_A_RX_OVERRUN, 25, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_A_RX_THRESHOLD, 24, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_A_TX_ERROR, 23, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_A_TX_PAIR, 22, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_A_TX_THRESHOLD, 21, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, SERIAL_A, 20, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, TIMER_COMPARE2, 15, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, TIMER_COMPARE1, 14, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, TIMER_COMPARE0, 13, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, PS2_MOUSE_POLL, 12, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, PS2_MOUSE_IRQ, 11, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, PS2_KBD_POLL, 10, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, PS2_KBD_IRQ, 9, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, RTC, 8, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_PLAYBACK2_ERROR, 7, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_PLAYBACK2_THRESHOLD, 6, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_PLAYBACK1_ERROR, 5, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_PLAYBACK1_THRESHOLD, 4, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_CAPTURE_OVERFLOW, 3, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_CAPTURE_THRESHOLD, 2, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_VOLUME, 1, 1) /* established */
FIELD(MACE_ISA_INT_STATUS, AUDIO_CODEC_MASK, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_ISA_INT_MASK; Linux asm/ip32/mace.h struct mace_isactrl imask) */
REG64(MACE_ISA_INT_MASK, 0x18)

/* established; name source: public (Linux asm/ip32/mace.h struct mace_isactrl
 * dp_ram) */
REG64(MACE_ISA_DP_RAM, 0x2000)
#define MACE_ISA_DP_RAM_COUNT 1024
#define MACE_ISA_DP_RAM_STRIDE 0x8

/* established; name source: ours (Descriptive spelling of the specification
 * title Parallel Context A (table 52); Linux prints context_a in struct
 * mace_parport) */
REG64(MACE_ISA_PAR_CONTEXT_A, 0x4000)
FIELD(MACE_ISA_PAR_CONTEXT_A, LAST, 63, 1) /* established */
FIELD(MACE_ISA_PAR_CONTEXT_A, LENGTH, 32, 12) /* established */
FIELD(MACE_ISA_PAR_CONTEXT_A, BASE_ADDRESS, 0, 32) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * title Parallel Context B (table 52); Linux prints context_b in struct
 * mace_parport) */
REG64(MACE_ISA_PAR_CONTEXT_B, 0x4008)
FIELD(MACE_ISA_PAR_CONTEXT_B, LAST, 63, 1) /* established */
FIELD(MACE_ISA_PAR_CONTEXT_B, LENGTH, 32, 12) /* established */
FIELD(MACE_ISA_PAR_CONTEXT_B, BASE_ADDRESS, 0, 32) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * title Parallel Cntl/Status (table 52); Linux prints cntlstat in struct
 * mace_parport) */
REG64(MACE_ISA_PAR_CNTL_STAT, 0x4010)
#define MACE_ISA_PAR_CNTL_STAT_RESET 0x4ull /* established */
FIELD(MACE_ISA_PAR_CNTL_STAT, CONTEXT_A_VALID, 4, 1) /* established */
FIELD(MACE_ISA_PAR_CNTL_STAT, CONTEXT_B_VALID, 3, 1) /* established */
FIELD(MACE_ISA_PAR_CNTL_STAT, RESET, 2, 1) /* established */
FIELD(MACE_ISA_PAR_CNTL_STAT, DMA_ENABLE, 1, 1) /* established */
FIELD(MACE_ISA_PAR_CNTL_STAT, DIRECTION, 0, 1) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * title Parallel Diagnostic (table 52); Linux prints diagnostic in struct
 * mace_parport) */
REG64(MACE_ISA_PAR_DIAGNOSTIC, 0x4018)
#define MACE_ISA_PAR_DIAGNOSTIC_RESET 0x0ull /* established */
FIELD(MACE_ISA_PAR_DIAGNOSTIC, COUNTER, 2, 12) /* established */
FIELD(MACE_ISA_PAR_DIAGNOSTIC, CONTEXT_ACTIVE, 1, 1) /* established */
FIELD(MACE_ISA_PAR_DIAGNOSTIC, CONTEXT_IN_USE, 0, 1) /* established */

#define MACE_ISA_BASE 0x1f310000u /* established */

#endif /* HW_MACE_ISA_REGS_H */
