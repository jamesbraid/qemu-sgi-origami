/* generated from devices/mace_audio/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 fd4fb731641d0818f9113349d8f9909f08b6bdc997b29626ae63661981e8d52f */
/* O2 MACE audio interface: codec command, stereo DMA ring control and pointers
 */
/* Names are MACE_AUDIO_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_AUDIO_REGS_H
#define HW_MACE_AUDIO_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (NetBSD sys/arch/sgimips/mace/mavbreg.h
 * MAVB_CONTROL; Linux asm/ip32/mace.h struct mace_audio control) */
REG64(MACE_AUDIO_CONTROL, 0x0)
#define MACE_AUDIO_CONTROL_RESET 0x1ull /* established */
FIELD(MACE_AUDIO_CONTROL, VOLUME_EDGE_24, 24, 1) /* established */
FIELD(MACE_AUDIO_CONTROL, VOLUME_EDGE_23, 23, 1) /* established */
FIELD(MACE_AUDIO_CONTROL, PLAYBACK2_READ_ALIAS, 16, 7) /* established */
FIELD(MACE_AUDIO_CONTROL, PLAYBACK1_READ_ALIAS, 9, 7) /* established */
FIELD(MACE_AUDIO_CONTROL, CAPTURE_WRITE_ALIAS, 2, 7) /* established */
FIELD(MACE_AUDIO_CONTROL, CODEC_PRESENT, 1, 1) /* established */
FIELD(MACE_AUDIO_CONTROL, CODEC_RESET, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/mavbreg.h
 * MAVB_CODEC_CONTROL; Linux asm/ip32/mace.h struct mace_audio codec_control) */
REG64(MACE_AUDIO_CODEC_CONTROL, 0x8)
#define MACE_AUDIO_CODEC_CONTROL_RESET 0x10000ull /* established */
FIELD(MACE_AUDIO_CODEC_CONTROL, CODEC_ADDRESS, 17, 7) /* established */
FIELD(MACE_AUDIO_CODEC_CONTROL, CODEC_DIRECTION, 16, 1) /* established */
#define MACE_AUDIO_CODEC_CONTROL_CODEC_DIRECTION_WRITE 0 /* established */
#define MACE_AUDIO_CODEC_CONTROL_CODEC_DIRECTION_READ 1 /* established */
FIELD(MACE_AUDIO_CODEC_CONTROL, CODEC_WORD, 0, 16) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_audio
 * codec_mask) */
REG64(MACE_AUDIO_CODEC_MASK, 0x10)
#define MACE_AUDIO_CODEC_MASK_RESET 0x0ull /* established */
FIELD(MACE_AUDIO_CODEC_MASK, MASK, 0, 16) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_audio
 * codec_read; NetBSD sys/arch/sgimips/mace/mavbreg.h MAVB_CODEC_STATUS) */
REG64(MACE_AUDIO_CODEC_READ, 0x18)
#define MACE_AUDIO_CODEC_READ_RESET 0x0ull /* established */
FIELD(MACE_AUDIO_CODEC_READ, WORD, 0, 16) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_audio
 * chan[].control; NetBSD sys/arch/sgimips/mace/mavbreg.h MAVB_CHANNEL1_CONTROL
 * to MAVB_CHANNEL3_CONTROL) */
REG64(MACE_AUDIO_CHANNEL_CONTROL, 0x20)
#define MACE_AUDIO_CHANNEL_CONTROL_COUNT 3
#define MACE_AUDIO_CHANNEL_CONTROL_STRIDE 0x20
#define MACE_AUDIO_CHANNEL_CONTROL_RESET 0x400ull /* established */
FIELD(MACE_AUDIO_CHANNEL_CONTROL, CHANNEL_RESET, 10, 1) /* established */
FIELD(MACE_AUDIO_CHANNEL_CONTROL, DMA_ENABLE, 9, 1) /* established */
FIELD(MACE_AUDIO_CHANNEL_CONTROL, THRESHOLD, 5, 3) /* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_OFF 0 /* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_DEPTH_QUARTER 1 /* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_DEPTH_HALF 2 /* established */
/* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_DEPTH_THREE_QUARTER 3
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_EMPTY 4 /* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_NOT_EMPTY 5 /* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_FULL 6 /* established */
#define MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_NOT_FULL 7 /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_audio
 * chan[].read_ptr; NetBSD sys/arch/sgimips/mace/mavbreg.h
 * MAVB_CHANNEL1_READ_PTR, MAVB_CHANNEL2_READ_PTR) */
REG64(MACE_AUDIO_CHANNEL_READ_PTR, 0x28)
#define MACE_AUDIO_CHANNEL_READ_PTR_COUNT 3
#define MACE_AUDIO_CHANNEL_READ_PTR_STRIDE 0x20
#define MACE_AUDIO_CHANNEL_READ_PTR_RESET 0x0ull /* established */
FIELD(MACE_AUDIO_CHANNEL_READ_PTR, BLOCK_INDEX, 5, 7) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_audio
 * chan[].write_ptr; NetBSD sys/arch/sgimips/mace/mavbreg.h
 * MAVB_CHANNEL1_WRITE_PTR, MAVB_CHANNEL2_WRITE_PTR) */
REG64(MACE_AUDIO_CHANNEL_WRITE_PTR, 0x30)
#define MACE_AUDIO_CHANNEL_WRITE_PTR_COUNT 3
#define MACE_AUDIO_CHANNEL_WRITE_PTR_STRIDE 0x20
#define MACE_AUDIO_CHANNEL_WRITE_PTR_RESET 0x0ull /* established */
FIELD(MACE_AUDIO_CHANNEL_WRITE_PTR, BLOCK_INDEX, 5, 7) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_audio
 * chan[].depth; NetBSD sys/arch/sgimips/mace/mavbreg.h MAVB_CHANNEL1_DEPTH,
 * MAVB_CHANNEL2_DEPTH) */
REG64(MACE_AUDIO_CHANNEL_DEPTH, 0x38)
#define MACE_AUDIO_CHANNEL_DEPTH_COUNT 3
#define MACE_AUDIO_CHANNEL_DEPTH_STRIDE 0x20
#define MACE_AUDIO_CHANNEL_DEPTH_RESET 0x0ull /* established */
FIELD(MACE_AUDIO_CHANNEL_DEPTH, BLOCKS, 5, 7) /* established */

#define MACE_AUDIO_BASE 0x1f300000u /* established */

#endif /* HW_MACE_AUDIO_REGS_H */
