/* generated from devices/mace_uart/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 44bd198b84a94775480bb82080661f75c0f85e570a972e202e1c92da4e1cf335 */
/* O2 MACE external 16550-compatible serial port: modem control and scratch
 * registers */
/* Names are MACE_UART_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_UART_REGS_H
#define HW_MACE_UART_REGS_H

#include "hw/core/registerfields.h"

REG8(MACE_UART_MCR, 0x400) /* inferred */
#define MACE_UART_MCR_RESET 0x0u /* inferred */
FIELD(MACE_UART_MCR, EXT_INT_ENABLE, 3, 1) /* inferred */

REG8(MACE_UART_SCRATCH, 0x700) /* inferred */

#define MACE_UART_REG_STRIDE 0x100u /* established */
#define MACE_UART_SERIAL_A_BASE 0x1f390000u /* established */
#define MACE_UART_SERIAL_B_BASE 0x1f398000u /* established */

#endif /* HW_MACE_UART_REGS_H */
