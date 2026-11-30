/* generated from devices/mace_timer/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 9c0687285391db171ffede22f9e009b7a8e71312fe1baafe678948a36f02caf5 */
/* O2 MACE free-running counter, three compare registers and audio and video
 * time stamps */
/* Names are MACE_TIMER_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_TIMER_REGS_H
#define HW_MACE_TIMER_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * ust; NetBSD sys/arch/sgimips/mace/macereg.h MACE_UST) */
REG64(MACE_TIMER_UST, 0x0)
#define MACE_TIMER_UST_RESET 0x0ull /* established */
FIELD(MACE_TIMER_UST, COUNT, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * compare1; NetBSD sys/arch/sgimips/mace/macereg.h MACE_COMPARE1) */
REG64(MACE_TIMER_COMPARE1, 0x8)
FIELD(MACE_TIMER_COMPARE1, VALUE, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * compare2; NetBSD sys/arch/sgimips/mace/macereg.h MACE_COMPARE2) */
REG64(MACE_TIMER_COMPARE2, 0x10)
FIELD(MACE_TIMER_COMPARE2, VALUE, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * compare3; NetBSD sys/arch/sgimips/mace/macereg.h MACE_COMPARE3) */
REG64(MACE_TIMER_COMPARE3, 0x18)
FIELD(MACE_TIMER_COMPARE3, VALUE, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * audio_in; NetBSD sys/arch/sgimips/mace/macereg.h MACE_AIN_MSC_UST) */
REG64(MACE_TIMER_AUDIO_IN, 0x20)
FIELD(MACE_TIMER_AUDIO_IN, UST, 32, 32) /* established */
FIELD(MACE_TIMER_AUDIO_IN, MSC, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * audio_out1; NetBSD sys/arch/sgimips/mace/macereg.h MACE_AOUT1_MSC_UST) */
REG64(MACE_TIMER_AUDIO_OUT1, 0x28)
FIELD(MACE_TIMER_AUDIO_OUT1, UST, 32, 32) /* established */
FIELD(MACE_TIMER_AUDIO_OUT1, MSC, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * audio_out2; NetBSD sys/arch/sgimips/mace/macereg.h MACE_AOUT2_MSC_UST) */
REG64(MACE_TIMER_AUDIO_OUT2, 0x30)
FIELD(MACE_TIMER_AUDIO_OUT2, UST, 32, 32) /* established */
FIELD(MACE_TIMER_AUDIO_OUT2, MSC, 0, 32) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * video_in1; NetBSD sys/arch/sgimips/mace/macereg.h MACE_VIN1_MSC_UST) */
REG64(MACE_TIMER_VIDEO_IN1, 0x38)
FIELD(MACE_TIMER_VIDEO_IN1, UST, 32, 32) /* established */
FIELD(MACE_TIMER_VIDEO_IN1, FRAME_COUNT, 1, 31) /* established */
FIELD(MACE_TIMER_VIDEO_IN1, FIELD_ID, 0, 1) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * video_in2; NetBSD sys/arch/sgimips/mace/macereg.h MACE_VIN2_MSC_UST) */
REG64(MACE_TIMER_VIDEO_IN2, 0x40)
FIELD(MACE_TIMER_VIDEO_IN2, UST, 32, 32) /* established */
FIELD(MACE_TIMER_VIDEO_IN2, FRAME_COUNT, 1, 31) /* established */
FIELD(MACE_TIMER_VIDEO_IN2, FIELD_ID, 0, 1) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_timers
 * video_out; NetBSD sys/arch/sgimips/mace/macereg.h MACE_VOUT_MSC_UST) */
REG64(MACE_TIMER_VIDEO_OUT, 0x48)
FIELD(MACE_TIMER_VIDEO_OUT, UST, 32, 32) /* established */
FIELD(MACE_TIMER_VIDEO_OUT, FRAME_COUNT, 1, 31) /* established */
FIELD(MACE_TIMER_VIDEO_OUT, FIELD_ID, 0, 1) /* established */

#define MACE_TIMER_BASE 0x1f340000u /* established */
#define MACE_TIMER_COMPARE1_ALIAS 0x1f350000u /* established */
#define MACE_TIMER_COMPARE2_ALIAS 0x1f360000u /* established */
#define MACE_TIMER_COMPARE3_ALIAS 0x1f370000u /* established */
#define MACE_TIMER_VIN1_MSC_UST_OFF 0x38u /* established */
#define MACE_TIMER_VIN2_MSC_UST_OFF 0x40u /* established */
#define MACE_TIMER_VOUT_MSC_UST_OFF 0x48u /* established */

#endif /* HW_MACE_TIMER_REGS_H */
