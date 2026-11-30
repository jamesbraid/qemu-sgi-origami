/* generated from devices/mace_ethernet/registers.toml by defs-gen - do not
 * edit, change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 8dfb1f841e4724d2c458055146b136ac3524132411071be855097efaf3f0660f */
/* O2 MACE Fast-Ethernet block: registers, DMA message formats and diagnostic
 * port */
/* Names are MACE_ETHERNET_*; name source: ours (A register carries name_source
 * public when its own name is the spelling a public document prints: the NetBSD
 * sgimips MACE headers, the Linux ip32 mace.h, the Linux rtc-ds1685 header or a
 * specification register name. Field, enum and constant names are our
 * descriptive spellings, from the specification text unless an item says
 * otherwise.). */
#ifndef HW_MACE_ETHERNET_REGS_H
#define HW_MACE_ETHERNET_REGS_H

#include "hw/core/registerfields.h"

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_MAC_CONTROL; Linux asm/ip32/mace.h struct mace_ethernet mac_ctrl) */
REG64(MACE_ETHERNET_MAC_CONTROL, 0x0)
#define MACE_ETHERNET_MAC_CONTROL_RESET 0x20000001ull /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, REVISION, 29, 3) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, IPG_R2, 22, 7) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, IPG_R1, 15, 7) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, IPG_T, 8, 7) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, LINK_FAILURE_ENABLE, 7, 1) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, DEST_FILTER_MODE, 5, 2) /* established */
/* established */
#define MACE_ETHERNET_MAC_CONTROL_DEST_FILTER_MODE_PHYSICAL_ONLY 0
/* established */
#define MACE_ETHERNET_MAC_CONTROL_DEST_FILTER_MODE_PHYSICAL_BROADCAST_MULTICAST 1
/* established */
#define MACE_ETHERNET_MAC_CONTROL_DEST_FILTER_MODE_PHYSICAL_BROADCAST_ALL_MULTICAST 2
#define MACE_ETHERNET_MAC_CONTROL_DEST_FILTER_MODE_ANY_PACKET 3 /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, M10T_SIA_SELECT, 4, 1) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, SPEED_100, 3, 1) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, LOOPBACK_INTERNAL, 2, 1) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, FULL_DUPLEX, 1, 1) /* established */
FIELD(MACE_ETHERNET_MAC_CONTROL, CORE_RESET, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_INT_STATUS; MACE I/O ASIC Specification, chip revision 2.0, table 37
 * (Interrupt Status)) */
REG64(MACE_ETHERNET_INT_STATUS, 0x8)
#define MACE_ETHERNET_INT_STATUS_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_INT_STATUS, MULTICAST_HASH_OUTPUT, 30, 1) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, RX_SEQUENCE, 25, 5) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, TX_READ_POINTER, 16, 9) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, RX_CLUSTER_READ_POINTER, 8, 5) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, RX_DMA_FIFO_OVERFLOW, 7, 1) /* established */
/* established */
FIELD(MACE_ETHERNET_INT_STATUS, RX_CLUSTER_FIFO_UNDERFLOW, 6, 1)
FIELD(MACE_ETHERNET_INT_STATUS, RX_THRESHOLD, 5, 1) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, TX_ABORT, 4, 1) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, TX_MEMORY_ERROR, 3, 1) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, TX_LINK_FAILURE, 2, 1) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, TX_USER_REQUEST, 1, 1) /* established */
FIELD(MACE_ETHERNET_INT_STATUS, TX_RING_EMPTY, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_DMA_CONTROL; Linux asm/ip32/mace.h struct mace_ethernet dma_ctrl) */
REG64(MACE_ETHERNET_DMA_CONTROL, 0x10)
#define MACE_ETHERNET_DMA_CONTROL_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, RX_DMA_ENABLE, 15, 1) /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, RX_START_OFFSET, 12, 3) /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, RX_GATHER_ENABLE, 11, 1) /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, RX_RUNT_ENABLE, 10, 1) /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, RX_INTERRUPT_ENABLE, 9, 1) /* inferred */
FIELD(MACE_ETHERNET_DMA_CONTROL, RX_INTERRUPT_THRESHOLD, 4, 5) /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, TX_RING_SIZE, 2, 2) /* established */
#define MACE_ETHERNET_DMA_CONTROL_TX_RING_SIZE_KIB8 0 /* established */
#define MACE_ETHERNET_DMA_CONTROL_TX_RING_SIZE_KIB16 1 /* established */
#define MACE_ETHERNET_DMA_CONTROL_TX_RING_SIZE_KIB32 2 /* established */
#define MACE_ETHERNET_DMA_CONTROL_TX_RING_SIZE_KIB64 3 /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, TX_DMA_ENABLE, 1, 1) /* established */
FIELD(MACE_ETHERNET_DMA_CONTROL, TX_INTERRUPT_ENABLE, 0, 1) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_TIMER; Linux asm/ip32/mace.h struct mace_ethernet timer) */
REG64(MACE_ETHERNET_TIMER, 0x18)
#define MACE_ETHERNET_TIMER_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_TIMER, COUNT, 0, 6) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * title Transmit Interrupt Alias (table 37); NetBSD prints MEC_TX_ALIAS and
 * Linux tx_int_al) */
REG64(MACE_ETHERNET_TX_INT_ALIAS, 0x20)
#define MACE_ETHERNET_TX_INT_ALIAS_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_TX_INT_ALIAS, TX_INTERRUPT_ENABLE, 0, 1) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * title Receive Interrupt Alias (table 37); NetBSD prints MEC_RX_ALIAS and
 * Linux rx_int_al) */
REG64(MACE_ETHERNET_RX_INT_ALIAS, 0x28)
#define MACE_ETHERNET_RX_INT_ALIAS_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_RX_INT_ALIAS, RX_INTERRUPT_ENABLE, 9, 1) /* inferred */
FIELD(MACE_ETHERNET_RX_INT_ALIAS, RX_INTERRUPT_THRESHOLD, 4, 5) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_TX_RING_PTR and MEC_TX_RING_PTR_ALIAS) */
REG64(MACE_ETHERNET_TX_RING_PTR, 0x30)
#define MACE_ETHERNET_TX_RING_PTR_COUNT 2
#define MACE_ETHERNET_TX_RING_PTR_STRIDE 0x8
#define MACE_ETHERNET_TX_RING_PTR_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_TX_RING_PTR, READ_POINTER, 16, 9) /* established */
FIELD(MACE_ETHERNET_TX_RING_PTR, WRITE_POINTER, 0, 9) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_RX_FIFO, MEC_RX_FIFO_ALIAS1 and MEC_RX_FIFO_ALIAS2; Linux asm/ip32/mace.h
 * struct mace_ethernet rx_buff; MACE I/O ASIC Specification, chip revision 2.0,
 * table 37 (RX mcl FIFO w/r/d)) */
REG64(MACE_ETHERNET_RX_FIFO, 0x40)
#define MACE_ETHERNET_RX_FIFO_COUNT 3
#define MACE_ETHERNET_RX_FIFO_STRIDE 0x8
#define MACE_ETHERNET_RX_FIFO_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_RX_FIFO, WRITE_GENERATION, 20, 1) /* inferred */
FIELD(MACE_ETHERNET_RX_FIFO, WRITE_INDEX, 16, 4) /* established */
FIELD(MACE_ETHERNET_RX_FIFO, READ_GENERATION, 12, 1) /* inferred */
FIELD(MACE_ETHERNET_RX_FIFO, READ_INDEX, 8, 4) /* established */
FIELD(MACE_ETHERNET_RX_FIFO, COUNT, 0, 5) /* established */

/* established; name source: ours (Descriptive spelling of the specification
 * title Interrupt Request (table 37); NetBSD prints MEC_IRQ_VECTOR) */
REG64(MACE_ETHERNET_INT_REQUEST, 0x58)
FIELD(MACE_ETHERNET_INT_REQUEST, WRITE_ENABLE, 16, 16) /* inferred */
FIELD(MACE_ETHERNET_INT_REQUEST, VALUE, 0, 16) /* inferred */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_PHY_DATA; Linux asm/ip32/mace.h struct mace_ethernet phy_data) */
REG64(MACE_ETHERNET_PHY_DATA, 0x60)
#define MACE_ETHERNET_PHY_DATA_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_PHY_DATA, BUSY, 16, 1) /* established */
FIELD(MACE_ETHERNET_PHY_DATA, DATA, 0, 16) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_PHY_ADDRESS) */
REG64(MACE_ETHERNET_PHY_ADDRESS, 0x68)
#define MACE_ETHERNET_PHY_ADDRESS_RESET 0x0ull /* established */
FIELD(MACE_ETHERNET_PHY_ADDRESS, DEVICE_ADDRESS, 5, 5) /* established */
FIELD(MACE_ETHERNET_PHY_ADDRESS, REGISTER_ADDRESS, 0, 5) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_PHY_READ_INITIATE) */
REG64(MACE_ETHERNET_PHY_READ_INITIATE, 0x70)
FIELD(MACE_ETHERNET_PHY_READ_INITIATE, START, 0, 1) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_ethernet
 * backoff_seed) */
REG64(MACE_ETHERNET_BACKOFF_SEED, 0x78)
FIELD(MACE_ETHERNET_BACKOFF_SEED, SEED, 0, 11) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_STATION) */
REG64(MACE_ETHERNET_STATION, 0xa0)
FIELD(MACE_ETHERNET_STATION, ADDRESS_BYTE_5, 40, 8) /* established */
FIELD(MACE_ETHERNET_STATION, ADDRESS_BYTE_4, 32, 8) /* established */
FIELD(MACE_ETHERNET_STATION, ADDRESS_BYTE_3, 24, 8) /* established */
FIELD(MACE_ETHERNET_STATION, ADDRESS_BYTE_2, 16, 8) /* established */
FIELD(MACE_ETHERNET_STATION, ADDRESS_BYTE_1, 8, 8) /* established */
FIELD(MACE_ETHERNET_STATION, ADDRESS_BYTE_0, 0, 8) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_STATION_ALT) */
REG64(MACE_ETHERNET_STATION_ALT, 0xa8)
FIELD(MACE_ETHERNET_STATION_ALT, ADDRESS, 0, 48) /* established */

/* established; name source: public (Linux asm/ip32/mace.h struct mace_ethernet
 * mcast_filter; MACE I/O ASIC Specification, chip revision 2.0, table 37
 * (Multicast Filter)) */
REG64(MACE_ETHERNET_MCAST_FILTER, 0xb0)
FIELD(MACE_ETHERNET_MCAST_FILTER, MASK, 0, 64) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_TX_RING_BASE; Linux asm/ip32/mace.h struct mace_ethernet tx_ring_base) */
REG64(MACE_ETHERNET_TX_RING_BASE, 0xb8)
FIELD(MACE_ETHERNET_TX_RING_BASE, BASE, 13, 19) /* established */

/* established; name source: public (NetBSD sys/arch/sgimips/mace/if_mecreg.h
 * MEC_MCL_RX_FIFO; Linux asm/ip32/mace.h struct mace_ethernet rx_fifo; MACE I/O
 * ASIC Specification, chip revision 2.0, table 37 (MCL Receive FIFO) and table
 * 46 (Receive Message Cluster FIFO Data Port)) */
REG64(MACE_ETHERNET_MCL_RX_FIFO, 0x100)
#define MACE_ETHERNET_MCL_RX_FIFO_COUNT 32
#define MACE_ETHERNET_MCL_RX_FIFO_STRIDE 0x8
FIELD(MACE_ETHERNET_MCL_RX_FIFO, CLUSTER_BASE, 12, 20) /* established */
FIELD(MACE_ETHERNET_MCL_RX_FIFO, ZERO_LOW, 0, 12) /* established */

#define MACE_ETHERNET_RX_STATUS_VECTOR_WIDTH 64 /* established; word */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, ALWAYS_ONE, 63, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, ZERO_FILLED, 48, 15) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, PARTIAL_CHECKSUM, 32, 16) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, SEQUENCE, 27, 5) /* established */
/* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, PHYSICAL_ADDRESS_MATCH, 26, 1)
/* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, MULTICAST_FILTER_MATCH, 25, 1)
/* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, CARRIER_EVENT_SEEN, 24, 1)
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, BAD_PACKET, 23, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, LONG_EVENT_SEEN, 22, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, INVALID_PREAMBLE, 21, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, BROADCAST_PACKET, 20, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, MULTICAST_PACKET, 19, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, CRC_ERROR, 18, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, DRIBBLE_NIBBLE, 17, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, CODE_VIOLATION, 16, 1) /* established */
FIELD(MACE_ETHERNET_RX_STATUS_VECTOR, LENGTH, 0, 16) /* established */

#define MACE_ETHERNET_TX_COMMAND_WIDTH 64 /* established; word */
FIELD(MACE_ETHERNET_TX_COMMAND, MUST_BE_ZERO, 28, 36) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, POINTER3_VALID, 27, 1) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, POINTER2_VALID, 26, 1) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, POINTER1_VALID, 25, 1) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, COMPLETION_INTERRUPT, 24, 1) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, STOP_ON_ABORT, 23, 1) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, INLINE_START, 16, 7) /* established */
FIELD(MACE_ETHERNET_TX_COMMAND, LENGTH_MINUS_ONE, 0, 16) /* established */

#define MACE_ETHERNET_TX_CONCAT_POINTER_WIDTH 64 /* established; word */
FIELD(MACE_ETHERNET_TX_CONCAT_POINTER, ZERO_HIGH, 48, 16) /* established */
/* established */
FIELD(MACE_ETHERNET_TX_CONCAT_POINTER, LENGTH_MINUS_ONE, 32, 16)
FIELD(MACE_ETHERNET_TX_CONCAT_POINTER, ADDRESS, 3, 29) /* established */
FIELD(MACE_ETHERNET_TX_CONCAT_POINTER, ZERO_LOW, 0, 3) /* established */

#define MACE_ETHERNET_TX_STATUS_VECTOR_WIDTH 64 /* established; word */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, ONE_FILLED, 63, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, ZERO_FILLED, 29, 34) /* established */
/* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, LATE_COLLISION_DROP, 28, 1)
/* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, EXCESSIVE_DEFERRAL, 27, 1)
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, EXCESS_COLLISIONS, 26, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, UNDERRUN, 25, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, EXCESSIVE_LENGTH, 24, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, COMPLETED, 23, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, DEFERRED, 22, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, CRC_ERROR, 21, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, LATE_COLLISION, 20, 1) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, COLLISION_RETRIES, 16, 4) /* established */
FIELD(MACE_ETHERNET_TX_STATUS_VECTOR, LENGTH, 0, 16) /* established */

#define MACE_ETHERNET_BASE 0x1f280000u /* established */
#define MACE_ETHERNET_INTERRUPT_DELAY_TICK_NS 0x77e2u /* established */
#define MACE_ETHERNET_INTERRUPT_SLOT 0x3u /* established */
#define MACE_ETHERNET_INTERRUPT_UPDATE_TAG 0xcu /* established */
#define MACE_ETHERNET_RX_BUCKET_BYTES 0x100u /* established */
#define MACE_ETHERNET_RX_CLUSTER_BYTES 0x1000u /* established */
#define MACE_ETHERNET_RX_CLUSTER_FIFO_DEPTH 0x10u /* established */
#define MACE_ETHERNET_TX_ENTRY_BYTES 0x80u /* established */

#endif /* HW_MACE_ETHERNET_REGS_H */
