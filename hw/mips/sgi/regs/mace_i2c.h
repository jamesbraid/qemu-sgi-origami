/* generated from devices/mace_i2c/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 f0218df77e6cc4e6833b3077b971708dfceab1f4e4adedef8240d601ed0fbbe1 */
/* O2 MACE two-wire (I2C) bus interface */
/* Names are MACE_I2C_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_I2C_REGS_H
#define HW_MACE_I2C_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (Linux asm/ip32/mace.h struct mace_i2c
 * config) */
REG64(MACE_I2C_CONFIG, 0x0)
FIELD(MACE_I2C_CONFIG, CLOCK_IN, 5, 1) /* established */
FIELD(MACE_I2C_CONFIG, DATA_IN, 4, 1) /* established */
FIELD(MACE_I2C_CONFIG, CLOCK_PIN_OVERRIDE, 3, 1) /* established */
FIELD(MACE_I2C_CONFIG, DATA_PIN_OVERRIDE, 2, 1) /* established */
FIELD(MACE_I2C_CONFIG, FAST_MODE, 1, 1) /* established */
FIELD(MACE_I2C_CONFIG, RESET, 0, 1) /* established */

REG64(MACE_I2C_CONFIG_ALIAS, 0x8) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_i2c
 * control; MACE I/O ASIC Specification, chip revision 2.0, table 76 (Control &
 * Status)) */
REG64(MACE_I2C_CONTROL, 0x10)
#define MACE_I2C_CONTROL_RESET 0x0ull /* established */
FIELD(MACE_I2C_CONTROL, BUS_ERROR, 7, 1) /* established */
FIELD(MACE_I2C_CONTROL, ACK_MISSING, 5, 1) /* established */
FIELD(MACE_I2C_CONTROL, TRANSFER_BUSY, 4, 1) /* established */
FIELD(MACE_I2C_CONTROL, HOLD, 2, 1) /* established */
FIELD(MACE_I2C_CONTROL, DIRECTION, 1, 1) /* established */
FIELD(MACE_I2C_CONTROL, FORCE_IDLE, 0, 1) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_i2c data;
 * MACE I/O ASIC Specification, chip revision 2.0, table 76 (Data)) */
REG64(MACE_I2C_DATA, 0x18)
#define MACE_I2C_DATA_RESET 0x0ull /* established */
FIELD(MACE_I2C_DATA, BYTE, 0, 8) /* established */

#define MACE_I2C_BASE 0x1f330000u /* established */

#endif /* HW_MACE_I2C_REGS_H */
