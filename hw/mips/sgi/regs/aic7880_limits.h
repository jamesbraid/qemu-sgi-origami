/* generated from devices/aic7880/registers-extra.toml by defs-gen - do not
 * edit, change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 9aba5c9828877637d1ac2506f37913f981c38b7612f553b391e6130568822e3b */
/* Adaptec AIC-7880 SCSI controller on the O2: identity and storage sizes */
/* Names are AIC7880_LIMITS_*; name source: ours. */
#ifndef HW_AIC7880_LIMITS_REGS_H
#define HW_AIC7880_LIMITS_REGS_H

#include "hw/core/registerfields.h"

#define AIC7880_LIMITS_DATA_FIFO_BYTES 0x100u /* inferred */
#define AIC7880_LIMITS_PCI_DEVICE_ID 0x8078u /* established */
#define AIC7880_LIMITS_PCI_VENDOR_ID 0x9004u /* established */
#define AIC7880_LIMITS_QUEUE_ENTRIES_EXTERNAL 0xffu /* inferred */
#define AIC7880_LIMITS_QUEUE_ENTRIES_INTERNAL 0x10u /* inferred */
#define AIC7880_LIMITS_REGISTER_BLOCK_BYTES 0x100u /* inferred */
#define AIC7880_LIMITS_SCB_PAGES_EXTERNAL_MAX 0x100u /* inferred */
#define AIC7880_LIMITS_SCB_PAGES_INTERNAL 0x10u /* inferred */
#define AIC7880_LIMITS_SCB_PAGE_BYTES 0x20u /* inferred */
#define AIC7880_LIMITS_SCRATCH_RAM_BYTES 0x40u /* inferred */
#define AIC7880_LIMITS_SCSI_FIFO_BYTES 0x10u /* inferred */
#define AIC7880_LIMITS_SEQUENCER_WORDS 0x200u /* inferred */
#define AIC7880_LIMITS_SEQUENCER_WORD_BITS 0x1du /* inferred */
#define AIC7880_LIMITS_SEQUENCER_WORD_BYTES 0x4u /* inferred */

#endif /* HW_AIC7880_LIMITS_REGS_H */
