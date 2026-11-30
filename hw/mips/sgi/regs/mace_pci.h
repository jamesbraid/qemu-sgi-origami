/* generated from devices/mace_pci/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 a4ec575415d24ad2f4ef4a6ac2c95ab8b543400c4d5d5516e81c0abdeaacd74d */
/* O2 MACE PCI host bridge control registers */
/* Names are MACE_PCI_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_PCI_REGS_H
#define HW_MACE_PCI_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_PCI_ERROR_ADDR; Linux asm/ip32/mace.h struct mace_pci error_addr) */
REG32(MACE_PCI_ERROR_ADDR, 0x0)
#define MACE_PCI_ERROR_ADDR_RESET 0x0u /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_PCI_ERROR_FLAGS; Linux asm/ip32/mace.h struct mace_pci error) */
REG32(MACE_PCI_ERROR_FLAGS, 0x4)
#define MACE_PCI_ERROR_FLAGS_RESET 0x6u /* established */
FIELD(MACE_PCI_ERROR_FLAGS, MASTER_ABORT, 31, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, TARGET_ABORT, 30, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, DATA_PARITY, 29, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, RETRY, 28, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, ILLEGAL_HOST_TRANSACTION, 27, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, SYSTEM_ERROR, 26, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, INTERRUPT_TEST, 25, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, PARITY, 24, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, READ_BUFFER_OVERRUN, 23, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, SIGNALED_SYSTEM_ERROR, 22, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, MEMORY_SPACE_ADDR, 21, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, CONFIG_SPACE_ADDR, 20, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, MASTER_ABORT_ADDR, 19, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, ERROR_ADDR_TARGET_ABORT, 18, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, ERROR_ADDR_DATA_PARITY, 17, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, ERROR_ADDR_RETRY, 16, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, SIGNALED_TARGET_ABORT, 4, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, DEVSEL_TIMING, 2, 2) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, FAST_BACK_TO_BACK, 1, 1) /* established */
FIELD(MACE_PCI_ERROR_FLAGS, CAPABLE_66MHZ, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_PCI_CONTROL; Linux asm/ip32/mace.h struct mace_pci control) */
REG32(MACE_PCI_CONTROL, 0x8)
#define MACE_PCI_CONTROL_RESET 0x0u /* established */
FIELD(MACE_PCI_CONTROL, ERROR_ENABLE, 24, 8) /* established */
FIELD(MACE_PCI_CONTROL, READ_BUFFER_INVAL, 16, 8) /* established */
FIELD(MACE_PCI_CONTROL, PARK_LAST_IN_USE, 15, 1) /* established */
FIELD(MACE_PCI_CONTROL, ARB_N5, 14, 1) /* established */
FIELD(MACE_PCI_CONTROL, ARB_N4, 13, 1) /* established */
FIELD(MACE_PCI_CONTROL, ARB_N3, 12, 1) /* established */
FIELD(MACE_PCI_CONTROL, READ_MULTIPLE, 11, 1) /* established */
FIELD(MACE_PCI_CONTROL, PARITY_RESPONSE, 10, 1) /* established */
FIELD(MACE_PCI_CONTROL, ARB_N6, 9, 1) /* established */
FIELD(MACE_PCI_CONTROL, SERR_ENABLE, 8, 1) /* established */
FIELD(MACE_PCI_CONTROL, IRQ_ENABLE, 0, 8) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_pci rev;
 * NetBSD sys/arch/sgimips/mace/macereg.h MACE_PCI_REV_INFO_R (read) and
 * MACE_PCI_FLUSH_W (write)) */
REG32(MACE_PCI_REV, 0xc)

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_PCI_CONFIG_ADDR; Linux asm/ip32/mace.h struct mace_pci config_addr; MACE
 * I/O ASIC Specification, chip revision 2.0, table 82 (CONFIG_ADDRESS)) */
REG32(MACE_PCI_CONFIG_ADDR, 0xcf8)

/* established; name source: public (NetBSD sys/arch/sgimips/mace/macereg.h
 * MACE_PCI_CONFIG_DATA; Linux asm/ip32/mace.h struct mace_pci config_data; MACE
 * I/O ASIC Specification, chip revision 2.0, table 82 (CONFIG_DATA)) */
REG32(MACE_PCI_CONFIG_DATA, 0xcfc)

#define MACE_PCI_BASE 0x1f080000u /* established */

#endif /* HW_MACE_PCI_REGS_H */
