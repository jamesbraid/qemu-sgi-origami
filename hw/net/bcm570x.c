/* SPDX-License-Identifier: BSD-3-Clause */
/* Broadcom BCM570x PCI Gigabit Ethernet MAC and descriptor engines. */
/*
 * A generic PCI network controller that OpenBSD's bge, Linux's tg3 and IRIX's
 * tg all drive as a conventional
 * descriptor-ring Gigabit MAC with an integrated copper PHY. The SGI IRIS
 * Release 2 Gigabit board is one
 * instantiation of this chip, distinguished only by its PCI identity (a
 * Broadcom primary vendor/device plus an SGI
 * subsystem identity), port count and media, all QOM properties, not
 * bespoke code. The single-port BCM5701 and
 * the dual-port dual-MAC BCM5704/5704S are `model` property variants of this
 * one type.
 *
 * Modelled so far: the PCI device and its configurable four-tuple; the 64 KiB
 * BAR0 (a register file at
 * 0x0000-0x7FFF and a 32 KiB on-chip SRAM window at 0x8000-0xFFFF); the three
 * ways the driver reaches chip state --
 * the BAR directly, an indirect register window through PCI config 0x78/0x80,
 * and an indirect memory window through
 * config 0x7C/0x84; the chip id in MISC_CTL; the global reset with its
 * on-chip firmware-ready handshake, the SRAM
 * 0x0B50 mailbox and the firmware-progress register at 0x5034 the driver
 * polls; the self-clearing *_MODE reset bits; the MII path
 * to the integrated copper PHY (a separate model) through the MI registers;
 * the MAC-address mailbox in SRAM; link
 * status tied to the netdev; the transmit ring, the send-ring RCB, the
 * producer mailbox, the descriptor/data DMA
 * to host memory, and the status block DMA'd to the host, with the DMA byte
 * order settled here; and the receive
 * ring, posted standard-ring buffers, the frame DMA'd in, a completed
 * descriptor written to the return ring, and
 * the status block's receive producer advanced; and the INTA interrupt, the
 * 0x0204 mailbox mask/acknowledge
 * protocol, the MISC_CTL global mask, and PCISTATE.INTR_NOT_ACTIVE, driven as
 * an INTA level when a status-block
 * update is posted with interrupts unmasked; and the dual-port BCM5704, one
 * multifunction PCI device whose
 * function 0 spawns an identical MAC at function 1 of the same slot, each
 * function an independent instance of this
 * same code; and the BCM5701 serial EEPROM controller, with optional raw
 * BlockBackend storage and a read-only default image without one. EEPROM
 * transfers complete synchronously; the delay register only reads back, and
 * direct serial pins are unsupported. A write to a register with no modelled
 * behaviour logs LOG_UNIMP and is stored so a read-back still round-trips.
 *
 * Not modelled: the statistics block's DMA to host memory, on the Statistics
 * Ticks budget (0x3C28, 0x3C30/0x3C34);
 * those registers are stored and do nothing. One counter inside the block
 * itself is modelled where it lives: the
 * receive descriptor-shortage count (`nicNoMoreRXBDs`, PG105 page 110) at
 * on-chip SRAM 0x0898, reachable through
 * the BAR0 and indirect memory windows like any other SRAM offset, bumped
 * when the receive path below discards a
 * frame for either ring's empty producer. The manual's description names no
 * ring. Every other counter in the
 * block stays unmodelled. Nor are the four during-interrupt coalescing
 * registers (0x3C18-0x3C24), which the chip
 * uses in place of the four below while the host is inside its interrupt
 * handler.
 *
 * Modelled from the register, DMA and interrupt behaviour the public OpenBSD
 * bge driver and Linux tg3 driver
 * exercise, the card's own DMA byte-swap controls, and in-tree QEMU device
 * sources.
 */

#include "qemu/osdep.h"
#include <zlib.h>
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "net/checksum.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci-64bit.h"
#include "standard-headers/linux/virtio_net.h"
#include "hw/net/net_tx_pkt.h"
#include "hw/core/qdev-properties.h"
#include "system/block-backend.h"
#include "hw/net/bcm570x_phy.h"
#include "hw/net/net-rx-latency.h"
#include "migration/vmstate.h"
#include "net/net.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "system/replay.h"
#include "trace.h"

#define TYPE_BCM570X "bcm570x"
typedef struct Bcm570xState Bcm570xState;

/*
 * One receive whose buffer and return descriptor are written and whose
 * producer index, the only part of it the driver can see, is still held.
 */
typedef struct Bcm570xRxDone {
    uint16_t status_rx_prod;
} Bcm570xRxDone;
DECLARE_INSTANCE_CHECKER(Bcm570xState, BCM570X, TYPE_BCM570X)

/* Default four-tuple: the single-port SGI IRIS Release 2 board (bcm5701). */
#define BCM570X_VENDOR_ID           0x14e4  /* Broadcom */
#define BCM570X_DEVICE_ID           0x1645  /* BCM5701 */
#define BCM570X_SUBSYS_VENDOR_ID    0x10a9  /* SGI */
#define BCM570X_SUBSYS_ID           0x8010

/*
 * The dual-port BCM5704 copper four-tuple, the model=bcm5704 default. The
 * SerDes variant is device 0x16a8 / subsystem 0x8014, selected by overriding
 * device-id and subsystem-id explicitly.
 */
#define BCM570X_DEVICE_ID_BCM5704   0x1648
#define BCM570X_SUBSYS_ID_BCM5704   0x8013

/*
 * BAR0 is 64 KiB: a register file at 0x0000-0x7FFF and a 32 KiB window into
 * on-chip SRAM at 0x8000-0xFFFF whose base within SRAM is set through config
 * 0x7C. Both are 32-bit-accessed. The register file and the SRAM are each 32
 * KiB.
 */
#define BCM570X_REG_FILE_SIZE       0x8000u
#define BCM570X_SRAM_SIZE           0x8000u
#define BCM570X_BAR0_SIZE           0x10000u
#define BCM570X_REG_FILE_WORDS      (BCM570X_REG_FILE_SIZE / 4)
#define BCM570X_SRAM_WORDS          (BCM570X_SRAM_SIZE / 4)

/*
 * The indirect-access config registers give a second and third way to reach
 * chip state alongside BAR0 itself. The base register selects an offset; a
 * read or write of the data register then reaches that offset in the register
 * file (0x78/0x80) or in on-chip SRAM (0x7C/0x84). The memory-window base,
 * masked to a 32 KiB boundary, also positions the BAR0 window at 0x8000.
 */
#define BCM570X_PCI_REG_BASEADDR    0x78
#define BCM570X_PCI_MEMWIN_BASEADDR 0x7c
#define BCM570X_PCI_REG_DATA        0x80
#define BCM570X_PCI_MEMWIN_DATA     0x84

/*
 * Config 0x68 (misc host control). Bits 31:16 read the ASIC revision, the
 * driver takes its whole chip id from this field (bge_chipid = MISC_CTL >>
 * 16, ASIC revision = chipid >> 12), so it must decode to the presented part.
 * The low 16 control bits are writable and behaviourless for now.
 */
/*
 * The low 256 bytes of BAR0 are the PCI configuration registers again: the
 * part presents them in both spaces, and a driver reaches MISC_CTL and
 * PCISTATE through whichever is convenient. Reaching them through the BAR has
 * to land on the same state, or a driver that acknowledges its interrupt
 * there is writing into a register file nothing reads.
 */
#define BCM570X_PCI_CFG_ALIAS       0x100

#define BCM570X_PCI_MISC_CTL        0x68
#define BCM570X_PCI_DUAL_MAC_CTRL   0xb8    /* BCM5704: bit 2 is the MAC id */
#define BCM570X_DUAL_MAC_ID         0x4

/* BCM5704 NVRAM interface (PG105 Tables 500 to 508). */
#define BCM570X_NVRAM_CMD           0x7000
#define BCM570X_NVRAM_WRDATA        0x7008
#define BCM570X_NVRAM_ADDR          0x700c
#define BCM570X_NVRAM_RDDATA        0x7010
#define BCM570X_NVRAM_CFG1          0x7014
#define BCM570X_NVRAM_SWARB         0x7020
#define BCM570X_NVRAM_CMD_RESET     0x01
#define BCM570X_NVRAM_CMD_DONE      0x08
#define BCM570X_NVRAM_CMD_DOIT      0x10
#define BCM570X_NVRAM_CMD_WR        0x20
#define BCM570X_NVRAM_CMD_ERASE     0x40
/* SEE_CLK_DIV 44, SPI_CLK_DIV 4; flash and buffer mode (pin strapped) clear. */
#define BCM570X_NVRAM_CFG1_RESET    0x00016200
#define BCM570X_NVRAM_SIZE          0x100   /* addresses wrap at the size */
#define BCM570X_NVRAM_MAC_A         0x7c    /* tag, then MAC A's address */
#define BCM570X_NVRAM_MAC_B         0xcc
#define BCM570X_CHIPID_BCM5701      0x0105  /* B5 step; ASIC rev 0x0 */
#define BCM570X_CHIPID_BCM5704      0x2003  /* A3 step; ASIC rev 0x2 */

/*
 * The two MISC_CTL low bits that gate the interrupt. CLEAR_INTA is a
 * write-1-to-acknowledge that self-clears; MASK_PCI_INTR is a global mask the
 * driver holds set through reset and clears in bge_blockinit to let the line
 * assert. Both sit in the writable low half of MISC_CTL.
 */
#define BCM570X_MISCCTL_CLEAR_INTA      0x00000001u
#define BCM570X_MISCCTL_MASK_PCI_INTR   0x00000002u
#define BCM570X_MISCCTL_ENDIAN_BYTESWAP 0x00000004u
#define BCM570X_MISCCTL_ENDIAN_WORDSWAP 0x00000008u
#define BCM570X_MISCCTL_TAGGED_STATUS   0x00000200u

/*
 * Config 0x70 (PCISTATE) reports the bus and the interrupt line. The chip
 * runs in conventional PCI behind the Bridge, so PCI_BUSMODE reads 1; the
 * driver branches its DMA-watermark setup on that and takes the plain-PCI
 * arm. INTR_NOT_ACTIVE follows the line, set while the chip is not
 * asserting INTA, which is the driver's shared-interrupt spurious check
 * (bge_intr). The chip drives INTR_NOT_ACTIVE, so the register is presented
 * read-only to the guest.
 */
#define BCM570X_PCI_PCISTATE            0x70
#define BCM570X_PCISTATE_INTR_NOT_ACTIVE 0x00000002u
#define BCM570X_PCISTATE_BUSMODE_PCI     0x00000004u
/* Set when the chip did not see REQ64# at the end of reset (Table 177). */
#define BCM570X_PCISTATE_32BIT_BUS       0x00000010u

/* Register-file offsets with modelled behaviour. */
#define BCM570X_MAC_MODE            0x0400
/* The MAC's status word: its change bits are write-one-to-clear latches. */
#define BCM570X_MAC_STATUS          0x0404
#define BCM570X_MACSTATUS_LNKSTATE_CHANGED 0x00001000u
/*
 * MAC address filter slot 0. The chip loads the station address here from the
 * serial EEPROM at power-on, so a driver may read it back straight from these
 * registers instead of the SRAM mailbox: the high word holds the first two
 * address bytes, the low word the remaining four.
 */
#define BCM570X_MAC_ADDR_0_HIGH     0x0410
#define BCM570X_MAC_ADDR_0_LOW      0x0414
#define BCM570X_MAC_ADDR_STRIDE     8
/*
 * The receive MAC's mode register. Bit 1, ENABLE, "controls whether the
 * Receive MAC state machine is active or not" and resets to 0, so nothing is
 * received until the driver sets it [57XX-PG105-R, printed page 391, Table
 * 268].
 */
#define BCM570X_RX_MODE             0x0468
#define BCM570X_RXMODE_ENABLE       0x00000002u
#define BCM570X_RXMODE_PROMISC      0x00000100u
#define BCM570X_MAC_HASH_0          0x0470
#define BCM570X_HCC_MODE            0x3c00
#define BCM570X_BUFMGR_MODE         0x4400
#define BCM570X_MODE_CTL            0x6800
#define BCM570X_MODE_BYTESWAP_NONFRAME 0x00000002u
#define BCM570X_MODE_WORDSWAP_NONFRAME 0x00000004u
#define BCM570X_MODE_BYTESWAP_DATA  0x00000010u
#define BCM570X_MODE_WORDSWAP_DATA  0x00000020u
#define BCM570X_MISC_CFG            0x6804
#define BCM570X_MISC_LOCAL_CTL      0x6808
#define BCM570X_LOCALCTL_SET_INTR   0x00000004u
#define BCM570X_EEPROM_ADDR         0x6838
#define BCM570X_EEPROM_DATA         0x683c
#define BCM570X_EEPROM_PIN          0x6840
#define BCM570X_EEPROM_DELAY        0x6848
#define BCM570X_EEPROM_READ         (1u << 31)
#define BCM570X_EEPROM_COMPLETE     (1u << 30)
#define BCM570X_EEPROM_RESET        (1u << 29)
#define BCM570X_EEPROM_DEVICE_ID    (7u << 26)
#define BCM570X_EEPROM_START        (1u << 25)
#define BCM570X_EEPROM_WORD_ADDR    (0x3fffu << 2)
#define BCM570X_EEPROM_MIN_SIZE     4
#define BCM570X_EEPROM_MAX_SIZE     65536
#define BCM570X_EEPROM_NO_DEVICE_ID UINT8_MAX

/* Default image when no backing is given: the 0x100 bytes tg3 self-tests. */
#define BCM570X_EEPROM_DEFAULT_SIZE 0x100
#define BCM570X_EEPROM_MAGIC        0x669955aau     /* tg3 TG3_EEPROM_MAGIC */
#define BCM570X_EEPROM_BOOT_CSUM    0x10            /* CRC of bytes 0x00-0x0f */
#define BCM570X_EEPROM_MFG_START    0x74
#define BCM570X_EEPROM_MFG_CSUM     0xfc            /* CRC of bytes 0x74-0xfb */
#define BCM570X_EEPROM_MAC_TAG_OFF  0x7c            /* tag, then the address */
#define BCM570X_EEPROM_HWCFG_OFF    0xc8
#define BCM570X_HWCFG_MEDIA_COPPER  0x00000010u

/* The DMA engines' test path, as tg3's 5701 self-test drives it. */
#define BCM570X_RDMAC_MODE          0x4800
#define BCM570X_WDMAC_MODE          0x4c00
#define BCM570X_DMAC_MODE_ENABLE    0x00000002u
#define BCM570X_FTQ_DMA_HIGH_READ   0x5c28
#define BCM570X_FTQ_DMA_HIGH_WRITE  0x5c78
#define BCM570X_FTQ_RCVBD_COMP      0x5cd8
#define BCM570X_FTQ_RCVDATA_COMP    0x5d08

/*
 * Bit 0 of a *_MODE register is a self-clearing reset the driver sets and
 * then polls for clear. Bit 0 of MISC_CFG (RESET_CORE_CLOCKS) triggers the
 * chip's global reset instead.
 */
#define BCM570X_MODE_RESET          0x00000001u
#define BCM570X_MISCCFG_RESET_CORE_CLOCKS 0x00000001u

/* ENABLE reads back set only after buffer-manager startup completes. */
#define BCM570X_BUFMGR_MODE_ENABLE  0x00000002u
#define BCM570X_BUFMGR_STATUS       0x4404
/* Functional timing approximation within the 10 ms host polling budget. */
#define BCM570X_BUFMGR_START_NS     8000000

/*
 * The firmware-ready handshake. The driver writes the magic to on-chip SRAM
 * 0x0B50 and polls there for its
 * complement, which is how the on-chip bootcode signals initialisation
 * complete. The mailbox returns the complement
 * of the last value written, so the magic reads back ready whether the driver
 * writes it before the reset (bge/tg3)
 * or after it (IRIX tg).
 */
#define BCM570X_SRAM_FW_MBOX        0x0b50
#define BCM570X_FW_MAGIC            0x4b657654u
#define BCM570X_FW_HANDSHAKE_DONE   (~BCM570X_FW_MAGIC)     /* 0xB49A89AB */

/*
 * The firmware-progress register (RX RISC block; RX_CPU_HWBKPT at 0x5034 in
 * the public tg3 names). The IRIX driver polls it after a reset and fails the
 * moment it changes from the all-ones init to a value it does not recognise;
 * a bare zero reads as an unrecognised value. The chip holds it at the
 * all-ones "no
 * progress yet" sentinel so the driver reads "unchanged" and keeps polling
 * the mailbox.
 */
#define BCM570X_FW_PROGRESS         0x5034
#define BCM570X_FW_PROGRESS_INIT    0xffffffffu

/*
 * The MII management registers, the only path to the integrated PHY. MI_COMM
 * carries a command: a READ or WRITE, the PHY address, the register number
 * and (for a write) the data; the chip clears BUSY when done and, for a read,
 * leaves the value in the low 16 bits. MI_STS is the auto-poll link latch and
 * MI_MODE (plain storage in the register file) carries the AUTOPOLL enable.
 */
#define BCM570X_MI_COMM             0x044c
#define BCM570X_MI_STS              0x0450
#define BCM570X_MICOMM_DATA         0x0000ffffu
#define BCM570X_MICOMM_REG          0x001f0000u     /* bits 20:16 */
#define BCM570X_MICOMM_READ_FIELDS  0x0fff0000u     /* command and address */
#define BCM570X_MICOMM_REG_SHIFT    16
#define BCM570X_MICMD_WRITE         0x04000000u
#define BCM570X_MICMD_READ          0x08000000u
#define BCM570X_MICOMM_BUSY         0x20000000u
#define BCM570X_MISTS_LINK          0x00000001u
#define BCM570X_MISTS_RW            0x00000003u

/*
 * The MAC-address mailbox in on-chip SRAM. When the high half of 0x0C14 reads
 * the tag 0x484B the driver takes the six address bytes from these two words,
 * which is the path bge_attach reads before it falls back to the EEPROM. The
 * on-chip bootcode leaves them there, so a reset re-populates them.
 */
#define BCM570X_SRAM_MAC_HI         0x0c14
#define BCM570X_SRAM_MAC_LO         0x0c18
#define BCM570X_MAC_TAG             0x484b

/*
 * The transmit ring. The driver writes the send-ring control block to on-chip
 * SRAM 0x0100, the ring's host-memory base as a 64-bit address, then a
 * max-length/flags word whose top half is the ring length in descriptors --
 * and rings the doorbell by writing the new producer descriptor index to the
 * mailbox at 0x0304. Each descriptor is 16 bytes: a 64-bit host buffer
 * address, a 16-bit length, and 16-bit flags whose END bit marks the last
 * descriptor of a frame.
 */
#define BCM570X_MBX_TX_PROD_LO      0x0304
#define BCM570X_SRAM_SEND_RING_RCB  0x0100
#define BCM570X_RCB_HOSTADDR_HI     0x00    /* offsets within the RCB */
#define BCM570X_RCB_HOSTADDR_LO     0x04
#define BCM570X_RCB_MAXLEN_FLAGS    0x08
/*
 * Flag bits within an RCB's Max_Len/Flags word (PG105 Table 27, "Flag
 * Fields", page 91). Only the jumbo ring's Extended RX Enable and Disable
 * Ring bits have a modelled effect; the others (mini ring, etc.) are not used
 * on this machine.
 */
#define BCM570X_RCB_FLAG_EXT_RX_ENABLE 0x0001  /* use the 64-byte jumbo BD */
#define BCM570X_RCB_FLAG_DISABLE_RING  0x0002  /* ring not in use */
#define BCM570X_TXBD_SIZE           16
#define BCM570X_TXBD_ADDR_HI        0x00    /* tx descriptor offset */
#define BCM570X_TXBD_ADDR_LO        0x04
/*
 * len_flags word at 0x08: length in the high 16 bits (0x0a), flags low
 * (0x08).
 */
#define BCM570X_TXBD_FLAGS          0x08
#define BCM570X_TXBD_LEN            0x0a
/*
 * The last word of a transmit descriptor carries the maximum segment size in
 * its high half. A non-zero value asks the card to cut one large buffer into
 * segments of that size instead of handing down one segment per frame. IRIX
 * advertises this on the interface as L2TCPSEG.
 * The work saved is the guest's, which is where the time goes on an emulated
 * CPU.
 */
#define BCM570X_TXBD_MSS            0x0e
/*
 * The offload the driver asks for in a transmit descriptor. It hands the
 * frame over with the checksum fields still placeholders when it sets these,
 * so a model that ignores them puts frames on the wire that every receiver
 * discards without a word. ICMP and ARP hide it: the guest computes those
 * itself.
 */
#define BCM570X_TXBDFLAG_TCP_UDP_CKSUM 0x0001
#define BCM570X_TXBDFLAG_IP_CKSUM   0x0002
#define BCM570X_TXBDFLAG_END        0x0004
#define BCM570X_TXBDFLAG_INSERT_SRC_ADDR 0x1000
#define BCM570X_TXBDFLAG_CHOOSE_SRC_ADDR 0x6000
#define BCM570X_TXBDFLAG_SRC_ADDR_SHIFT  13

/*
 * The host coalescing block DMAs the status block to the host address the
 * driver programs, only while it is enabled. The status block reports
 * transmit and receive progress the driver reads instead of a register: the
 * transmit consumer index sits at offset 16 and the receive producer index at
 * 18, both in the first of the sixteen index pairs.
 */
#define BCM570X_HCC_MODE_ENABLE     0x00000002u
#define BCM570X_HCC_STATUSBLK_ADDR_HI 0x3c38
#define BCM570X_HCC_STATUSBLK_ADDR_LO 0x3c3c
#define BCM570X_HCC_RX_COAL_TICKS   0x3c08  /* rx coalescing tick budget */
#define BCM570X_HCC_TX_COAL_TICKS   0x3c0c  /* tx coalescing tick budget */
#define BCM570X_HCC_RX_MAX_COAL_BDS 0x3c10  /* rx coalescing frame count */
#define BCM570X_HCC_TX_MAX_COAL_BDS 0x3c14  /* tx coalescing frame count */
#define BCM570X_STATUS_BLK_SIZE     0x50
#define BCM570X_STATFLAG_UPDATED    0x00000001u
#define BCM570X_STATFLAG_LINK_CHG   0x00000002u
/*
 * Status-block idx[0]: rx_producer at 0x10, tx_consumer at 0x12 (tg3 layout).
 */
#define BCM570X_STATUS_RX_PROD_OFF  16
#define BCM570X_STATUS_TX_CONS_OFF  18
#define BCM570X_STATUS_TAG_OFF      4
/* Chip-image positions, before the programmed non-frame DMA swaps. */
#define BCM570X_STATUS_RX_STD_CONS_IMAGE_OFF   8
#define BCM570X_STATUS_RX_JUMBO_CONS_IMAGE_OFF 10

/*
 * The interrupt mailbox. Every write clears the pending status-block
 * update; any nonzero value masks the line and zero re-enables it. The driver writes 1
 * on entry to its handler and 0 on exit (bge_intr), and writes 0 once in
 * bge_blockinit to first enable host interrupts. Only the low 32 bits of the
 * 64-bit mailbox are used, and the chip acts on a write to the low half.
 */
#define BCM570X_MBX_IRQ0_LO         0x0204

/*
 * The largest frame the engines carry, transmit or receive. The part does
 * jumbo frames, and the figure here matches what the other two Origin
 * adapters carry so that a guest configured for jumbo behaves the same
 * whichever card it is given. It is a model limit, not the hardware's.
 */
#define BCM570X_MAX_FRAME           9600

/*
 * The receive rings. The host posts buffers into a standard ring in host
 * memory, its base in the standard-ring control block CSRs, and bumps the
 * producer mailbox 0x026C. The chip DMAs an incoming frame into the next
 * posted buffer, writes a completed descriptor into a return ring in host
 * memory (control block in SRAM 0x0200), and advances the receive producer
 * index in the status block; the driver acknowledges by writing the
 * return-ring consumer to 0x0284. A receive descriptor is 32 bytes: a 64-bit
 * buffer address, then the buffer index, the frame length, and flags whose
 * END bit marks the frame end and whose ERROR bit (with sub-flags in a
 * separate word) marks a bad frame.
 */
#define BCM570X_MBX_RX_STD_PROD_LO  0x026c
#define BCM570X_MBX_RX_CONS0_LO     0x0284
#define BCM570X_RX_STD_RCB_HADDR_HI 0x2450
#define BCM570X_RX_STD_RCB_HADDR_LO 0x2454
#define BCM570X_RX_STD_RCB_MAXLEN_FLAGS 0x2458
/*
 * The standard receive ring holds a fixed number of descriptors. Its control
 * block's length field is the size of the buffer each descriptor points at --
 * an MTU, not a count, while the return ring's really is a ring length.
 * Taking the buffer size for a ring length wraps this ring somewhere the
 * driver does not, and the two disagree about which descriptors are posted:
 * the card walks on into slots the driver has not filled and reads whatever
 * they held.
 */
#define BCM570X_RX_STD_RING_LEN     512u
/*
 * The jumbo receive ring. A frame too big for the standard ring's buffers
 * rides a ring of its own, whose buffers the driver sizes for the larger MTU,
 * and the completion is marked so the driver recycles from the ring the
 * buffer came from. Without it a jumbo frame has nowhere big enough to go,
 * and writing one into a standard-ring buffer runs off the end of what the
 * driver set aside, which corrupts whatever the guest had after it.
 *
 * The jumbo RCB's Max_Len/Flags word (0x2448) is not consulted for its
 * length: the manual says Max_Len there is unused for jumbo rings, ignored by
 * hardware in favor of the standard ring's own Max_Len (PG105 page 91, Table
 * 341, page 438). A traced IRIX 6.5.30 boot at MTU 9000 confirms the driver
 * leaves it at 0 and never writes it. What does matter is Disable Ring (bit
 * 1): the ring is available only while that bit is clear and its host base is
 * nonzero. Extended RX Enable (bit 0) asks for 64-byte descriptors this model
 * does not parse; while set, the ring is treated the same as disabled.
 */
#define BCM570X_MBX_RX_JUMBO_PROD_LO 0x0274
#define BCM570X_RX_JUMBO_RCB_HADDR_HI 0x2440
#define BCM570X_RX_JUMBO_RCB_HADDR_LO 0x2444
#define BCM570X_RX_JUMBO_RCB_MAXLEN_FLAGS 0x2448
#define BCM570X_RX_JUMBO_RING_LEN   256u
#define BCM570X_SRAM_RX_RETURN_RCB  0x0200
/*
 * The one counter this model keeps in the on-chip statistics memory (SRAM
 * 0x0300-0x0AFF): `nicNoMoreRXBDs`, "Number
 * of times NIC ran out of the Receive Buffer Descriptors", updated by the
 * Receive List Placement state machine
 * (PG105 page 110, Table 49) at its documented offset within the block (PG105
 * page 114, Table 54). The block's
 * slots are each a full 8 bytes; only the low 32 bits at this offset are
 * counted; the high word and every other
 * counter in the block stay generic store-and-log state, as before. Bumped on
 * the empty-producer discard below,
 * jumbo ring and standard ring alike: the manual's description scopes the
 * count to neither ring, and Table 54 gives
 * it no per-ring companion.
 */
#define BCM570X_SRAM_STATS_NO_MORE_RXBDS 0x0898
#define BCM570X_RXBD_SIZE           32
#define BCM570X_RXBD_ADDR_HI        0x00    /* rx descriptor offset */
#define BCM570X_RXBD_ADDR_LO        0x04
/*
 * A completed descriptor packs the ring index and length into one word and
 * the type and flags into the next, using the transmit ring's scalar layout.
 * The length includes the four-byte FCS the driver strips; the END flag marks
 * the last descriptor of a frame. The opaque word is copied back from the
 * posted buffer so the driver maps the frame to the buffer it supplied.
 */
#define BCM570X_RXBD_IDX_LEN        0x08    /* index (31:16), length (15:0) */
#define BCM570X_RXBD_TYPE_FLAGS     0x0c    /* type (31:16), flags (15:0) */
#define BCM570X_RXBD_CSUM           0x10 /* IP (31:16), TCP/UDP (15:0) sums */
#define BCM570X_RXBD_OPAQUE         0x1c
#define BCM570X_RXBDFLAG_JUMBO_RING 0x0020
#define BCM570X_RXBDFLAG_END        0x0004
#define BCM570X_RXBDFLAG_IP_CKSUM_OK 0x1000
#define BCM570X_RXBDFLAG_TCP_UDP_CKSUM_OK 0x2000
#define BCM570X_RXBDFLAG_TCP        0x4000
#define BCM570X_MODE_RX_NO_PSEUDO   (1u << 23)
#define BCM570X_MODE_NO_FRAME_CRACK (1u << 9)
#define BCM570X_ETH_FCS_LEN         4
#define BCM570X_ETH_MIN_FRAME       60

struct Bcm570xState {
    PCIDevice parent_obj;

    MemoryRegion bar0;

    NICState *nic;
    NICConf conf;
    struct NetTxPkt *tx_pkt;
    bool has_vnet_hdr;
    QEMUBH *rx_flush_bh;
    bool rx_flush_pending;

    /* PCI identity, defaulting to the SGI board; overridable per instance. */
    char *model;
    uint16_t vendor_id;
    uint16_t device_id;
    uint16_t subsystem_vendor_id;
    uint16_t subsystem_id;

    BlockBackend *eeprom_blk;
    uint8_t eeprom_default[BCM570X_EEPROM_DEFAULT_SIZE];
    bool eeprom_has_default;
    uint8_t eeprom_device_id;
    uint64_t eeprom_length;
    bool eeprom_configured;
    bool eeprom_read_only;
    uint8_t mig_eeprom_device_id;
    uint64_t mig_eeprom_length;
    bool mig_eeprom_configured;
    bool mig_eeprom_read_only;

    /* The two indirect-window base registers (config 0x78 / 0x7C). */
    uint32_t reg_win_base;
    uint32_t mem_win_base;

    /* Backing storage for the register file and the on-chip SRAM. */
    uint32_t regfile[BCM570X_REG_FILE_WORDS];
    uint32_t sram[BCM570X_SRAM_WORDS];

    /* Transmit-ring engine and the status block it reports through. */
    uint16_t tx_cons;           /* the chip's send-ring consumer */
    uint16_t status_tx_cons;    /* what the status block reports (TX) */
    uint16_t status_rx_prod;    /* reported return-ring producer */
    /*
     * Where the chip will write its next return descriptor, which runs ahead
     * of status_rx_prod whenever the arrival line is holding a completion:
     * the descriptor is written, but the producer the status block publishes
     * only names it once the frame's arrival deadline passes.
     */
    uint16_t rx_prod_staged;

    /* The modelled minimum between a frame arriving and its completion. */
    uint32_t rx_arrival_latency_us;
    /* Report PHY link changes in the status block (see link_changed). */
    bool link_change_status;
    /* Present as a PCI-X device: the capability and PCISTATE's bus mode. */
    bool pcix;
    bool pm_cap;
    SGINetRxLatency rx_latency;
    uint16_t rx_std_cons;       /* the chip's standard-ring consumer */
    uint16_t rx_jumbo_cons;     /* the chip's jumbo-ring consumer */
    /*
     * Frames discarded since this jumbo-ring shortage began, so the drought
     * is reported at its two ends rather than once per frame. Transient: a
     * count of a condition, not state a guest can read.
     */
    uint64_t rx_shortage_drops;
    uint64_t rx_std_shortage_drops;     /* the same, for the standard ring */
    bool tx_busy;               /* guards against netdev re-entrancy */
    bool backend_rx_deferred;

    /*
     * Interrupt state: a mask set through the 0x0204 mailbox and a pending
     * latch set when a status-block update awaits the driver. The line is the
     * conjunction of the latch with neither mask (mailbox nor MISC_CTL
     * global) set. tx_busy, backend_rx_deferred, rx_flush_pending and both
     * shortage counts are transient; the remaining state is migrated.
     */
    bool irq_masked;
    bool irq_pending;
    bool status_kick_done;  /* bring-up update posted once past enable */
    uint8_t status_tag;         /* monotonic per status-block update,
                                 * delivered in the block */

    /*
     * Host coalescing: descriptors consumed on each ring since the last
     * status-block update, the two timers that measure the driver's tick
     * budgets, and whether each has run out. An expired timer reports the
     * next event as it happens instead of holding it for a fresh budget.
     */
    uint16_t rx_coal_pending;
    uint16_t tx_coal_pending;
    bool rx_coal_expired;
    bool tx_coal_expired;
    QEMUTimer tx_coal_timer;
    QEMUTimer coal_timer;
    QEMUTimer bufmgr_start_timer;
    bool bufmgr_start_pending;

    /* The integrated copper PHY, reached through the MI registers. */
    Bcm570xPhyState phy;

    /* BCM5704: function 0 owns the one NVRAM part, function 1 points at it. */
    uint8_t nvram_store[BCM570X_NVRAM_SIZE];
    uint8_t *nvram;
    /* Software arbitration, per function: requests and winner, bits 3:0. */
    uint8_t nvram_req;
    uint8_t nvram_won;
};

static uint32_t bcm570x_regfile_read(Bcm570xState *s, uint32_t off)
{
    return s->regfile[(off & (BCM570X_REG_FILE_SIZE - 1)) >> 2];
}

static void bcm570x_regfile_write(Bcm570xState *s, uint32_t off, uint32_t val)
{
    s->regfile[(off & (BCM570X_REG_FILE_SIZE - 1)) >> 2] = val;
}

static bool bcm570x_eeprom_access(Bcm570xState *s, uint32_t command)
{
    uint8_t bytes[4];
    uint32_t word = (command & BCM570X_EEPROM_WORD_ADDR) >> 2;
    uint32_t offset = word * sizeof(bytes);
    uint32_t value;
    uint64_t length;
    uint8_t device_id;
    int ret;

    if (!s->eeprom_blk && !s->eeprom_has_default) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: EEPROM access to device %u word 0x%x "
                      "has no configured backing\n",
                      (command & BCM570X_EEPROM_DEVICE_ID) >> 26, word);
        return false;
    }
    /* bge and tg3 both address device 0, which the default image answers. */
    device_id = s->eeprom_blk ? s->eeprom_device_id : 0;
    length = s->eeprom_blk ? s->eeprom_length : BCM570X_EEPROM_DEFAULT_SIZE;
    if (((command & BCM570X_EEPROM_DEVICE_ID) >> 26) != device_id) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: EEPROM device ID %u is not configured\n",
                      (command & BCM570X_EEPROM_DEVICE_ID) >> 26);
        return false;
    }
    if (offset > length - sizeof(bytes)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: EEPROM word 0x%x is outside the %" PRId64
                      "-byte backing\n", word, (int64_t)length);
        return false;
    }

    if (command & BCM570X_EEPROM_READ) {
        if (s->eeprom_blk) {
            ret = blk_pread(s->eeprom_blk, offset, sizeof(bytes), bytes, 0);
            if (ret < 0) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "bcm570x: EEPROM read at byte offset 0x%x "
                              "failed: %s\n", offset, strerror(-ret));
                return false;
            }
        } else {
            memcpy(bytes, s->eeprom_default + offset, sizeof(bytes));
        }
        value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
                ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
        bcm570x_regfile_write(s, BCM570X_EEPROM_DATA, value);
        return true;
    }

    if (!s->eeprom_blk || s->eeprom_read_only) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: EEPROM write at byte offset 0x%x "
                      "to read-only backing\n", offset);
        return false;
    }

    value = bcm570x_regfile_read(s, BCM570X_EEPROM_DATA);
    bytes[0] = value;
    bytes[1] = value >> 8;
    bytes[2] = value >> 16;
    bytes[3] = value >> 24;
    ret = blk_pwrite(s->eeprom_blk, offset, sizeof(bytes), bytes, 0);
    if (ret < 0) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: EEPROM write at byte offset 0x%x failed: "
                      "%s\n", offset, strerror(-ret));
        return false;
    }
    return true;
}

static void bcm570x_eeprom_command_write(Bcm570xState *s, uint32_t val)
{
    uint32_t off = BCM570X_EEPROM_ADDR;
    uint32_t old = bcm570x_regfile_read(s, off);
    uint32_t command = val & ~(BCM570X_EEPROM_START |
                               BCM570X_EEPROM_COMPLETE |
                               BCM570X_EEPROM_RESET | 3u);
    bool acknowledge = val & BCM570X_EEPROM_COMPLETE;

    if (val & BCM570X_EEPROM_RESET) {
        bcm570x_regfile_write(s, off, BCM570X_EEPROM_RESET);
        bcm570x_regfile_write(s, BCM570X_EEPROM_DATA, 0);
        return;
    }

    if (!acknowledge) {
        command |= old & BCM570X_EEPROM_COMPLETE;
    }
    bcm570x_regfile_write(s, off, command);

    if (!(val & BCM570X_EEPROM_START) ||
        ((old & BCM570X_EEPROM_COMPLETE) && !acknowledge)) {
        return;
    }

    if (bcm570x_eeprom_access(s, command)) {
        command |= BCM570X_EEPROM_COMPLETE;
        bcm570x_regfile_write(s, off, command);
    }
}

static bool bcm570x_is_5704(Bcm570xState *s)
{
    return s->model && strcmp(s->model, "bcm5704") == 0;
}

static bool bcm570x_is_5701(Bcm570xState *s)
{
    return !(s->model && strcmp(s->model, "bcm5704") == 0) &&
           s->device_id == BCM570X_DEVICE_ID;
}

static void bcm570x_eeprom_put_crc(uint8_t *image, int start, int len,
                                   int csum_off)
{
    stl_le_p(image + csum_off, crc32(0, image + start, len));
}

/* The image the driver reads when no backing is given; see the manual page. */
static void bcm570x_eeprom_build_default(Bcm570xState *s)
{
    uint8_t *image = s->eeprom_default;

    memset(image, 0, BCM570X_EEPROM_DEFAULT_SIZE);
    stl_be_p(image, BCM570X_EEPROM_MAGIC);
    bcm570x_eeprom_put_crc(image, 0, BCM570X_EEPROM_BOOT_CSUM,
                           BCM570X_EEPROM_BOOT_CSUM);

    stw_be_p(image + BCM570X_EEPROM_MAC_TAG_OFF, BCM570X_MAC_TAG);
    memcpy(image + BCM570X_EEPROM_MAC_TAG_OFF + 2, s->conf.macaddr.a,
           sizeof(s->conf.macaddr.a));
    stl_be_p(image + BCM570X_EEPROM_HWCFG_OFF, BCM570X_HWCFG_MEDIA_COPPER);
    bcm570x_eeprom_put_crc(image, BCM570X_EEPROM_MFG_START,
                           BCM570X_EEPROM_MFG_CSUM - BCM570X_EEPROM_MFG_START,
                           BCM570X_EEPROM_MFG_CSUM);
    s->eeprom_has_default = true;
}

static bool bcm570x_eeprom_realize(Bcm570xState *s, Error **errp)
{
    int64_t block_length;
    int64_t length;
    uint64_t permissions;

    s->mig_eeprom_device_id = s->eeprom_device_id;
    if (!s->eeprom_blk) {
        if (s->eeprom_device_id != BCM570X_EEPROM_NO_DEVICE_ID) {
            error_setg(errp, "bcm570x: eeprom-device-id requires eeprom");
            return false;
        }
        if (bcm570x_is_5701(s)) {
            bcm570x_eeprom_build_default(s);
        }
        return true;
    }

    if (s->eeprom_device_id > 7) {
        error_setg(errp,
                   "bcm570x: eeprom requires eeprom-device-id in 0..7");
        return false;
    }
    if (!bcm570x_is_5701(s)) {
        error_setg(errp,
                   "bcm570x: eeprom backing is supported only for BCM5701 "
                   "device ID 0x%04x", BCM570X_DEVICE_ID);
        return false;
    }

    block_length = blk_getlength(s->eeprom_blk);
    if (block_length < 0) {
        error_setg(errp, "bcm570x: cannot determine EEPROM backend length");
        return false;
    }
    length = blk_get_full_raw_file_length(s->eeprom_blk);
    if (length < 0) {
        error_setg(errp,
                   "bcm570x: EEPROM backing must expose an exact raw-file "
                   "length");
        return false;
    }
    if (length < BCM570X_EEPROM_MIN_SIZE ||
        length > BCM570X_EEPROM_MAX_SIZE || (length & 3)) {
        error_setg(errp,
                   "bcm570x: EEPROM backing must be 4 to 65536 bytes "
                   "and a multiple of four");
        return false;
    }

    s->eeprom_read_only = !blk_supports_write_perm(s->eeprom_blk);
    permissions = BLK_PERM_CONSISTENT_READ |
                  (s->eeprom_read_only ? 0 : BLK_PERM_WRITE);
    if (blk_set_perm(s->eeprom_blk, permissions, BLK_PERM_ALL, errp) < 0) {
        return false;
    }
    s->eeprom_length = length;
    s->eeprom_configured = true;
    s->mig_eeprom_device_id = s->eeprom_device_id;
    s->mig_eeprom_length = length;
    s->mig_eeprom_configured = true;
    s->mig_eeprom_read_only = s->eeprom_read_only;
    return true;
}

static void bcm570x_bufmgr_start(void *opaque)
{
    Bcm570xState *s = opaque;

    if (s->bufmgr_start_pending) {
        s->bufmgr_start_pending = false;
        bcm570x_regfile_write(s, BCM570X_BUFMGR_MODE,
                             bcm570x_regfile_read(s, BCM570X_BUFMGR_MODE) |
                             BCM570X_BUFMGR_MODE_ENABLE);
    }
}

static void bcm570x_bufmgr_cancel_start(Bcm570xState *s)
{
    s->bufmgr_start_pending = false;
    timer_del(&s->bufmgr_start_timer);
}

static uint32_t bcm570x_sram_read(Bcm570xState *s, uint32_t off)
{
    uint32_t o = off & (BCM570X_SRAM_SIZE - 1);

    return s->sram[o >> 2];
}

static void bcm570x_sram_write(Bcm570xState *s, uint32_t off, uint32_t val)
{
    off &= (BCM570X_SRAM_SIZE - 1);

    /*
     * The firmware mailbox stands in for the on-chip bootcode: it reads back
     * the one's-complement of whatever was last written, so the driver's
     * magic reads as the ready value at once, no bootcode to run.
     */
    if (off == BCM570X_SRAM_FW_MBOX) {
        val = ~val;
    }
    s->sram[off >> 2] = val;
}

/*
 * Count a frame the receive path discarded for want of a posted descriptor,
 * at the SRAM offset PG105 documents for `nicNoMoreRXBDs` (see
 * BCM570X_SRAM_STATS_NO_MORE_RXBDS). A plain read-increment-write through the
 * same SRAM backing store every other on-chip location uses, so it
 * round-trips through the BAR0 and indirect memory windows identically.
 */
static void bcm570x_stats_bump_no_more_rxbds(Bcm570xState *s)
{
    uint32_t off = BCM570X_SRAM_STATS_NO_MORE_RXBDS;

    bcm570x_sram_write(s, off, bcm570x_sram_read(s, off) + 1);
}

/*
 * The chip id MISC_CTL[31:16] presents, from which the driver reads the part.
 */
static uint16_t bcm570x_chip_id(Bcm570xState *s)
{
    switch (s->device_id) {
    case 0x1648:    /* BCM5704 copper */
    case 0x16a8:    /* BCM5704S SerDes */
        return BCM570X_CHIPID_BCM5704;
    default:        /* BCM5701 single-port, the SGI board default */
        return BCM570X_CHIPID_BCM5701;
    }
}

/*
 * The interrupt is a level, not an edge: the chip asserts INTA while it has a
 * status-block update the driver has not taken (irq_pending) and neither mask
 * is set: the interrupt mailbox (irq_masked) nor the global
 * MISC_CTL.MASK_PCI_INTR. PCISTATE.INTR_NOT_ACTIVE mirrors the inverse, so
 * the driver's shared-interrupt spurious check (bge_intr) reads true exactly
 * when the line is down. Recompute the config bit and drive the wire together
 * so the two never disagree; the Bridge follows this level to the Hub.
 */
static bool bcm570x_irq_active(Bcm570xState *s)
{
    uint32_t misc = pci_get_long(PCI_DEVICE(s)->config + BCM570X_PCI_MISC_CTL);

    return s->irq_pending && !s->irq_masked &&
           !(misc & BCM570X_MISCCTL_MASK_PCI_INTR);
}

static void bcm570x_update_irq(Bcm570xState *s)
{
    PCIDevice *pci = PCI_DEVICE(s);
    bool active = bcm570x_irq_active(s);
    uint32_t pcistate = pci_get_long(pci->config + BCM570X_PCI_PCISTATE);

    if (active) {
        pcistate &= ~BCM570X_PCISTATE_INTR_NOT_ACTIVE;
    } else {
        pcistate |= BCM570X_PCISTATE_INTR_NOT_ACTIVE;
    }
    pci_set_long(pci->config + BCM570X_PCI_PCISTATE, pcistate);
    if (trace_event_get_state_backends(TRACE_BCM570X_IRQ_LEVEL)) {
        bool global_masked =
            pci_get_long(pci->config + BCM570X_PCI_MISC_CTL) &
            BCM570X_MISCCTL_MASK_PCI_INTR;

        trace_bcm570x_irq_level(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                s->irq_pending, s->irq_masked, global_masked,
                                active);
    }
    pci_set_irq(pci, active);
}

/*
 * Present the station address the two ways a driver may read it at attach:
 * the SRAM mailbox at 0x0C14, tagged
 * 0x484B in its high half, which bge_attach reads first; and MAC address
 * filter slot 0, which the chip loads from
 * the serial EEPROM at power-on and a driver may read straight from. The
 * on-chip bootcode owns both, so every reset
 * re-populates them.
 */
static void bcm570x_load_station_address(Bcm570xState *s)
{
    const uint8_t *m = s->conf.macaddr.a;
    uint32_t hi = ((uint32_t)m[0] << 8) | m[1];
    uint32_t lo = ((uint32_t)m[2] << 24) | ((uint32_t)m[3] << 16) |
                  ((uint32_t)m[4] << 8) | m[5];

    bcm570x_sram_write(s, BCM570X_SRAM_MAC_HI,
                       ((uint32_t)BCM570X_MAC_TAG << 16) | hi);
    bcm570x_sram_write(s, BCM570X_SRAM_MAC_LO, lo);
    if (bcm570x_is_5704(s)) {
        /* The MAC registers load from this function's copy in the NVRAM. */
        m = s->nvram + 2 + (PCI_FUNC(PCI_DEVICE(s)->devfn) ?
                            BCM570X_NVRAM_MAC_B : BCM570X_NVRAM_MAC_A);
        hi = ((uint32_t)m[0] << 8) | m[1];
        lo = ((uint32_t)m[2] << 24) | ((uint32_t)m[3] << 16) |
             ((uint32_t)m[4] << 8) | m[5];
    }
    bcm570x_regfile_write(s, BCM570X_MAC_ADDR_0_HIGH, hi);
    bcm570x_regfile_write(s, BCM570X_MAC_ADDR_0_LOW, lo);
}

/* Discard frames tied to the old rings and reopen backend delivery. */
static void bcm570x_reset_rx_queue(Bcm570xState *s)
{
    if (s->nic) {
        NetClientState *nc = qemu_get_queue(s->nic);

        /*
         * The purge helper first retries the queue. With reset registers that
         * delivery is refused and sets receive_disabled again before the
         * packet is purged, so clear the gate explicitly afterwards.
         */
        qemu_flush_or_purge_queued_packets(nc, true);
        nc->receive_disabled = 0;
    }
    s->rx_flush_pending = false;
    s->backend_rx_deferred = false;
    s->rx_shortage_drops = 0;
    s->rx_std_shortage_drops = 0;
}

static void bcm570x_nvram_put_mac(Bcm570xState *s, unsigned off,
                                  const uint8_t *mac)
{
    stw_be_p(s->nvram + off, BCM570X_MAC_TAG);
    memcpy(s->nvram + off + 2, mac, 6);
}

/* A function's core reset drops its NVRAM lock and restores the config. */
static void bcm570x_nvram_reset(Bcm570xState *s)
{
    s->nvram_req = 0;
    s->nvram_won = 0;
    bcm570x_regfile_write(s, BCM570X_NVRAM_CFG1, BCM570X_NVRAM_CFG1_RESET);
}

/* Done is write-one-to-clear; doit runs the command at once. */
static void bcm570x_nvram_command(Bcm570xState *s, uint32_t val)
{
    uint32_t cmd = bcm570x_regfile_read(s, BCM570X_NVRAM_CMD);
    uint32_t addr = bcm570x_regfile_read(s, BCM570X_NVRAM_ADDR) &
                    (BCM570X_NVRAM_SIZE - 1) & ~3u;

    if (val & BCM570X_NVRAM_CMD_RESET) {
        bcm570x_regfile_write(s, BCM570X_NVRAM_CMD, 0);
        return;
    }
    cmd = (val & ~(BCM570X_NVRAM_CMD_DONE | BCM570X_NVRAM_CMD_DOIT)) |
          (cmd & ~val & BCM570X_NVRAM_CMD_DONE);
    if (val & BCM570X_NVRAM_CMD_DOIT) {
        if ((val & BCM570X_NVRAM_CMD_WR) && (val & BCM570X_NVRAM_CMD_ERASE)) {
            qemu_log_mask(LOG_UNIMP, "bcm570x: NVRAM erase is not modelled\n");
        } else if (val & BCM570X_NVRAM_CMD_WR) {
            stl_be_p(s->nvram + addr,
                     bcm570x_regfile_read(s, BCM570X_NVRAM_WRDATA));
        } else {
            bcm570x_regfile_write(s, BCM570X_NVRAM_RDDATA,
                                  ldl_be_p(s->nvram + addr));
        }
        cmd |= BCM570X_NVRAM_CMD_DONE;
    }
    bcm570x_regfile_write(s, BCM570X_NVRAM_CMD, cmd);
}

/* Requests set in bits 3:0 and clear in 7:4; the lowest wins and keeps it. */
static void bcm570x_nvram_arb_write(Bcm570xState *s, uint32_t val)
{
    s->nvram_req = (s->nvram_req | (val & 0xf)) & ~((val >> 4) & 0xf);
    s->nvram_won &= s->nvram_req;
    if (!s->nvram_won && s->nvram_req) {
        s->nvram_won = s->nvram_req & -s->nvram_req;
    }
}

/*
 * A global reset (the driver's write of MISC_CFG.RESET_CORE_CLOCKS, by either
 * access path) returns the register file to its reset values, keeps the
 * on-chip SRAM, re-arms the SRAM handshake mailbox to the firmware-ready
 * complement (the on-chip bootcode's ready signal), and re-populates the
 * MAC-address mailbox the bootcode also owns. Writing the magic through
 * the complementing mailbox leaves the ready value, so a driver that wrote
 * the magic before the reset (bge/tg3) still reads ready afterwards. The
 * trigger bit is not written back, so MISC_CFG bit 0 self-clears for the
 * driver's poll. The PCI config the driver saves and restores by hand, the
 * chip id in MISC_CTL among it, is untouched.
 */
static void bcm570x_global_reset(Bcm570xState *s)
{
    bcm570x_bufmgr_cancel_start(s);
    memset(s->regfile, 0, sizeof(s->regfile));
    if (bcm570x_is_5704(s)) {
        bcm570x_nvram_reset(s);
    }
    /* The guide: internal memory "remains unchanged after reset". */
    s->tx_cons = 0;
    s->status_tx_cons = 0;
    s->status_rx_prod = 0;
    s->rx_prod_staged = 0;
    s->rx_std_cons = 0;
    s->rx_jumbo_cons = 0;
    sgi_net_rx_latency_reset(&s->rx_latency);
    s->irq_masked = true;
    s->irq_pending = false;
    s->status_kick_done = false;
    s->status_tag = 0;
    s->rx_coal_pending = 0;
    s->tx_coal_pending = 0;
    s->rx_coal_expired = false;
    s->tx_coal_expired = false;
    if (s->rx_flush_bh) {
        qemu_bh_cancel(s->rx_flush_bh);
    }
    bcm570x_reset_rx_queue(s);
    timer_del(&s->coal_timer);
    timer_del(&s->tx_coal_timer);
    bcm570x_sram_write(s, BCM570X_SRAM_FW_MBOX, BCM570X_FW_MAGIC);
    bcm570x_load_station_address(s);
    bcm570x_update_irq(s);
}

/*
 * A host address held in a register or RCB pair is the high word at the lower
 * offset and the low word at the next.  With ENDIAN_WORDSWAP set, a 32-bit
 * target access at +0 of an on-chip eight-byte field reaches its more
 * significant word (Figure 93 of the family programmer's guide; established
 * for 32-bit phases), which is the setting the drivers use.  The model gives
 * the pair no further exchange.
 *
 * A 64-bit target phase with the word swap set is unknown: the guide draws no
 * figure for it.  The BAR accepts no 64-bit access, so such a phase is
 * rejected and logged in bcm570x_bar0_accepts() rather than guessed at.  The
 * swap-clear 32-bit case (the low word at +0) is not modelled; no driver
 * leaves the swap clear.
 */
static uint64_t bcm570x_compose_hostaddr(uint32_t hi, uint32_t lo)
{
    return ((uint64_t)hi << 32) | lo;
}

/*
 * The chip's own DMA byte-swap controls, MODE_CTL bits 5 and 4 for frame data
 * and bits 2 and 1 for everything else (descriptors, status block), act "when
 * DMAing across the PCI bus" [57XX-PG105-R, Table 429]. The chip is
 * big-endian internally with a 64-bit memory. Its internal byte at lane l of a
 * doubleword (lane 0 the most significant) goes on PCI byte 7 - l with no swap
 * and on PCI byte l with both swaps set. For frame data every combination is
 * established by the programmer's guide, Tables 102-109, at both bus widths:
 * the word swap exchanges the two 32-bit halves of a doubleword and the byte
 * swap reverses the bytes within each half, which gives the PCI byte
 *
 *     lane ^ (7 ^ (byteswap ? 3 : 0) ^ (wordswap ? 4 : 0))
 *
 * in the same aligned doubleword. For non-frame data (descriptors, status
 * block) the same rule is applied to the no-swap and all-swaps cases the guide
 * states, and inferred for the single-swap cases. The permutation depends on
 * the PCI address alone, so it is the same for 32-bit and 64-bit data
 * phases. A transfer's chip-side lane is its PCI address modulo 8, an
 * approximation: the chip's internal buffer alignment is not modelled.
 *
 * The result is the bus's native view of the card. How those bytes reach
 * guest memory is the host bridge's business and pci_dma_* carries it.
 */
static unsigned int bcm570x_lane_xor(Bcm570xState *s, bool frame)
{
    uint32_t mode = bcm570x_regfile_read(s, BCM570X_MODE_CTL);
    bool bswap = mode & (frame ? BCM570X_MODE_BYTESWAP_DATA :
                                 BCM570X_MODE_BYTESWAP_NONFRAME);
    bool wswap = mode & (frame ? BCM570X_MODE_WORDSWAP_DATA :
                                 BCM570X_MODE_WORDSWAP_NONFRAME);

    return 7 ^ (bswap ? 3 : 0) ^ (wswap ? 4 : 0);
}

/*
 * Bring the chip's internal image of [addr, addr + len) onto the bus, or the
 * reverse. The image is what the chip's documented layouts describe; the bus
 * bytes are the image with each aligned doubleword's bytes permuted by
 * lane_xor. Writes touch only the lanes the transfer covers, as the chip's
 * byte enables do: whole doublewords go out as one transfer and the partial
 * ends one byte at a time. Reads fetch the covering doublewords. rd is the
 * destination of a read and wr the source of a write; a zero-length transfer
 * does nothing.
 */
static MemTxResult bcm570x_dma_xfer(Bcm570xState *s, uint64_t addr,
                                    uint8_t *rd, const uint8_t *wr,
                                    unsigned int len, bool frame)
{
    PCIDevice *pci = PCI_DEVICE(s);
    unsigned int t = bcm570x_lane_xor(s, frame);
    unsigned int i = 0, j;
    MemTxResult res;

    if (len == 0) {
        return MEMTX_OK;
    }

    if (!wr) {
        uint64_t astart = addr & ~(uint64_t)7;
        unsigned int lead = addr - astart;
        unsigned int span = (lead + len + 7) & ~7u;
        g_autofree uint8_t *tmp = g_malloc(span);

        res = pci_dma_read(pci, astart, tmp, span);
        if (res == MEMTX_OK) {
            for (j = 0; j < len; j++) {
                unsigned int p = lead + j;

                rd[j] = tmp[(p & ~7u) + ((p & 7) ^ t)];
            }
        }
        return res;
    }

    while (i < len) {
        uint64_t a = addr + i;

        if ((a & 7) == 0 && len - i >= 8) {
            unsigned int run = (len - i) & ~7u;
            g_autofree uint8_t *tmp = g_malloc(run);

            for (j = 0; j < run; j++) {
                tmp[(j & ~7u) + ((j & 7) ^ t)] = wr[i + j];
            }
            res = pci_dma_write(pci, a, tmp, run);
            if (res != MEMTX_OK) {
                return res;
            }
            i += run;
        } else {
            uint8_t b = wr[i];

            res = pci_dma_write(pci, (a & ~(uint64_t)7) + ((a & 7) ^ t),
                                &b, 1);
            if (res != MEMTX_OK) {
                return res;
            }
            i++;
        }
    }
    return MEMTX_OK;
}

/* Descriptors, rings and the status block: the non-frame swap controls. */
static MemTxResult bcm570x_dma_read_buf(Bcm570xState *s, uint64_t addr,
                                        void *buf, unsigned int len)
{
    return bcm570x_dma_xfer(s, addr, buf, NULL, len, false);
}

static MemTxResult bcm570x_dma_write_buf(Bcm570xState *s, uint64_t addr,
                                         const void *buf, unsigned int len)
{
    return bcm570x_dma_xfer(s, addr, NULL, buf, len, false);
}

/*
 * Fields of the chip's internal image: big-endian, with a 16-bit field in the
 * half of its 32-bit word the big-endian structure puts it in. The model's
 * field offsets name the little-endian layout, so a 16-bit field's image
 * offset is its offset xor 2.
 */
static uint32_t bcm570x_dma_ld32(const uint8_t *p)
{
    return ldl_be_p(p);
}

static uint16_t bcm570x_dma_ld16(const uint8_t *p)
{
    return lduw_be_p((const uint8_t *)((uintptr_t)p ^ 2));
}

static void bcm570x_dma_st32(uint8_t *p, uint32_t v)
{
    stl_be_p(p, v);
}

static void bcm570x_dma_st16(uint8_t *p, uint16_t v)
{
    stw_be_p((uint8_t *)((uintptr_t)p ^ 2), v);
}

/* Frame payload: the frame-data swap controls. */
static MemTxResult bcm570x_frame_dma_read(Bcm570xState *s, uint64_t phys,
                                          uint8_t *dst, unsigned int len)
{
    return bcm570x_dma_xfer(s, phys, dst, NULL, len, true);
}

static MemTxResult bcm570x_frame_dma_write(Bcm570xState *s, uint64_t phys,
                                           const uint8_t *src,
                                           unsigned int len)
{
    return bcm570x_dma_xfer(s, phys, NULL, src, len, true);
}

/*
 * DMA the status block to the host address the driver programmed through the
 * host-coalescing block, but only while that block is enabled, the driver
 * gates it and reads the transmit/receive progress from there rather than a
 * register. The chip owns the block, so the model builds it whole each time.
 *
 * The block is built as the chip's internal big-endian image and reaches the
 * bus through the non-frame swap controls. Host address composition keeps its
 * MISC_CTL handling.
 */
static bool bcm570x_post_status_block(Bcm570xState *s)
{
    uint8_t blk[BCM570X_STATUS_BLK_SIZE];
    uint64_t base;
    uint8_t next_tag;

    if (!(bcm570x_regfile_read(s, BCM570X_HCC_MODE) & BCM570X_HCC_MODE_ENABLE)) {
        return false;
    }

    base = bcm570x_compose_hostaddr(
               bcm570x_regfile_read(s, BCM570X_HCC_STATUSBLK_ADDR_HI),
               bcm570x_regfile_read(s, BCM570X_HCC_STATUSBLK_ADDR_LO));

    memset(blk, 0, sizeof(blk));
    next_tag = s->status_tag + 1;
    bcm570x_dma_st32(blk, BCM570X_STATFLAG_UPDATED |
                     (bcm570x_regfile_read(s, BCM570X_MAC_STATUS) &
                      BCM570X_MACSTATUS_LNKSTATE_CHANGED ?
                      BCM570X_STATFLAG_LINK_CHG : 0));
    bcm570x_dma_st32(blk + BCM570X_STATUS_TAG_OFF, next_tag);
    stw_be_p(blk + BCM570X_STATUS_RX_STD_CONS_IMAGE_OFF,
             s->rx_std_cons);
    stw_be_p(blk + BCM570X_STATUS_RX_JUMBO_CONS_IMAGE_OFF,
             s->rx_jumbo_cons);
    bcm570x_dma_st16(blk + BCM570X_STATUS_TX_CONS_OFF, s->status_tx_cons);
    bcm570x_dma_st16(blk + BCM570X_STATUS_RX_PROD_OFF, s->status_rx_prod);
    if (bcm570x_dma_write_buf(s, base, blk, sizeof(blk)) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: status block write at 0x%" PRIx64
                      " failed; update not posted\n", base);
        return false;
    }
    s->status_tag = next_tag;
    if (trace_event_get_state_backends(TRACE_BCM570X_RX_STATUS_PUBLISH)) {
        trace_bcm570x_rx_status_publish(
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), base, s->status_tag,
            s->status_rx_prod, s->status_tx_cons);
    }

    /*
     * The line asserts while an update is pending and interrupts are
     * unmasked, and drops when the driver writes the interrupt mailbox.
     */
    s->irq_pending = true;
    bcm570x_update_irq(s);
    return true;
}


/*
 * When the host-coalescing block writes the status block, and when it does
 * not. The guide gives four criteria and no others [57XX-PG105-R, printed
 * page 63]: receive descriptors consumed since the last update reaching
 * RX_MAX_COAL_BDS (0x3c10); send descriptors consumed reaching
 * TX_MAX_COAL_BDS (0x3c14); the receive coalescing timer expiring with a
 * frame received since the last update; or the send coalescing timer expiring
 * with a send consumer advanced since then. A register left at zero turns its
 * criterion off, so a guest that programs none has asked to be told nothing
 * [printed pages 453-454].
 *
 * Each timer is reloaded by a status-block update whatever caused it, never
 * by the event that is waiting, and once it has run out it stays run out. On
 * an idle ring the next arrival is therefore reported as it lands rather than
 * waiting out a fresh budget [printed page 453].
 */

/* The driver programs both coalescing tick budgets in microseconds. */
#define BCM570X_COAL_TICK_NS 1000

/* A status DMA the guest's address refused is retried no slower than this. */
#define BCM570X_COAL_RETRY_MAX_NS (250 * SCALE_MS)

static void bcm570x_coal_arm_one(Bcm570xState *s, QEMUTimer *timer,
                                 unsigned int ticks_reg, bool *expired)
{
    uint32_t ticks = bcm570x_regfile_read(s, ticks_reg);

    *expired = false;
    if (ticks == 0) {
        timer_del(timer);
        return;
    }
    timer_mod(timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)ticks * BCM570X_COAL_TICK_NS);
}

/* Both budgets restart together: one update reports every ring. */
static void bcm570x_coal_arm(Bcm570xState *s)
{
    bcm570x_coal_arm_one(s, &s->coal_timer, BCM570X_HCC_RX_COAL_TICKS,
                         &s->rx_coal_expired);
    bcm570x_coal_arm_one(s, &s->tx_coal_timer, BCM570X_HCC_TX_COAL_TICKS,
                         &s->tx_coal_expired);
}

/*
 * A driver with no link-change register (tg3 on a 5701) learns of a link
 * change from the status block's flag, so the PHY's settle posts an update.
 */
static void bcm570x_link_changed(void *opaque, int n, int level)
{
    Bcm570xState *s = opaque;

    if (!level || !s->link_change_status) {
        return;
    }
    bcm570x_regfile_write(s, BCM570X_MAC_STATUS,
                          bcm570x_regfile_read(s, BCM570X_MAC_STATUS) |
                          BCM570X_MACSTATUS_LNKSTATE_CHANGED);
    bcm570x_post_status_block(s);
}

/*
 * One host update. All the ring indices are in one status block, so whichever
 * criterion fired reports every ring and restarts every count and timer.
 */
static bool bcm570x_status_update(Bcm570xState *s)
{
    if (!bcm570x_post_status_block(s)) {
        return false;
    }
    s->rx_coal_pending = 0;
    s->tx_coal_pending = 0;
    bcm570x_coal_arm(s);
    return true;
}

/*
 * Retry later instead of spinning on an address the guest has not repaired.
 */
static void bcm570x_arm_coal_retry(QEMUTimer *timer, uint32_t ticks)
{
    uint64_t ns = ticks ? (uint64_t)ticks * BCM570X_COAL_TICK_NS :
                  BCM570X_COAL_TICK_NS;

    timer_mod(timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              MIN(ns, BCM570X_COAL_RETRY_MAX_NS));
}

static void bcm570x_rx_coal_flush(Bcm570xState *s)
{
    if (s->rx_coal_pending == 0 || bcm570x_status_update(s)) {
        return;
    }
    bcm570x_arm_coal_retry(&s->coal_timer,
                           bcm570x_regfile_read(s, BCM570X_HCC_RX_COAL_TICKS));
}

/*
 * The receive budget ran out. It reports whatever arrived since the last
 * update; with nothing to report it stays expired, and the next frame is
 * reported as it lands.
 */
static void bcm570x_rx_coal_timer(void *opaque)
{
    Bcm570xState *s = opaque;

    s->rx_coal_expired = true;
    bcm570x_rx_coal_flush(s);
}

static void bcm570x_tx_coal_flush(Bcm570xState *s)
{
    if (s->tx_coal_pending == 0 || bcm570x_status_update(s)) {
        return;
    }
    bcm570x_arm_coal_retry(&s->tx_coal_timer,
                           bcm570x_regfile_read(s, BCM570X_HCC_TX_COAL_TICKS));
}

static void bcm570x_tx_coal_timer(void *opaque)
{
    Bcm570xState *s = opaque;

    s->tx_coal_expired = true;
    bcm570x_tx_coal_flush(s);
}

/*
 * Count the descriptors this doorbell completed, and report them once the
 * count criterion is met or the send budget has already run out.
 *
 * A doorbell that completes nothing is reported anyway, which no criterion
 * covers: bring-up here leans on that update arriving, and the register tests
 * provoke a status DMA with it. This is a known deviation from the coalescing
 * contract, not an established hardware behaviour.
 */
static void bcm570x_tx_coalesce(Bcm570xState *s,
                                unsigned int completed_descs)
{
    uint32_t max_bds = bcm570x_regfile_read(s, BCM570X_HCC_TX_MAX_COAL_BDS);

    if (completed_descs == 0) {
        bcm570x_status_update(s);
        return;
    }
    s->tx_coal_pending += completed_descs;
    if ((max_bds != 0 && s->tx_coal_pending >= max_bds) ||
        s->tx_coal_expired) {
        bcm570x_tx_coal_flush(s);
    }
}

/* A received frame filled a return-ring descriptor. */
static void bcm570x_rx_coalesce(Bcm570xState *s)
{
    uint32_t max_bds = bcm570x_regfile_read(s, BCM570X_HCC_RX_MAX_COAL_BDS);

    s->rx_coal_pending++;
    if ((max_bds != 0 && s->rx_coal_pending >= max_bds) ||
        s->rx_coal_expired) {
        bcm570x_rx_coal_flush(s);
    }
}

/*
 * A coalescing budget was reprogrammed. A running timer keeps the value it
 * was loaded with, since the chip reloads one only at a status-block update;
 * one that is not running starts here, because nothing else would ever start
 * it.
 */
static void bcm570x_coal_ticks_written(Bcm570xState *s, QEMUTimer *timer,
                                       unsigned int ticks_reg, bool *expired)
{
    if (!(bcm570x_regfile_read(s, BCM570X_HCC_MODE) &
          BCM570X_HCC_MODE_ENABLE) || *expired || timer_pending(timer)) {
        return;
    }
    bcm570x_coal_arm_one(s, timer, ticks_reg, expired);
}

static bool bcm570x_rx_ready(Bcm570xState *s);
static void bcm570x_retry_rx_flush(Bcm570xState *s);

/*
 * Take the frames the peer still holds. The drain runs from a bottom half so
 * nothing is delivered underneath the register write that made room: the
 * guest resumes first, and the completion and its status update land the way
 * an unsolicited frame would. It is scheduled through record/replay, so a
 * replay delivers at the same instruction its recording did.
 */
static void bcm570x_rx_flush(void *opaque)
{
    Bcm570xState *s = opaque;

    s->rx_flush_pending = false;
    qemu_flush_queued_packets(qemu_get_queue(s->nic));
}

/*
 * The arrival line freed a slot. A frame refused for a full line was recorded
 * as a deferred flush on its way out, exactly as a frame refused for a full
 * ring is, so this goes through the same interrupt-acknowledgement rule they
 * both wait on rather than around it. Releasing a queued frame outside that
 * rule is a separate question about the rule itself, and not this one.
 */
static void bcm570x_rx_latency_drain(void *opaque)
{
    bcm570x_retry_rx_flush(opaque);
}

/*
 * Publish a receive whose return descriptor is already written: move the
 * producer the status block reports and let the coalescing block report it.
 * Held behind the arrival floor by sgi_net_rx_latency_hold().
 */
static bool bcm570x_rx_publish(void *opaque, const void *record)
{
    Bcm570xState *s = opaque;
    const Bcm570xRxDone *done = record;

    s->status_rx_prod = done->status_rx_prod;
    bcm570x_rx_coalesce(s);
    /*
     * Always published: the coalescing block owns the status-block DMA and
     * retries a refused one itself (bcm570x_rx_coal_flush).
     */
    return true;
}

/*
 * Hold the frame at the peer's queue head. Whatever refused it (an empty
 * producer ring, a full return ring, or DMA failure on a bad address) is
 * repaired by the guest through a receive-ready register, and that write is
 * what retries it.
 */
static void bcm570x_defer_rx_flush(Bcm570xState *s)
{
    s->rx_flush_pending = true;
}

static void bcm570x_retry_rx_flush(Bcm570xState *s)
{
    /*
     * Whatever made the chip ready again (a posted buffer or a consumer index
     * the driver moved) is also the moment to retry a completion the chip
     * could not write.
     */
    sgi_net_rx_latency_ready(&s->rx_latency);

    if (s->rx_flush_pending && bcm570x_rx_ready(s)) {
        replay_bh_schedule_event(s->rx_flush_bh);
    }
}

/*
 * Ring the transmit doorbell: send every descriptor from the chip's consumer
 * up to the producer index the driver just wrote, then report the new
 * consumer through the status block.
 *
 * The producer is a descriptor index the driver reduces modulo the ring
 * length itself (the ring holds 512 descriptors), so it is inherently
 * descriptor-aligned; the failure mode is an index past the ring, which --
 * left unguarded makes the walk chase a consumer it never reaches and the
 * mailbox write never return. That is the IOC3 ethernet review's first
 * finding, so an out-of-range index logs a guest error and returns, and the
 * walk is bounded by the ring length regardless. A re-entrancy flag holds
 * across the send so a peer that calls synchronously back into the ring
 * cannot corrupt its state.
 */
/*
 * Finish the checksums the driver left to the card. The lengths in the frame
 * were composed by the guest, so an IPv4 header shorter than its own minimum,
 * or lengths reaching past what arrived, would walk the helper off the end of
 * the buffer: decline the offload rather than trust them.
 */
static void bcm570x_tx_offload_checksum(uint8_t *frame, unsigned int len,
                                        uint16_t flags)
{
    unsigned int ihl, total;
    int csum = 0;

    if (len < 14 + 20 || lduw_be_p(frame + 12) != 0x0800) {
        return;
    }
    if ((frame[14] >> 4) != 4) {
        return;
    }
    ihl = (frame[14] & 0x0f) * 4;
    total = lduw_be_p(frame + 16);
    if (ihl < 20 || total < ihl || 14 + total > len) {
        return;
    }

    if (flags & BCM570X_TXBDFLAG_IP_CKSUM) {
        csum |= CSUM_IP;
    }
    if (flags & BCM570X_TXBDFLAG_TCP_UDP_CKSUM) {
        csum |= CSUM_TCP | CSUM_UDP;
    }
    net_checksum_calculate(frame, len, csum);
}

static void bcm570x_tx_replace_source(Bcm570xState *s, uint8_t *frame,
                                      unsigned int len, uint16_t flags)
{
    unsigned int slot;
    uint32_t hi, lo;

    if (!(flags & BCM570X_TXBDFLAG_INSERT_SRC_ADDR) || len < 12) {
        return;
    }

    slot = (flags & BCM570X_TXBDFLAG_CHOOSE_SRC_ADDR) >>
           BCM570X_TXBDFLAG_SRC_ADDR_SHIFT;
    hi = bcm570x_regfile_read(s, BCM570X_MAC_ADDR_0_HIGH +
                              slot * BCM570X_MAC_ADDR_STRIDE);
    lo = bcm570x_regfile_read(s, BCM570X_MAC_ADDR_0_LOW +
                              slot * BCM570X_MAC_ADDR_STRIDE);
    frame[6] = hi >> 8;
    frame[7] = hi;
    stl_be_p(frame + 8, lo);
}

typedef struct Bcm570xTxLsoLayout {
    unsigned int ihl;
    unsigned int thl;
    unsigned int hdr;
    unsigned int payload;
} Bcm570xTxLsoLayout;

static bool bcm570x_tx_lso_layout(const uint8_t *frame, unsigned int len,
                                  unsigned int mss,
                                  Bcm570xTxLsoLayout *layout)
{
    unsigned int ihl, thl, hdr, payload, ip_len;

    if (len < 14 + 20 + 20 || lduw_be_p(frame + 12) != 0x0800 ||
        (frame[14] >> 4) != 4 || frame[23] != 6) {
        return false;
    }
    ihl = (frame[14] & 0x0f) * 4;
    if (ihl < 20 || 14 + ihl + 20 > len) {
        return false;
    }
    ip_len = lduw_be_p(frame + 16);
    if ((lduw_be_p(frame + 20) & (IP_OFFMASK | IP_MF)) != 0 ||
        ip_len < ihl + 20 || 14 + ip_len != len) {
        return false;
    }
    thl = (frame[14 + ihl + 12] >> 4) * 4;
    hdr = 14 + ihl + thl;
    if (thl < 20 || ihl + thl > ip_len || mss == 0 ||
        hdr + mss > BCM570X_MAX_FRAME) {
        return false;
    }
    payload = ip_len - ihl - thl;
    if (payload <= mss) {
        return false;
    }

    if (layout) {
        layout->ihl = ihl;
        layout->thl = thl;
        layout->hdr = hdr;
        layout->payload = payload;
    }
    return true;
}

static void bcm570x_tx_pkt_release(void *context, void *base, size_t len)
{
    /* The fragment points at bcm570x_tx_kick()'s frame buffer. */
}

static bool bcm570x_tx_vnet_segment(Bcm570xState *s, uint8_t *frame,
                                    unsigned int len, unsigned int mss)
{
    struct virtio_net_hdr *vhdr;
    Bcm570xTxLsoLayout layout;
    bool sent = false;

    if (!s->has_vnet_hdr ||
        !bcm570x_tx_lso_layout(frame, len, mss, &layout)) {
        return false;
    }

    net_tx_pkt_reset(s->tx_pkt, bcm570x_tx_pkt_release, NULL);
    if (!net_tx_pkt_add_raw_fragment(s->tx_pkt, frame, len) ||
        !net_tx_pkt_parse(s->tx_pkt) ||
        !net_tx_pkt_build_vheader(s->tx_pkt, true, true, mss)) {
        goto out;
    }
    vhdr = net_tx_pkt_get_vhdr(s->tx_pkt);
    if ((vhdr->gso_type & ~VIRTIO_NET_HDR_GSO_ECN) !=
            VIRTIO_NET_HDR_GSO_TCPV4 ||
        vhdr->hdr_len != layout.hdr) {
        goto out;
    }

    net_tx_pkt_update_ip_checksums(s->tx_pkt);
    sent = net_tx_pkt_send(s->tx_pkt, qemu_get_queue(s->nic));

out:
    net_tx_pkt_reset(s->tx_pkt, bcm570x_tx_pkt_release, NULL);
    return sent;
}

static void bcm570x_send_packet(Bcm570xState *s, const uint8_t *frame,
                                size_t len)
{
    struct virtio_net_hdr vhdr = { };
    struct iovec iov[] = {
        {
            .iov_base = &vhdr,
            .iov_len = sizeof(vhdr),
        }, {
            .iov_base = (void *)frame,
            .iov_len = len,
        },
    };

    if (s->has_vnet_hdr) {
        qemu_sendv_packet(qemu_get_queue(s->nic), iov, G_N_ELEMENTS(iov));
    } else {
        qemu_send_packet(qemu_get_queue(s->nic), frame, len);
    }
}

/*
 * Cut one oversized TCP buffer into segments the peer will accept. The guest
 * hands down a single frame holding many segments' worth of payload; each
 * piece goes out with its own copy of the headers, its own sequence number,
 * and the finishing flags only on the last. Transmitting the buffer whole
 * instead puts a frame on the wire no receiver takes, and the sender then
 * waits out a retransmission timeout for every one of them.
 *
 * Anything that does not look like the IPv4 TCP frame this is for (a short
 * header, lengths that do not fit inside what arrived, or a segment size that
 * would not divide it) is sent unchanged rather than guessed at.
 */
static void bcm570x_tx_segment(Bcm570xState *s, uint8_t *frame,
                               unsigned int len, unsigned int mss,
                               uint16_t flags)
{
    Bcm570xTxLsoLayout layout;
    unsigned int ihl, thl, hdr, payload, off, ip_id;
    uint8_t seg[BCM570X_MAX_FRAME];
    uint32_t seq;

    if (!bcm570x_tx_lso_layout(frame, len, mss, &layout)) {
        goto send_whole;
    }
    ihl = layout.ihl;
    thl = layout.thl;
    hdr = layout.hdr;
    payload = layout.payload;

    seq = ldl_be_p(frame + 14 + ihl + 4);
    ip_id = lduw_be_p(frame + 18);

    for (off = 0; off < payload; off += mss) {
        unsigned int piece = MIN(mss, payload - off);
        bool last = (off + piece >= payload);

        memcpy(seg, frame, hdr);
        memcpy(seg + hdr, frame + hdr + off, piece);

        stw_be_p(seg + 16, ihl + thl + piece);      /* IP total length */
        stw_be_p(seg + 18, ip_id + (off / mss));    /* a fresh identifier */
        stl_be_p(seg + 14 + ihl + 4, seq + off);    /* sequence number */
        if (!last) {
            /* Only the final piece finishes the sender's message. */
            seg[14 + ihl + 13] &= ~0x09;            /* clear FIN and PSH */
        }
        stw_be_p(seg + 24, 0);                      /* recalc checksums */
        stw_be_p(seg + 14 + ihl + 16, 0);
        net_checksum_calculate(seg, hdr + piece, CSUM_IP | CSUM_TCP);

        bcm570x_send_packet(s, seg, hdr + piece);
    }
    return;

send_whole:
    if (flags & (BCM570X_TXBDFLAG_IP_CKSUM | BCM570X_TXBDFLAG_TCP_UDP_CKSUM)) {
        bcm570x_tx_offload_checksum(frame, len, flags);
    }
    bcm570x_send_packet(s, frame, len);
}

static void bcm570x_tx_rollback_to_frame(Bcm570xState *s,
                                         uint16_t frame_start,
                                         unsigned int completed_descs)
{
    s->tx_cons = frame_start;
    s->tx_busy = false;
    if (completed_descs) {
        s->status_tx_cons = frame_start;
        bcm570x_tx_coalesce(s, completed_descs);
    }
    if (s->backend_rx_deferred) {
        s->backend_rx_deferred = false;
        replay_bh_schedule_event(s->rx_flush_bh);
    }
}

static void bcm570x_tx_kick(Bcm570xState *s, uint32_t prod_raw)
{
    uint16_t prod = prod_raw & 0xffff;
    uint32_t maxlen_flags =
        bcm570x_sram_read(s, BCM570X_SRAM_SEND_RING_RCB +
                          BCM570X_RCB_MAXLEN_FLAGS);
    uint16_t ring_len = maxlen_flags >> 16;
    uint64_t ring_base;
    uint8_t frame[BCM570X_MAX_FRAME];
    unsigned int frame_len = 0;
    unsigned int walked = 0;
    unsigned int completed_descs = 0;
    uint16_t frame_flags = 0;
    uint16_t frame_start;
    unsigned int frame_mss = 0;
    bool frame_dropped = false;

    if (ring_len == 0 || prod >= ring_len) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: transmit producer %u out of range "
                      "(ring length %u)\n", prod, ring_len);
        return;
    }
    if (s->tx_busy) {
        return;
    }

    ring_base = bcm570x_compose_hostaddr(
                    bcm570x_sram_read(s, BCM570X_SRAM_SEND_RING_RCB +
                                      BCM570X_RCB_HOSTADDR_HI),
                    bcm570x_sram_read(s, BCM570X_SRAM_SEND_RING_RCB +
                                      BCM570X_RCB_HOSTADDR_LO));

    s->tx_busy = true;
    frame_start = s->tx_cons;
    while (s->tx_cons != prod && walked < ring_len) {
        uint8_t bd[BCM570X_TXBD_SIZE] = { 0 };
        uint64_t buf_addr;
        uint16_t len, flags;

        if (bcm570x_dma_read_buf(s,
                ring_base + (uint64_t)s->tx_cons * BCM570X_TXBD_SIZE,
                bd, sizeof(bd)) != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: transmit descriptor %u read failed; "
                          "ring walk stopped\n", s->tx_cons);
            bcm570x_tx_rollback_to_frame(s, frame_start, completed_descs);
            return;
        }
        buf_addr = ((uint64_t)bcm570x_dma_ld32(bd + BCM570X_TXBD_ADDR_HI)
                    << 32) |
                   bcm570x_dma_ld32(bd + BCM570X_TXBD_ADDR_LO);
        len = bcm570x_dma_ld16(bd + BCM570X_TXBD_LEN);
        flags = bcm570x_dma_ld16(bd + BCM570X_TXBD_FLAGS);

        if (!frame_dropped && frame_len + len <= sizeof(frame)) {
            if (bcm570x_frame_dma_read(s, buf_addr, frame + frame_len,
                                       len) != MEMTX_OK) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "bcm570x: transmit payload read at 0x%" PRIx64
                              " failed; frame left ready to retry\n", buf_addr);
                bcm570x_tx_rollback_to_frame(s, frame_start,
                                             completed_descs);
                return;
            }
            frame_len += len;
        } else if (!frame_dropped) {
            /*
             * The frame overran the buffer. Drop the whole frame and stay in
             * the dropping state across the remaining fragments so a later
             * fragment is not mistaken for a fresh, in-range packet, and
             * resume at the next END.
             */
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: transmit frame exceeds %u bytes, dropped\n",
                          (unsigned int)sizeof(frame));
            frame_dropped = true;
        }

        frame_flags |= flags;
        if (frame_mss == 0) {
            frame_mss = bcm570x_dma_ld16(bd + BCM570X_TXBD_MSS);
        }
        if (flags & BCM570X_TXBDFLAG_END) {
            if (!frame_dropped && frame_len) {
                if (frame_mss == 0) {
                    bcm570x_tx_replace_source(s, frame, frame_len,
                                              frame_flags);
                }
                if (!bcm570x_tx_vnet_segment(s, frame, frame_len, frame_mss)) {
                    bcm570x_tx_segment(s, frame, frame_len, frame_mss,
                                       frame_flags);
                }
            }
            frame_len = 0;
            frame_flags = 0;
            frame_mss = 0;
            frame_dropped = false;
        }

        s->tx_cons = (s->tx_cons + 1) % ring_len;
        walked++;
        if (flags & BCM570X_TXBDFLAG_END) {
            frame_start = s->tx_cons;
            completed_descs = walked;
        }
    }
    if (s->tx_cons != frame_start) {
        bcm570x_tx_rollback_to_frame(s, frame_start, completed_descs);
        return;
    }
    s->tx_busy = false;

    s->status_tx_cons = prod;
    bcm570x_tx_coalesce(s, completed_descs);
    /* Publish transmit completion before releasing a synchronous reply. */
    if (s->backend_rx_deferred) {
        s->backend_rx_deferred = false;
        replay_bh_schedule_event(s->rx_flush_bh);
    }
}

/*
 * Run one descriptor of the DMA self-test: words 0 and 1 the host address,
 * word 2 the SRAM address, the low half of word 3 the length.
 */
static void bcm570x_test_dma(Bcm570xState *s, uint32_t desc, bool to_chip)
{
    uint32_t mode = bcm570x_regfile_read(s, to_chip ? BCM570X_RDMAC_MODE :
                                                      BCM570X_WDMAC_MODE);
    uint64_t host = ((uint64_t)bcm570x_sram_read(s, desc) << 32) |
                    bcm570x_sram_read(s, desc + 4);
    uint32_t mbuf = bcm570x_sram_read(s, desc + 8);
    uint32_t len = bcm570x_sram_read(s, desc + 12) & 0xffff;
    uint8_t *chip = (uint8_t *)s->sram;
    MemTxResult res;

    if (!(mode & BCM570X_DMAC_MODE_ENABLE)) {
        return;
    }
    if (mbuf > sizeof(s->sram) || len > sizeof(s->sram) - mbuf) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: DMA test descriptor 0x%x is outside the "
                      "on-chip memory\n", desc);
        return;
    }
    if (to_chip) {
        res = bcm570x_dma_read_buf(s, host, chip + mbuf, len);
    } else {
        res = bcm570x_dma_write_buf(s, host, chip + mbuf, len);
    }
    if (res != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: DMA test transfer to 0x%" PRIx64 " failed\n",
                      host);
        return;
    }
    bcm570x_regfile_write(s, to_chip ? BCM570X_FTQ_RCVBD_COMP :
                                       BCM570X_FTQ_RCVDATA_COMP, desc);
}

/*
 * The chip's own register map carries the mailboxes at 0x5800, where a driver
 * using the indirect register window reaches them (mailbox + 0x5600).
 */
static uint32_t bcm570x_mailbox_alias(uint32_t off)
{
    if (off >= 0x5800 && off < 0x5a00) {
        return off - 0x5800 + 0x200;
    }
    return off;
}

/*
 * Register-file writes, reached identically from the BAR and from the
 * indirect register window, so a side effect fires whichever path the driver
 * uses. The 5700/5701 issue the global reset through the indirect window,
 * not the BAR.
 */
static void bcm570x_reg_write(Bcm570xState *s, uint32_t off, uint32_t val)
{
    off = bcm570x_mailbox_alias(off);
    if (off >= BCM570X_REG_FILE_SIZE) {
        qemu_log_mask(LOG_UNIMP, "bcm570x: write to 0x%x beyond the register "
                      "file (on-chip CPU scratch) is not modelled\n", off);
        return;
    }

    switch (off) {
    case BCM570X_FTQ_DMA_HIGH_READ:
    case BCM570X_FTQ_DMA_HIGH_WRITE:
        bcm570x_test_dma(s, val, off == BCM570X_FTQ_DMA_HIGH_READ);
        return;
    case BCM570X_MISC_CFG:
        if (val & BCM570X_MISCCFG_RESET_CORE_CLOCKS) {
            bcm570x_global_reset(s);
            return;
        }
        break;
    case BCM570X_MI_STS:
        val &= BCM570X_MISTS_RW;
        break;
    case BCM570X_NVRAM_CMD:
        if (bcm570x_is_5704(s)) {
            bcm570x_nvram_command(s, val);
            return;
        }
        break;
    case BCM570X_NVRAM_SWARB:
        if (bcm570x_is_5704(s)) {
            bcm570x_nvram_arb_write(s, val);
            return;
        }
        break;
    case BCM570X_MISC_LOCAL_CTL:
        /* Set Interrupt is write-only; it does nothing while masked. */
        if ((val & BCM570X_LOCALCTL_SET_INTR) && !s->irq_masked) {
            s->irq_pending = true;
            bcm570x_update_irq(s);
        }
        val &= ~BCM570X_LOCALCTL_SET_INTR;
        break;
    case BCM570X_EEPROM_ADDR:
        bcm570x_eeprom_command_write(s, val);
        return;
    case BCM570X_EEPROM_DATA:
    case BCM570X_EEPROM_DELAY:
        break;
    case BCM570X_EEPROM_PIN:
        qemu_log_mask(LOG_UNIMP,
                      "bcm570x: direct EEPROM pin access is unsupported\n");
        bcm570x_regfile_write(s, off, val);
        return;
    case BCM570X_MAC_MODE:
        /* The reset bit self-clears; the rest of the write persists. */
        val &= ~BCM570X_MODE_RESET;
        break;
    case BCM570X_RX_MODE:
        /*
         * Reset self-clears here too. A halt takes effect at once. The chip
         * finishes the frame in flight first and reads back ENABLE until it
         * has, which a model that takes one frame at a time never needs.
         */
        val &= ~BCM570X_MODE_RESET;
        bcm570x_regfile_write(s, off, val);
        if (val & BCM570X_RXMODE_ENABLE) {
            bcm570x_retry_rx_flush(s);
        }
        return;
    case BCM570X_MAC_STATUS:
        /* Write one to clear: the bits written are the ones acknowledged. */
        bcm570x_regfile_write(s, off, bcm570x_regfile_read(s, off) & ~val);
        return;
    case BCM570X_HCC_MODE:
        val &= ~BCM570X_MODE_RESET;
        bcm570x_regfile_write(s, off, val);
        if (val & BCM570X_HCC_MODE_ENABLE) {
            /*
             * The budgets run from here until the first update reloads them.
             */
            bcm570x_coal_arm(s);
            bcm570x_retry_rx_flush(s);
        } else {
            timer_del(&s->coal_timer);
            timer_del(&s->tx_coal_timer);
        }
        return;
    case BCM570X_HCC_RX_COAL_TICKS:
        bcm570x_regfile_write(s, off, val);
        bcm570x_coal_ticks_written(s, &s->coal_timer,
                                   BCM570X_HCC_RX_COAL_TICKS,
                                   &s->rx_coal_expired);
        return;
    case BCM570X_HCC_TX_COAL_TICKS:
        bcm570x_regfile_write(s, off, val);
        bcm570x_coal_ticks_written(s, &s->tx_coal_timer,
                                   BCM570X_HCC_TX_COAL_TICKS,
                                   &s->tx_coal_expired);
        return;
    case BCM570X_BUFMGR_MODE:
        if (val & BCM570X_MODE_RESET) {
            bcm570x_bufmgr_cancel_start(s);
            bcm570x_regfile_write(s, off, 0);
        }
        val &= ~BCM570X_MODE_RESET;
        if (!(val & BCM570X_BUFMGR_MODE_ENABLE)) {
            bcm570x_bufmgr_cancel_start(s);
        } else if (!(bcm570x_regfile_read(s, off) &
                     BCM570X_BUFMGR_MODE_ENABLE)) {
            if (!s->bufmgr_start_pending) {
                s->bufmgr_start_pending = true;
                timer_mod(&s->bufmgr_start_timer,
                          qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                          BCM570X_BUFMGR_START_NS);
            }
            val &= ~BCM570X_BUFMGR_MODE_ENABLE;
        }
        break;
    case BCM570X_BUFMGR_STATUS:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: write to read-only BUFMGR_STATUS at 0x%04x\n",
                      off);
        return;
    case BCM570X_MBX_IRQ0_LO:
        if (trace_event_get_state_backends(TRACE_BCM570X_RX_MAILBOX_WRITE)) {
            trace_bcm570x_rx_mailbox_write(
                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), off, val);
        }
        /*
         * Every write clears pending state; a nonzero value masks. With
         * tagged status the top byte is a tag, not a mask.
         */
        if (pci_get_long(PCI_DEVICE(s)->config + BCM570X_PCI_MISC_CTL) &
            BCM570X_MISCCTL_TAGGED_STATUS) {
            s->irq_pending = (val >> 24) != s->status_tag;
            s->irq_masked = (val & 0x00ffffffu) != 0;
        } else {
            s->irq_pending = false;
            s->irq_masked = val != 0;
        }
        if (!s->irq_masked) {
            bcm570x_retry_rx_flush(s);
        }
        bcm570x_regfile_write(s, off, val);
        bcm570x_update_irq(s);
        return;
    case BCM570X_MBX_TX_PROD_LO:
        /* Store the producer for read-back, then send up to it. */
        bcm570x_regfile_write(s, off, val);
        bcm570x_tx_kick(s, val);
        return;
    case BCM570X_RX_JUMBO_RCB_MAXLEN_FLAGS:
        /*
         * Max_Len (bits 31-16) is unused for the jumbo ring and never read
         * back for it; only Disable Ring and Extended RX Enable do anything,
         * and both are read directly out of the stored word where needed. The
         * extended 64-byte descriptor format is not modelled. Flag it once,
         * here at the point the guest asks for it, rather than on every frame
         * that finds the ring unavailable because of it.
         */
        if (val & BCM570X_RCB_FLAG_EXT_RX_ENABLE) {
            qemu_log_mask(LOG_UNIMP,
                          "bcm570x: extended jumbo receive descriptors "
                          "(0x2448 bit 0) are not modelled; the jumbo ring "
                          "is treated as unavailable\n");
        }
        break;
    case BCM570X_MBX_RX_JUMBO_PROD_LO: {
        /*
         * Posting jumbo-ring buffers; guard the index like the standard one.
         */
        if ((val & 0xffff) >= BCM570X_RX_JUMBO_RING_LEN) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: receive jumbo producer %u out of range "
                          "(ring length %u)\n", val & 0xffff,
                          BCM570X_RX_JUMBO_RING_LEN);
            return;
        }
        bcm570x_regfile_write(s, off, val);
        if (trace_event_get_state_backends(TRACE_BCM570X_RX_MAILBOX_WRITE)) {
            trace_bcm570x_rx_mailbox_write(
                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), off, val);
        }
        /*
         * A write that actually posts a buffer ends the shortage, so the
         * total is reported and the next drought starts its own count. A
         * write that moves nothing is not the end of anything: a driver whose
         * receive handler rewrites the index having found no memory to spare
         * would otherwise reset the count on every pass and never report.
         */
        if ((val & 0xffff) != s->rx_jumbo_cons && s->rx_shortage_drops != 0) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: jumbo ring posted again after %" PRIu64
                          " frames discarded for want of a buffer\n",
                          s->rx_shortage_drops);
            s->rx_shortage_drops = 0;
        }
        /* Room where there was none: take anything the peer had waiting. */
        bcm570x_retry_rx_flush(s);
        return;
    }
    case BCM570X_MBX_RX_STD_PROD_LO: {
        /* Posting standard-ring buffers; guard the index like the TX one. */
        uint16_t std_len =
            bcm570x_regfile_read(s, BCM570X_RX_STD_RCB_MAXLEN_FLAGS) >> 16;

        if (std_len == 0 || (val & 0xffff) >= BCM570X_RX_STD_RING_LEN) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: receive standard producer %u out of range "
                          "(ring length %u)\n", val & 0xffff,
                          BCM570X_RX_STD_RING_LEN);
            return;
        }
        if ((val & 0xffff) != s->rx_std_cons && s->rx_std_shortage_drops != 0) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: standard ring posted again after %" PRIu64
                          " frames discarded for want of a buffer\n",
                          s->rx_std_shortage_drops);
            s->rx_std_shortage_drops = 0;
        }
        bcm570x_regfile_write(s, off, val);
        if (trace_event_get_state_backends(TRACE_BCM570X_RX_MAILBOX_WRITE)) {
            trace_bcm570x_rx_mailbox_write(
                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), off, val);
        }
        /*
         * Bring-up completes with the driver enabling the engines, unmasking
         * interrupts, and posting receive buffers; only then does it wait for
         * the host-coalescing engine's first status-block DMA and interrupt
         * before declaring the interface running. With no traffic the runtime
         * status paths (transmit doorbell, received frame) never fire, so
         * post one status update here, on the first standard-ring doorbell
         * past the enable. One shot suffices; the runtime paths carry it
         * afterwards.
         *
         * The shot is spent only when the update actually reaches the host.
         * The driver posts its first buffers before it enables the
         * host-coalescing block, so an unconditional shot lands while that
         * block is still off, is dropped, and leaves nothing to retry: the
         * driver waits for an update that never comes and re-runs bring-up
         * about once a second. Keeping the flag clear until a real update
         * lands retries on the next doorbell, which is past the enable.
         */

        /* Room where there was none: take anything the peer had waiting. */
        bcm570x_retry_rx_flush(s);
        return;
    }
    case BCM570X_MBX_RX_CONS0_LO: {
        /* The driver's return-ring acknowledgement; same range guard. */
        uint16_t ret_len =
            bcm570x_sram_read(s, BCM570X_SRAM_RX_RETURN_RCB +
                              BCM570X_RCB_MAXLEN_FLAGS) >> 16;

        if (ret_len == 0 || (val & 0xffff) >= ret_len) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: receive consumer %u out of range "
                          "(ring length %u)\n", val & 0xffff, ret_len);
            return;
        }
        bcm570x_regfile_write(s, off, val);
        if (trace_event_get_state_backends(TRACE_BCM570X_RX_MAILBOX_WRITE)) {
            trace_bcm570x_rx_mailbox_write(
                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), off, val);
        }
        /*
         * Taking a completion frees the entry it sat in, and the back end may
         * be holding a frame this device refused while the ring was full.
         * Nothing else will offer it again: a refusal leaves the frame queued
         * until the device says it is ready, and the only other place that
         * says so is the standard-ring doorbell, which a driver that is
         * draining rather than refilling need not write. Without this the
         * interface takes one ring's worth and then goes quiet for good,
         * which looks like the link dying partway through a transfer.
         */
        bcm570x_retry_rx_flush(s);
        return;
    }
    case BCM570X_MI_COMM: {
        unsigned reg = (val & BCM570X_MICOMM_REG) >>
                       BCM570X_MICOMM_REG_SHIFT;
        uint32_t command = val;
        uint32_t opcode = command & (BCM570X_MICMD_READ |
                                     BCM570X_MICMD_WRITE);
        const char *op;

        if (!(command & BCM570X_MICOMM_BUSY)) {
            bcm570x_regfile_write(s, off, command);
            return;
        }

        if (opcode == BCM570X_MICMD_READ) {
            val = (command & BCM570X_MICOMM_READ_FIELDS) |
                  bcm570x_phy_read(&s->phy, reg);
            op = "read";
        } else if (opcode == BCM570X_MICMD_WRITE) {
            bcm570x_phy_write(&s->phy, reg,
                              command & BCM570X_MICOMM_DATA);
            val = command & ~BCM570X_MICOMM_BUSY;
            op = "write";
        } else {
            qemu_log_mask(LOG_UNIMP,
                          "bcm570x: unsupported MI_COMM opcode 0x%02x "
                          "in command 0x%08x\n", opcode >> 26, command);
            val = command & ~BCM570X_MICOMM_BUSY;
            op = "unsupported";
        }
        bcm570x_regfile_write(s, off, val);
        trace_bcm570x_mi_comm_complete(
            op, (command >> 21) & 0x1f, reg, val & BCM570X_MICOMM_DATA,
            bcm570x_phy_link_up(&s->phy), s->phy.autoneg_done);
        return;
    }
    default:
        qemu_log_mask(LOG_UNIMP,
                      "bcm570x: write 0x%08x to register 0x%04x has no "
                      "modelled effect yet\n", val, off);
        break;
    }
    bcm570x_regfile_write(s, off, val);
}

/*
 * Register-file reads, reached identically from the BAR and the indirect
 * window. Most registers read back their stored value; MI_STS is derived from
 * the PHY's live link so the driver's auto-poll path sees the carrier.
 */
static uint32_t bcm570x_reg_read(Bcm570xState *s, uint32_t off)
{
    uint32_t o = bcm570x_mailbox_alias(off);
    uint32_t val;

    if (o >= BCM570X_REG_FILE_SIZE) {
        return 0;
    }

    switch (o) {
    case BCM570X_MI_STS:
        /* Bits 1:0 are R/W: software can force the link bit up. */
        val = (bcm570x_regfile_read(s, o) & BCM570X_MISTS_RW) |
              (bcm570x_phy_link_up(&s->phy) ? BCM570X_MISTS_LINK : 0);
        break;
    case BCM570X_FW_PROGRESS:
        val = BCM570X_FW_PROGRESS_INIT;
        break;
    case BCM570X_NVRAM_SWARB:
        val = bcm570x_is_5704(s) ?
              (s->nvram_req << 12) | (s->nvram_won << 8) :
              bcm570x_regfile_read(s, o);
        break;
    default:
        val = bcm570x_regfile_read(s, o);
        break;
    }

    return val;
}

static uint32_t bcm570x_config_read(PCIDevice *dev, uint32_t addr, int len);
static void bcm570x_config_write(PCIDevice *dev, uint32_t addr, uint32_t val,
                                 int len);

/* SRAM offset the BAR0 window at 0x8000 exposes for a given BAR address. */
static uint32_t bcm570x_window_sram_off(Bcm570xState *s, hwaddr addr)
{
    uint32_t base = s->mem_win_base & ~(BCM570X_SRAM_SIZE - 1);

    return base + (uint32_t)(addr - BCM570X_REG_FILE_SIZE);
}

static uint64_t bcm570x_bar0_read(void *opaque, hwaddr addr, unsigned size)
{
    Bcm570xState *s = opaque;

    if (size < 4) {
        uint32_t val = bcm570x_reg_read(s, addr & ~3);

        return extract32(val, (addr & 3) * 8, size * 8);
    }
    if (addr < BCM570X_PCI_CFG_ALIAS) {
        return bcm570x_config_read(PCI_DEVICE(s), addr, size);
    }
    if (addr < BCM570X_REG_FILE_SIZE) {
        return bcm570x_reg_read(s, addr);
    }
    return bcm570x_sram_read(s, bcm570x_window_sram_off(s, addr));
}

static void bcm570x_bar0_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    Bcm570xState *s = opaque;

    if (addr < BCM570X_PCI_CFG_ALIAS) {
        bcm570x_config_write(PCI_DEVICE(s), addr, val, size);
        return;
    }
    if (addr < BCM570X_REG_FILE_SIZE) {
        bcm570x_reg_write(s, addr, val);
        return;
    }
    bcm570x_sram_write(s, bcm570x_window_sram_off(s, addr), val);
}

static bool bcm570x_bar0_accepts(void *opaque, hwaddr addr, unsigned size,
                                 bool is_write, MemTxAttrs attrs)
{
    Bcm570xState *s = opaque;

    if (size == 4) {
        return !(addr & 3);
    }

    if (size == 8 &&
        (pci_get_long(PCI_DEVICE(s)->config + BCM570X_PCI_MISC_CTL) &
         BCM570X_MISCCTL_ENDIAN_WORDSWAP)) {
        qemu_log_mask(LOG_UNIMP,
                      "bcm570x: 64-bit target %s at 0x%" HWADDR_PRIx
                      " with ENDIAN_WORDSWAP set is unknown, rejected\n",
                      is_write ? "write" : "read", addr);
    }

    /* The station address pair also reads as bytes and halfwords. */
    return size <= 2 && !is_write && addr >= BCM570X_MAC_ADDR_0_HIGH &&
           addr + size <= BCM570X_MAC_ADDR_0_LOW + 4;
}

/*
 * The register file and the SRAM are 32-bit-accessed. impl.min/max pin the
 * width so the memory core never chops a wide access into repeated calls
 * (which would run a register's side effects twice). The only narrow access
 * the chip accepts is a byte or halfword read from the first station-address
 * pair.
 *
 * The declared endianness is DEVICE_LITTLE_ENDIAN: the part is little-endian
 * native (the ISP1040 precedent for these controllers), so the register file
 * presents its native order and any host bridge composes the endianness for
 * the guest. A guest dword read of a register returns the value written,
 * pinned by the device's golden byte-layout qtest on a generic host. The DMA
 * byte order is handled separately in bcm570x_tx_kick and
 * bcm570x_post_status_block.
 */
static const MemoryRegionOps bcm570x_bar0_ops = {
    .read = bcm570x_bar0_read,
    .write = bcm570x_bar0_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .accepts = bcm570x_bar0_accepts,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

/*
 * The two indirect config-space windows. A 32-bit write to the base register
 * (0x78 / 0x7C) records the offset; a 32-bit access to the data register
 * (0x80 / 0x84) then reaches that offset in the register file or in SRAM.
 * Every other config access takes the default path.
 */
static void bcm570x_config_write(PCIDevice *dev, uint32_t addr, uint32_t val,
                                 int len)
{
    Bcm570xState *s = BCM570X(dev);

    if (len == 4) {
        switch (addr) {
        case BCM570X_PCI_REG_BASEADDR:
            s->reg_win_base = val;
            return;
        case BCM570X_PCI_MEMWIN_BASEADDR:
            s->mem_win_base = val;
            return;
        case BCM570X_PCI_REG_DATA:
            bcm570x_reg_write(s, s->reg_win_base, val);
            return;
        case BCM570X_PCI_MEMWIN_DATA:
            bcm570x_sram_write(s, s->mem_win_base, val);
            return;
        }
    }
    pci_default_write_config(dev, addr, val, len);

    /*
     * MISC_CTL's low bits gate the interrupt: MASK_PCI_INTR is the global
     * mask and CLEAR_INTA is a write-1-to-acknowledge that self-clears. A
     * write that lands anywhere in that register acknowledges if asked and
     * re-derives the line. This is how bge_blockinit's "set CLEAR_INTA,
     * clear MASK_PCI_INTR" enables the interrupt.
     */
    if (addr < BCM570X_PCI_MISC_CTL + 4 && addr + len > BCM570X_PCI_MISC_CTL) {
        uint32_t misc = pci_get_long(dev->config + BCM570X_PCI_MISC_CTL);

        if (misc & BCM570X_MISCCTL_CLEAR_INTA) {
            s->irq_pending = false;
            misc &= ~BCM570X_MISCCTL_CLEAR_INTA;
            pci_set_long(dev->config + BCM570X_PCI_MISC_CTL, misc);
        }
        bcm570x_update_irq(s);
    }
}

static uint32_t bcm570x_config_read(PCIDevice *dev, uint32_t addr, int len)
{
    Bcm570xState *s = BCM570X(dev);

    if (len == 4) {
        switch (addr) {
        case BCM570X_PCI_REG_BASEADDR:
            return s->reg_win_base;
        case BCM570X_PCI_MEMWIN_BASEADDR:
            return s->mem_win_base;
        case BCM570X_PCI_REG_DATA:
            return bcm570x_reg_read(s, s->reg_win_base);
        case BCM570X_PCI_MEMWIN_DATA:
            return bcm570x_sram_read(s, s->mem_win_base);
        }
    }
    return pci_default_read_config(dev, addr, len);
}

/*
 * Whether the jumbo ring can take a frame at all, independent of whether one
 * is posted: it needs a host base and must not be disabled (PG105 Table 341,
 * page 438). Extended RX Enable asks for the 64-byte descriptor format this
 * model does not parse, so a ring asking for it is treated the same as a
 * disabled one. Oversize frames are dropped rather than misread as the
 * plain 32-byte format. Max_Len (bits 31-16) plays no part in this: the
 * manual says hardware ignores it for the jumbo ring.
 */
static bool bcm570x_jumbo_ring_enabled(Bcm570xState *s)
{
    uint32_t flags =
        bcm570x_regfile_read(s, BCM570X_RX_JUMBO_RCB_MAXLEN_FLAGS);
    uint64_t jumbo_base = bcm570x_compose_hostaddr(
                     bcm570x_regfile_read(s, BCM570X_RX_JUMBO_RCB_HADDR_HI),
                     bcm570x_regfile_read(s, BCM570X_RX_JUMBO_RCB_HADDR_LO));

    return jumbo_base != 0 &&
           !(flags & BCM570X_RCB_FLAG_DISABLE_RING) &&
           !(flags & BCM570X_RCB_FLAG_EXT_RX_ENABLE);
}

/*
 * Whether the engine can take a frame: the receive rings must be set up and
 * the host-coalescing block enabled, and the host must have posted a
 * standard-ring buffer the chip has not yet used, its producer mailbox
 * ahead of the chip's consumer. Shared by can_receive and receive so the two
 * never disagree.
 */
static bool bcm570x_rx_ready(Bcm570xState *s)
{
    uint16_t std_len =
        bcm570x_regfile_read(s, BCM570X_RX_STD_RCB_MAXLEN_FLAGS) >> 16;
    uint16_t ret_len =
        bcm570x_sram_read(s, BCM570X_SRAM_RX_RETURN_RCB +
                          BCM570X_RCB_MAXLEN_FLAGS) >> 16;
    uint16_t std_prod =
        bcm570x_regfile_read(s, BCM570X_MBX_RX_STD_PROD_LO) & 0xffff;

    /*
     * A completion the driver has not read yet must not be overwritten. The
     * driver publishes how far it has consumed the return ring; when the next
     * completion would land on that entry the ring is full, and a frame is
     * refused rather than written over one still owed to the driver, which
     * it would otherwise follow to a buffer already recycled, faulting
     * somewhere that looks nothing like this device and only once the ring
     * has wrapped.
     */
    uint16_t ret_cons =
        bcm570x_regfile_read(s, BCM570X_MBX_RX_CONS0_LO) & 0xffff;

    /*
     * Either ring having a buffer posted is enough to take a frame; which one
     * it goes to depends on how big it turns out to be, which is not known
     * until it arrives.
     */
    uint16_t jumbo_prod =
        bcm570x_regfile_read(s, BCM570X_MBX_RX_JUMBO_PROD_LO) & 0xffff;
    bool posted = (std_len != 0 && std_prod != s->rx_std_cons) ||
                  (bcm570x_jumbo_ring_enabled(s) &&
                   jumbo_prod != s->rx_jumbo_cons);

    if (sgi_net_rx_latency_full(&s->rx_latency)) {
        return false;   /* no room on the arrival line */
    }

    /*
     * Against the staged producer, not the published one: a return descriptor
     * whose completion is still held has already been written.
     */
    return ret_len != 0 && posted &&
           (bcm570x_regfile_read(s, BCM570X_HCC_MODE) &
            BCM570X_HCC_MODE_ENABLE) &&
           (uint16_t)((s->rx_prod_staged + 1) % ret_len) != ret_cons;
}

static bool bcm570x_can_receive(NetClientState *nc)
{
    Bcm570xState *s = qemu_get_nic_opaque(nc);

    if (s->tx_busy) {
        s->backend_rx_deferred = true;
        return false;
    }
    /*
     * Let an offered frame reach bcm570x_receive(), which returns zero and
     * records the deferred flush when the hardware is not ready. can_receive
     * is also called speculatively, so recording work here would let an empty
     * poll consume a later interrupt acknowledgement.
     */
    return true;
}

/*
 * The address filter: accept broadcast and multicast, and unicast addressed
 * to our station. The station address is the one handed through the SRAM
 * mailbox (the device's network configuration); a guest that reprograms the
 * MAC filter registers to a different address is not modelled here.
 */
/*
 * The address the part filters on is the one in MAC address filter slot 0,
 * which the driver programs, not the address the command line gave the
 * device. The two are the same only until a driver installs its own, and IRIX
 * tg installs the system Ethernet address over whatever the card came up
 * with. Filtering on the command-line address instead dropped every reply the
 * peer sent back to the address the guest had actually announced, silently,
 * since a rejected frame is indistinguishable from one that never arrived.
 */
static bool bcm570x_frame_accepted(Bcm570xState *s, const uint8_t *buf,
                                   size_t size)
{
    static const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    if (size < 6) {
        return false;
    }
    if (bcm570x_regfile_read(s, BCM570X_RX_MODE) & BCM570X_RXMODE_PROMISC) {
        return true;
    }
    /* Broadcast is always taken, though the guide puts it behind the hash. */
    if (!memcmp(buf, broadcast, sizeof(broadcast))) {
        return true;
    }
    if (buf[0] & 0x01) {
        unsigned int bit = net_crc32_le(buf, 6) & 0x7f;

        return bcm570x_regfile_read(s, BCM570X_MAC_HASH_0 + 4 * (bit >> 5)) &
               (1u << (bit & 0x1f));
    }

    for (unsigned int slot = 0; slot < 4; slot++) {
        uint32_t hi = bcm570x_regfile_read(s, BCM570X_MAC_ADDR_0_HIGH +
                                           slot * BCM570X_MAC_ADDR_STRIDE);
        uint32_t lo = bcm570x_regfile_read(s, BCM570X_MAC_ADDR_0_LOW +
                                           slot * BCM570X_MAC_ADDR_STRIDE);
        uint8_t addr[6] = { hi >> 8, hi, lo >> 24, lo >> 16, lo >> 8, lo };

        if (!memcmp(buf, addr, sizeof(addr))) {
            return true;
        }
    }
    return false;
}

/*
 * The one's-complement sum of a span, folded. A field that checks out sums
 * with its own checksum to 0xffff, which is the value the part reports.
 */
static uint16_t bcm570x_ones_sum(const uint8_t *buf, unsigned int len,
                                 uint32_t seed)
{
    uint32_t sum = net_checksum_add_cont(len, (uint8_t *)buf, 0) + seed;

    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return (uint16_t)sum;
}

/*
 * Check an arriving frame's checksums and report what they came to, so the
 * driver can pass the frame up without reading the payload a second time. The
 * part reports the sums it computed rather than a verdict; a field that
 * checks out sums to 0xffff. Anything not plainly IPv4 TCP or UDP is left
 * unclaimed. Reporting a sum for something never summed would have the
 * stack skip its own pass on the strength of it.
 */
static uint32_t bcm570x_rx_offload_checksum(const uint8_t *frame,
                                            unsigned int len,
                                            uint32_t mode,
                                            uint16_t *flags)
{
    unsigned int ihl, total, l4len, checksum_len;
    uint16_t ip_sum, l4_sum;
    uint32_t pseudo;
    uint16_t frag;
    bool transport_checksum_present = true;
    uint8_t proto;

    if (mode & BCM570X_MODE_NO_FRAME_CRACK) {
        qemu_log_mask(LOG_UNIMP, "bcm570x: raw receive checksum mode\n");
        return 0;
    }
    if (len < 34 || lduw_be_p(frame + 12) != 0x0800 ||
        (frame[14] >> 4) != 4) {
        return 0;
    }
    ihl = (frame[14] & 0x0f) * 4;
    total = lduw_be_p(frame + 16);
    if (ihl < 20 || total < ihl || 14 + total > len) {
        return 0;
    }

    ip_sum = bcm570x_ones_sum(frame + 14, ihl, 0);
    if (ip_sum == 0 || ip_sum == 0xffff) {
        *flags |= BCM570X_RXBDFLAG_IP_CKSUM_OK;
    }

    proto = frame[23];
    if (proto != 6 && proto != 17) {
        return (uint32_t)ip_sum << 16;
    }
    if (proto == 6) {
        *flags |= BCM570X_RXBDFLAG_TCP;
    }
    frag = lduw_be_p(frame + 20);
    if (frag & 0x3fff) {
        return (uint32_t)ip_sum << 16;
    }

    l4len = total - ihl;
    if ((proto == 6 && l4len < 20) || (proto == 17 && l4len < 8)) {
        return (uint32_t)ip_sum << 16;
    }
    if (proto == 6) {
        unsigned int tcp_hlen = (frame[14 + ihl + 12] >> 4) * 4;

        if (tcp_hlen < 20 || tcp_hlen > l4len) {
            return (uint32_t)ip_sum << 16;
        }
    } else {
        unsigned int udp_len = lduw_be_p(frame + 14 + ihl + 4);

        if (udp_len != l4len) {
            return (uint32_t)ip_sum << 16;
        }
        transport_checksum_present =
            lduw_be_p(frame + 14 + ihl + 6) != 0;
    }

    checksum_len = l4len;
    pseudo = 0;
    if (!(mode & BCM570X_MODE_RX_NO_PSEUDO)) {
        pseudo += lduw_be_p(frame + 26);
        pseudo += lduw_be_p(frame + 28);
        pseudo += lduw_be_p(frame + 30);
        pseudo += lduw_be_p(frame + 32);
        pseudo += proto;
        pseudo += checksum_len;
    }
    l4_sum = bcm570x_ones_sum(frame + 14 + ihl, checksum_len, pseudo);
    if (l4_sum == 0xffff && transport_checksum_present &&
        !(mode & BCM570X_MODE_RX_NO_PSEUDO)) {
        *flags |= BCM570X_RXBDFLAG_TCP_UDP_CKSUM_OK;
    }

    return ((uint32_t)ip_sum << 16) | l4_sum;
}

/*
 * A frame from the backend. Not ready, or no buffer posted, returns 0.
 * This is the
 * only answer that leaves the frame at the peer's queue head for later. A
 * frame the address filter drops returns the consumed count, never 0, so the
 * peer is not wedged waiting on a frame that will never be taken. Otherwise
 * the frame is DMA'd into the next posted standard-ring buffer, a completed
 * descriptor is written into the return ring, the receive producer advances,
 * and the status block reports it. Descriptor byte order and payload handling
 * use the same DMA helpers as the transmit path.
 */
static ssize_t bcm570x_receive(NetClientState *nc, const uint8_t *buf,
                               size_t size)
{
    Bcm570xState *s = qemu_get_nic_opaque(nc);
    size_t orig_size = size;
    uint16_t ret_len =
        bcm570x_sram_read(s, BCM570X_SRAM_RX_RETURN_RCB +
                          BCM570X_RCB_MAXLEN_FLAGS) >> 16;
    uint64_t std_base, ret_base, buf_addr;
    uint8_t std_bd[BCM570X_RXBD_SIZE];
    uint8_t ret_bd[BCM570X_RXBD_SIZE];
    uint8_t padded[BCM570X_ETH_MIN_FRAME];
    unsigned int idx;
    uint32_t framelen;
    uint16_t rx_flags = BCM570X_RXBDFLAG_END;
    uint32_t csum;
    uint16_t std_size, std_prod, jumbo_prod;
    uint64_t jumbo_base;
    bool on_jumbo = false;
    bool jumbo_enabled;
    Bcm570xRxDone done;

    if (s->has_vnet_hdr) {
        if (size <= sizeof(struct virtio_net_hdr)) {
            return orig_size;
        }
        buf += sizeof(struct virtio_net_hdr);
        size -= sizeof(struct virtio_net_hdr);
    }

    /*
     * A halted receive MAC state machine is not listening, so the frame is
     * gone rather than held: the chip has nowhere to keep one for a receiver
     * that is off, and a back end that queues it instead hands the driver
     * traffic from before the interface existed.
     */
    if (!(bcm570x_regfile_read(s, BCM570X_RX_MODE) & BCM570X_RXMODE_ENABLE)) {
        return orig_size;
    }
    if (!bcm570x_rx_ready(s)) {
        bcm570x_defer_rx_flush(s);
        return 0;
    }
    if (!bcm570x_frame_accepted(s, buf, size)) {
        return orig_size;
    }
    if (size > BCM570X_MAX_FRAME) {
        /*
         * Drop it rather than deliver part of it. Handing the guest a frame
         * cut short leaves it holding something that looks whole and is not,
         * and nothing anywhere says so. The failure then surfaces wherever
         * the truncated payload is finally parsed, which is nowhere near
         * here.
         */
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: received frame of %zu bytes exceeds the %u the "
                      "model carries, dropped\n",
                      size, (unsigned int)BCM570X_MAX_FRAME);
        return orig_size;
    }

    /*
     * Pad a short frame to the 60-byte Ethernet minimum. A frame on the wire
     * is padded by its sender, but a host backend can hand us a runt, and the
     * driver rejects a descriptor whose length falls below the minimum.
     */
    framelen = size;
    if (framelen < BCM570X_ETH_MIN_FRAME) {
        memcpy(padded, buf, framelen);
        memset(padded + framelen, 0, BCM570X_ETH_MIN_FRAME - framelen);
        buf = padded;
        framelen = BCM570X_ETH_MIN_FRAME;
    }

    /*
     * Pick the ring by what the frame will fit in. The standard ring's
     * Max_Len is the driver's statement of how much room its buffers hold; a
     * frame larger than that goes to the jumbo ring instead, whenever the
     * jumbo ring is enabled. Its own Max_Len plays no part (see the jumbo
     * ring comment above). A frame too big for the standard ring while the
     * jumbo ring is disabled or unconfigured is dropped rather than written
     * past the end of somebody's buffer.
     */
    std_size = bcm570x_regfile_read(s, BCM570X_RX_STD_RCB_MAXLEN_FLAGS) >> 16;
    std_prod =
        bcm570x_regfile_read(s, BCM570X_MBX_RX_STD_PROD_LO) & 0xffff;
    jumbo_prod =
        bcm570x_regfile_read(s, BCM570X_MBX_RX_JUMBO_PROD_LO) & 0xffff;
    jumbo_enabled = bcm570x_jumbo_ring_enabled(s);
    jumbo_base = bcm570x_compose_hostaddr(
                     bcm570x_regfile_read(s, BCM570X_RX_JUMBO_RCB_HADDR_HI),
                     bcm570x_regfile_read(s, BCM570X_RX_JUMBO_RCB_HADDR_LO));

    if (framelen <= std_size) {
        if (std_prod == s->rx_std_cons) {
            /*
             * The mirror of the jumbo shortage above, and the same
             * disposition. This frame fits a standard buffer and none is
             * posted; it cannot take a jumbo one, because the ring a frame
             * uses is chosen by its length against the standard ring's
             * Max_Len (PG105 page 92) and nothing there sends a short frame
             * the other way. Discard rather than refuse: refusing stops the
             * back end reading and strands the frames behind it that the
             * jumbo ring can carry.
             *
             * The manual does not settle this either. Discarding at once was
             * measured against the alternative on this ring (see bcm570x.rst).
             *
             * Only discard while a jumbo buffer is posted, the state
             * bcm570x_rx_ready accepted. Without one the caller is owed the
             * refusal. rx_ready already implies it through a disjunct that is
             * false by the time control reaches here; saying it locally keeps
             * it true if another way to be ready is ever added.
             */
            if (!jumbo_enabled || jumbo_prod == s->rx_jumbo_cons) {
                bcm570x_defer_rx_flush(s);
                return 0;
            }
            if (s->rx_std_shortage_drops == 0) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "bcm570x: frame of %u bytes has no posted "
                              "standard descriptor; discarding until one is "
                              "posted\n", framelen);
            }
            s->rx_std_shortage_drops++;
            bcm570x_stats_bump_no_more_rxbds(s);
            trace_bcm570x_rx_shortage_drop("standard", framelen);
            return orig_size;
        }
        std_base = bcm570x_compose_hostaddr(
                       bcm570x_regfile_read(s, BCM570X_RX_STD_RCB_HADDR_HI),
                       bcm570x_regfile_read(s, BCM570X_RX_STD_RCB_HADDR_LO));
        idx = s->rx_std_cons;
    } else if (jumbo_enabled) {
        if (jumbo_prod == s->rx_jumbo_cons) {
            /*
             * The jumbo ring is enabled and addressed but holds no posted
             * descriptor, and this frame cannot use the standard ring's: a
             * frame "greater than the Max_Len field of Receive Standard
             * Producer Ring will consume a BD from Receive Jumbo Producer
             * Ring" (PG105 page 92), so a longer frame has nowhere else to
             * go. Discard it rather than refuse it; refusing stops the back
             * end reading and strands every frame behind this one, standard
             * frames included, which is the receive stall issue 553 was filed
             * for.
             *
             * The manual does not say this. It never addresses a host producer
             * ring with no descriptor at all, and the pages that come closest
             * are about the chip's own on-chip buffer pool. bcm570x.rst
             * records the evidence, what it does not cover, and the
             * measurement that rejected the obvious alternative.
             *
             * Only discard while a standard buffer is posted, which is the
             * state bcm570x_rx_ready accepted. Without one the caller is owed
             * the refusal, and a frame discarded here would be lost with
             * nothing anywhere saying so. bcm570x_rx_ready already implies
             * it, through a disjunct that is false by the time control
             * reaches here; saying it locally is what keeps it true if
             * another way to be ready is ever added.
             */
            if (std_size == 0 || std_prod == s->rx_std_cons) {
                bcm570x_defer_rx_flush(s);
                return 0;
            }
            /*
             * Reported once at each end of the shortage, never once per
             * frame. A ring the guest has let run dry under load discards for
             * as long as the drought lasts, and a line each turns one
             * shortage into tens of thousands of synchronous writes inside
             * the receive path, which costs the guest the scheduling it
             * needed to post the buffer that would have ended it.
             */
            if (s->rx_shortage_drops == 0) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "bcm570x: frame of %u bytes exceeds the %u-byte "
                              "standard buffer and the jumbo ring has no "
                              "posted descriptor; discarding until it is "
                              "posted\n", framelen, std_size);
            }
            s->rx_shortage_drops++;
            bcm570x_stats_bump_no_more_rxbds(s);
            trace_bcm570x_rx_shortage_drop("jumbo", framelen);
            return orig_size;
        }
        std_base = jumbo_base;
        idx = s->rx_jumbo_cons;
        rx_flags |= BCM570X_RXBDFLAG_JUMBO_RING;
        on_jumbo = true;
    } else {
        /*
         * Still a line per frame, deliberately. The count above belongs to
         * the empty-ring drought and its end is a producer write; this
         * condition ends on something else entirely, and sharing one counter
         * makes the start line name the wrong cause and the end line report a
         * total for a drought that was not the one it describes. Rate
         * limiting this needs its own count and its own end, which is a
         * change with its own tests.
         */
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: received frame of %u bytes exceeds the "
                      "%u-byte standard buffer and the jumbo ring is "
                      "disabled or unconfigured, dropped\n",
                      framelen, std_size);
        return orig_size;
    }

    ret_base = bcm570x_compose_hostaddr(
                   bcm570x_sram_read(s, BCM570X_SRAM_RX_RETURN_RCB +
                                     BCM570X_RCB_HOSTADDR_HI),
                   bcm570x_sram_read(s, BCM570X_SRAM_RX_RETURN_RCB +
                                     BCM570X_RCB_HOSTADDR_LO));

    /* The posted buffer's host address, from the chosen ring's descriptor. */
    memset(std_bd, 0, sizeof(std_bd));
    if (bcm570x_dma_read_buf(s,
                            std_base + (uint64_t)idx * BCM570X_RXBD_SIZE,
                            std_bd, sizeof(std_bd)) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: receive descriptor %u read failed; "
                      "frame queued without consuming it\n", idx);
        bcm570x_defer_rx_flush(s);
        return 0;
    }
    buf_addr = ((uint64_t)bcm570x_dma_ld32(std_bd + BCM570X_RXBD_ADDR_HI)
                << 32) |
               bcm570x_dma_ld32(std_bd + BCM570X_RXBD_ADDR_LO);

    if (on_jumbo) {
        /*
         * The jumbo ring carries no ring-wide buffer size (its RCB's Max_Len
         * is unused); the driver states each buffer's size in the descriptor
         * it posts. A frame too big for that one descriptor is dropped,
         * mirroring the standard path's oversize drop above: a log and a
         * consumed-but-undelivered frame, with the descriptor left for a
         * frame that does fit it.
         */
        uint16_t buf_len =
            bcm570x_dma_ld32(std_bd + BCM570X_RXBD_IDX_LEN) & 0xffff;

        if (framelen > buf_len) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "bcm570x: received frame of %u bytes exceeds the "
                          "%u-byte jumbo buffer posted at descriptor %u, "
                          "dropped\n", framelen, buf_len, idx);
            return orig_size;
        }
    }

    if (bcm570x_frame_dma_write(s, buf_addr, buf,
                                framelen) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: receive payload write at 0x%" PRIx64
                      " failed; frame queued without consuming descriptor "
                      "%u\n", buf_addr, idx);
        bcm570x_defer_rx_flush(s);
        return 0;
    }
    csum = bcm570x_rx_offload_checksum(
        buf, framelen, bcm570x_regfile_read(s, BCM570X_MODE_CTL), &rx_flags);

    /*
     * The completed descriptor uses the selected DMA route's scalar layout.
     */
    memset(ret_bd, 0, sizeof(ret_bd));
    bcm570x_dma_st32(ret_bd + BCM570X_RXBD_ADDR_HI, buf_addr >> 32);
    bcm570x_dma_st32(ret_bd + BCM570X_RXBD_ADDR_LO, buf_addr & 0xffffffff);
    bcm570x_dma_st32(ret_bd + BCM570X_RXBD_IDX_LEN,
             ((uint32_t)idx << 16) | ((framelen + BCM570X_ETH_FCS_LEN) & 0xffff));
    bcm570x_dma_st32(ret_bd + BCM570X_RXBD_TYPE_FLAGS, rx_flags);
    bcm570x_dma_st32(ret_bd + BCM570X_RXBD_CSUM, csum);
    bcm570x_dma_st32(ret_bd + BCM570X_RXBD_OPAQUE,
                     bcm570x_dma_ld32(std_bd + BCM570X_RXBD_OPAQUE));

    if (bcm570x_dma_write_buf(s,
                             ret_base + (uint64_t)s->rx_prod_staged *
                             BCM570X_RXBD_SIZE, ret_bd,
                             sizeof(ret_bd)) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "bcm570x: receive completion %u write failed; "
                      "frame queued and descriptor not consumed\n",
                      s->rx_prod_staged);
        bcm570x_defer_rx_flush(s);
        return 0;
    }
    if (trace_event_get_state_backends(TRACE_BCM570X_RX_COMPLETION)) {
        trace_bcm570x_rx_completion(
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
            on_jumbo ? "jumbo" : "standard", idx, s->rx_prod_staged,
            buf_addr, framelen, rx_flags);
    }

    if (on_jumbo) {
        s->rx_jumbo_cons =
            (s->rx_jumbo_cons + 1) % BCM570X_RX_JUMBO_RING_LEN;
    } else {
        s->rx_std_cons = (s->rx_std_cons + 1) % BCM570X_RX_STD_RING_LEN;
    }
    s->rx_prod_staged = (s->rx_prod_staged + 1) % ret_len;

    /*
     * The frame and its return descriptor are in guest memory; the producer
     * the status block reports, and the interrupt that follows it, wait for
     * the frame's arrival deadline.
     */
    done.status_rx_prod = s->rx_prod_staged;
    sgi_net_rx_latency_hold(&s->rx_latency, &done);
    return orig_size;
}

/*
 * Tie the PHY's carrier to the netdev: a backend that goes down drops link.
 */
static void bcm570x_set_link_status(NetClientState *nc)
{
    Bcm570xState *s = qemu_get_nic_opaque(nc);

    bcm570x_phy_set_link_down(&s->phy, nc->link_down);
}

static NetClientInfo net_bcm570x_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = bcm570x_can_receive,
    .receive = bcm570x_receive,
    .link_status_changed = bcm570x_set_link_status,
};

static void bcm570x_cleanup_net(Bcm570xState *s)
{
    bcm570x_bufmgr_cancel_start(s);
    sgi_net_rx_latency_cleanup(&s->rx_latency);
    if (s->rx_flush_bh) {
        qemu_bh_delete(s->rx_flush_bh);
        s->rx_flush_bh = NULL;
    }
    if (s->nic) {
        net_tx_pkt_reset(s->tx_pkt, bcm570x_tx_pkt_release, NULL);
        net_tx_pkt_uninit(s->tx_pkt);
        s->tx_pkt = NULL;
        qemu_del_nic(s->nic);
        s->nic = NULL;
    }
}

static void bcm570x_realize(PCIDevice *dev, Error **errp)
{
    Bcm570xState *s = BCM570X(dev);
    DeviceState *ds = DEVICE(dev);
    uint8_t *pci_conf = dev->config;

    if (s->model && strcmp(s->model, "bcm5701") != 0 &&
        strcmp(s->model, "bcm5704") != 0) {
        error_setg(errp, "bcm570x: unknown model '%s' "
                   "(expected bcm5701 or bcm5704)", s->model);
        return;
    }
    s->phy.id2 = s->model && strcmp(s->model, "bcm5704") == 0 ?
                 BCM570X_PHY_IDR2_BCM5704 : BCM570X_PHY_IDR2_BCM5701;
    /* The link needs the device in the tree, so it is made here, not at init. */
    qdev_connect_gpio_out_named(DEVICE(&s->phy), "link-changed", 0,
                                qdev_get_gpio_in_named(DEVICE(s),
                                                       "link-changed", 0));
    if (!qdev_realize(DEVICE(&s->phy), NULL, errp)) {
        return;
    }

    /*
     * The model selects the identity. bcm5704 defaults to the copper
     * dual-port four-tuple; a caller leaving the id properties at their
     * bcm5701 defaults gets it, one wanting the SerDes variant overrides
     * device-id and subsystem-id. This runs before the ids reach config space
     * and before the chip id is derived from device-id below.
     */
    if (s->model && strcmp(s->model, "bcm5704") == 0) {
        if (s->device_id == BCM570X_DEVICE_ID) {
            s->device_id = BCM570X_DEVICE_ID_BCM5704;
        }
        if (s->subsystem_id == BCM570X_SUBSYS_ID) {
            s->subsystem_id = BCM570X_SUBSYS_ID_BCM5704;
        }
    }

    /* The default EEPROM image carries the address, so settle it first. */
    qemu_macaddr_default_if_unset(&s->conf.macaddr);
    if (bcm570x_is_5704(s) && !s->nvram) {
        /* Function 0 holds the part: the magic and its own address. */
        s->nvram = s->nvram_store;
        stl_be_p(s->nvram, BCM570X_EEPROM_MAGIC);
        bcm570x_nvram_put_mac(s, PCI_FUNC(dev->devfn) ? BCM570X_NVRAM_MAC_B :
                              BCM570X_NVRAM_MAC_A, s->conf.macaddr.a);
    }
    if (!bcm570x_eeprom_realize(s, errp)) {
        return;
    }

    /*
     * The PCI four-tuple IRIX tg requires. The Broadcom primary vendor/device
     * sit at 0x00/0x02 and the SGI subsystem identity in the standard PCI
     * subsystem fields: subsystem vendor at 0x2C, subsystem id at 0x2E.
     * (bge's BGE_PCI_SUBSYS/BGE_PCI_SUBVID header macro names label these
     * offsets backwards, but if_bge.c reads them the standard way. The low
     * half of the 0x2C dword is the subsystem vendor, so standard placement
     * is what the silicon and IRIX both use.)
     */
    pci_config_set_vendor_id(pci_conf, s->vendor_id);
    pci_config_set_device_id(pci_conf, s->device_id);
    pci_set_word(pci_conf + PCI_SUBSYSTEM_VENDOR_ID, s->subsystem_vendor_id);
    pci_set_word(pci_conf + PCI_SUBSYSTEM_ID, s->subsystem_id);
    /* INTA; the BCM5704's second function has INTB, as lspci shows. */
    pci_conf[PCI_INTERRUPT_PIN] =
        s->model && strcmp(s->model, "bcm5704") == 0 &&
        PCI_FUNC(dev->devfn) == 1 ? 0x02 : 0x01;

    /*
     * MISC_CTL[31:16] is the chip id, which the driver reads its whole
     * identity from. Keep it read-only across reset; leave the low 16 control
     * bits writable so the driver's byte-order and interrupt-mask writes
     * stick.
     */
    pci_set_long(pci_conf + BCM570X_PCI_MISC_CTL,
                 (uint32_t)bcm570x_chip_id(s) << 16);
    /* The whole dword: bytes past the header default to writable. */
    pci_set_long(dev->wmask + BCM570X_PCI_MISC_CTL, 0x0000ffff);

    /*
     * PCISTATE presents conventional-PCI bus mode and, in INTR_NOT_ACTIVE,
     * the inverse of the interrupt line the driver reads for its spurious
     * check. The chip drives it, so it stays read-only to the guest (no
     * wmask); the reset value has the line inactive.
     */
    pci_set_long(pci_conf + BCM570X_PCI_PCISTATE,
                 BCM570X_PCISTATE_BUSMODE_PCI |
                 BCM570X_PCISTATE_32BIT_BUS |
                 BCM570X_PCISTATE_INTR_NOT_ACTIVE);

    if (bcm570x_is_5704(s)) {
        /* Dual-MAC control: a hardwired MAC id, channel mask reads 0. */
        pci_set_long(pci_conf + BCM570X_PCI_DUAL_MAC_CTRL,
                     PCI_FUNC(dev->devfn) ? BCM570X_DUAL_MAC_ID : 0);
        pci_set_long(dev->wmask + BCM570X_PCI_DUAL_MAC_CTRL, 0);
    }

    memory_region_init_io(&s->bar0, OBJECT(s), &bcm570x_bar0_ops, s,
                          "bcm570x-bar0", BCM570X_BAR0_SIZE);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->bar0);

    if (s->pm_cap) {
        /* Linux's tg3 refuses to probe a function without this capability. */
        if (pci_pm_init(dev, 0, errp) < 0) {
            return;
        }
    }

    if (s->pcix || bcm570x_is_5704(s)) {
        /* tg3 wants the capability on any bus; only pci-x leaves PCI mode. */
        int cap = pci_add_capability(dev, PCI_CAP_ID_PCIX, 0, 8,
                                     errp);

        if (cap < 0) {
            return;
        }
        pci_set_word(pci_conf + cap + PCI_X_CMD, 0);
        pci_set_word(dev->wmask + cap + PCI_X_CMD, 0x007f);
        pci_set_long(pci_conf + cap + PCI_X_STATUS,
                     PCI_X_STATUS_64BIT | PCI_X_STATUS_133MHZ);
        if (s->pcix) {
            pci_set_long(pci_conf + BCM570X_PCI_PCISTATE,
                         pci_get_long(pci_conf + BCM570X_PCI_PCISTATE) &
                         ~BCM570X_PCISTATE_BUSMODE_PCI);
        }
    }

    s->nic = qemu_new_nic(&net_bcm570x_info, &s->conf,
                          object_get_typename(OBJECT(dev)), ds->id,
                          &ds->mem_reentrancy_guard, s);
    s->nic->ncs[0].do_not_pad = true;
    s->has_vnet_hdr = qemu_has_vnet_hdr(qemu_get_queue(s->nic)->peer);
    if (s->has_vnet_hdr) {
        qemu_set_vnet_hdr_len(qemu_get_queue(s->nic)->peer,
                              sizeof(struct virtio_net_hdr));
    }
    net_tx_pkt_init(&s->tx_pkt, 1);
    s->rx_flush_bh = qemu_bh_new_guarded(bcm570x_rx_flush, s,
                                          &ds->mem_reentrancy_guard);
    if (!sgi_net_rx_latency_init(&s->rx_latency, s->rx_arrival_latency_us,
                                 sizeof(Bcm570xRxDone), bcm570x_rx_publish,
                                 bcm570x_rx_latency_drain, s, errp)) {
        return;
    }
    qemu_format_nic_info_str(qemu_get_queue(s->nic), s->conf.macaddr.a);
    bcm570x_phy_set_link_down(&s->phy, qemu_get_queue(s->nic)->link_down);

    /*
     * The dual-port BCM5704 is one multifunction PCI device presenting two MAC
     * functions, not two devices and not a bridged card (an inference from the
     * public BCM5704 architecture and the driver supporting it). Model it as
     * function 0 spawning an identical sibling at function 1 of the same slot.
     * Both are this same type running the same per-function code, so the two
     * share the implementation rather than forking it, and each gets its own
     * register file, SRAM, PHY, ring engine, status block and interrupt. Only
     * function 0 spawns, so the sibling at function 1 does not recurse.
     *
     * The PCI core ran pci_init_multifunction for this function before this
     * realize, so set the multifunction capability and header bit by hand
     * now: without the capability on function 0 the core rejects registering
     * a function 1 as populating a single-function device. The sibling
     * carries the full four-tuple so a SerDes override on function 0 reaches
     * function 1 too.
     */
    if (bcm570x_is_5704(s) && PCI_FUNC(dev->devfn) == 0) {
        PCIBus *bus = pci_get_bus(dev);
        NICInfo *nd = qemu_find_nic_info(TYPE_BCM570X, false, NULL);
        PCIDevice *f1;
        MACAddr mac = s->conf.macaddr;
        uint64_t next = 1;

        dev->cap_present |= QEMU_PCI_CAP_MULTIFUNCTION;
        pci_conf[PCI_HEADER_TYPE] |= PCI_HEADER_TYPE_MULTI_FUNCTION;

        f1 = pci_new_multifunction(PCI_DEVFN(PCI_SLOT(dev->devfn), 1),
                                   TYPE_BCM570X);
        qdev_prop_set_string(&f1->qdev, "model", "bcm5704");
        qdev_prop_set_uint16(&f1->qdev, "vendor-id", s->vendor_id);
        qdev_prop_set_uint16(&f1->qdev, "device-id", s->device_id);
        qdev_prop_set_uint16(&f1->qdev, "subsystem-vendor-id",
                             s->subsystem_vendor_id);
        qdev_prop_set_uint16(&f1->qdev, "subsystem-id", s->subsystem_id);
        /* Both functions sit on one bus and face one driver. */
        qdev_prop_set_bit(&f1->qdev, "pci-x", s->pcix);
        qdev_prop_set_bit(&f1->qdev, "link-change-status",
                          s->link_change_status);
        qdev_prop_set_bit(&f1->qdev, "pm-cap", s->pm_cap);
        /* The second port takes the next -nic naming this device. */
        if (nd) {
            qemu_configure_nic_device(&f1->qdev, false, NULL);
        }
        /* Its address is the first's plus one unless that -nic gave one. */
        if (!nd || nd->mac_generated) {
            for (int i = 0; i < 6; i++) {
                next += (uint64_t)mac.a[5 - i] << (8 * i);
            }
            for (int i = 0; i < 6; i++) {
                mac.a[i] = next >> (8 * (5 - i));
            }
            qdev_prop_set_macaddr(&f1->qdev, "mac", mac.a);
        } else {
            mac = nd->macaddr;
        }
        /* One part: function 1 reads and writes function 0's image. */
        bcm570x_nvram_put_mac(s, BCM570X_NVRAM_MAC_B, mac.a);
        BCM570X(f1)->nvram = s->nvram;
        if (!pci_realize_and_unref(f1, bus, errp)) {
            bcm570x_cleanup_net(s);
            return;
        }
    }
}

static void bcm570x_exit(PCIDevice *dev)
{
    Bcm570xState *s = BCM570X(dev);

    bcm570x_cleanup_net(s);
    timer_del(&s->coal_timer);
    timer_del(&s->tx_coal_timer);
}

static void bcm570x_reset_hold(Object *obj, ResetType type)
{
    Bcm570xState *s = BCM570X(obj);

    bcm570x_bufmgr_cancel_start(s);
    /*
     * A cold reset zeroes the register file, the on-chip SRAM and the
     * indirect-window bases. The firmware-ready complement is arranged only
     * by the driver-triggered global reset (bcm570x_global_reset), which is
     * the one the driver writes the magic for and then polls; the chip id in
     * MISC_CTL lives in PCI config space and survives either.
     */
    memset(s->regfile, 0, sizeof(s->regfile));
    if (bcm570x_is_5704(s)) {
        bcm570x_nvram_reset(s);
    }
    memset(s->sram, 0, sizeof(s->sram));
    s->reg_win_base = 0;
    s->mem_win_base = 0;
    s->tx_cons = 0;
    s->status_tx_cons = 0;
    s->status_rx_prod = 0;
    s->rx_prod_staged = 0;
    s->rx_std_cons = 0;
    s->rx_jumbo_cons = 0;
    sgi_net_rx_latency_reset(&s->rx_latency);
    s->tx_busy = false;
    s->irq_masked = true;
    s->irq_pending = false;
    s->status_kick_done = false;
    s->status_tag = 0;
    s->rx_coal_pending = 0;
    s->tx_coal_pending = 0;
    s->rx_coal_expired = false;
    s->tx_coal_expired = false;
    if (s->rx_flush_bh) {
        qemu_bh_cancel(s->rx_flush_bh);
    }
    bcm570x_reset_rx_queue(s);
    timer_del(&s->coal_timer);
    timer_del(&s->tx_coal_timer);
    bcm570x_phy_reset(&s->phy);
    bcm570x_load_station_address(s);
    bcm570x_update_irq(s);
}

/*
 * The migration stream carries the interrupt's cause and its masks but not
 * the wire itself. Re-derive the line on the destination from the restored
 * state so it asserts INTA exactly when the source did, and so
 * PCISTATE.INTR_NOT_ACTIVE and the wire agree. The PHY state is nested in
 * this device's migration section.
 */
static bool bcm570x_post_load(void *opaque, int version_id, Error **errp)
{
    Bcm570xState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->mig_eeprom_configured != s->eeprom_configured ||
        s->mig_eeprom_device_id != s->eeprom_device_id ||
        s->mig_eeprom_length != s->eeprom_length ||
        s->mig_eeprom_read_only != s->eeprom_read_only) {
        error_setg(errp, "bcm570x: EEPROM migration configuration mismatch");
        return false;
    }

    if (s->bufmgr_start_pending) {
        if ((bcm570x_regfile_read(s, BCM570X_BUFMGR_MODE) &
             BCM570X_BUFMGR_MODE_ENABLE) ||
            !timer_pending(&s->bufmgr_start_timer)) {
            error_setg(errp, "bcm570x: invalid buffer-manager timer state");
            return false;
        }
    } else if (timer_pending(&s->bufmgr_start_timer)) {
        error_setg(errp, "bcm570x: unexpected buffer-manager timer");
        return false;
    }

    /* The PHY migrates its cable state; NetClientState does not. */
    qemu_get_queue(s->nic)->link_down = s->phy.link_down;
    bcm570x_update_irq(s);
    /*
     * Rebuild any missing timer from the restored register state so a
     * malformed stream cannot strand live work.
     */
    if (s->rx_coal_pending != 0 && !s->rx_coal_expired &&
        !timer_pending(&s->coal_timer)) {
        uint32_t ticks = bcm570x_regfile_read(s, BCM570X_HCC_RX_COAL_TICKS);

        timer_mod(&s->coal_timer, now + (int64_t)ticks * BCM570X_COAL_TICK_NS);
    }
    if (s->tx_coal_pending != 0 && !s->tx_coal_expired &&
        !timer_pending(&s->tx_coal_timer)) {
        uint32_t ticks = bcm570x_regfile_read(s, BCM570X_HCC_TX_COAL_TICKS);

        timer_mod(&s->tx_coal_timer,
                  now + (int64_t)ticks * BCM570X_COAL_TICK_NS);
    }
    return true;
}

static bool bcm570x_nvram_needed(void *opaque)
{
    return bcm570x_is_5704(opaque);
}

static const VMStateDescription vmstate_bcm570x_nvram = {
    .name = "bcm570x/nvram",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = bcm570x_nvram_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER(nvram_store, Bcm570xState),
        VMSTATE_UINT8(nvram_req, Bcm570xState),
        VMSTATE_UINT8(nvram_won, Bcm570xState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_bcm570x = {
    .name = "bcm570x",
    .version_id = 10,
    .minimum_version_id = 10,
    .post_load_errp = bcm570x_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, Bcm570xState),
        VMSTATE_UINT32_ARRAY(regfile, Bcm570xState, BCM570X_REG_FILE_WORDS),
        VMSTATE_UINT32_ARRAY(sram, Bcm570xState, BCM570X_SRAM_WORDS),
        VMSTATE_UINT8(mig_eeprom_device_id, Bcm570xState),
        VMSTATE_UINT64(mig_eeprom_length, Bcm570xState),
        VMSTATE_BOOL(mig_eeprom_configured, Bcm570xState),
        VMSTATE_BOOL(mig_eeprom_read_only, Bcm570xState),
        VMSTATE_UINT32(reg_win_base, Bcm570xState),
        VMSTATE_UINT32(mem_win_base, Bcm570xState),
        VMSTATE_UINT16(tx_cons, Bcm570xState),
        VMSTATE_UINT16(status_tx_cons, Bcm570xState),
        VMSTATE_UINT16(status_rx_prod, Bcm570xState),
        VMSTATE_UINT16(rx_prod_staged, Bcm570xState),
        VMSTATE_STRUCT(rx_latency, Bcm570xState, 0,
                       vmstate_sgi_net_rx_latency, SGINetRxLatency),
        VMSTATE_UINT16(rx_std_cons, Bcm570xState),
        VMSTATE_UINT16(rx_jumbo_cons, Bcm570xState),
        VMSTATE_BOOL(irq_masked, Bcm570xState),
        VMSTATE_BOOL(irq_pending, Bcm570xState),
        VMSTATE_BOOL(status_kick_done, Bcm570xState),
        VMSTATE_UINT8(status_tag, Bcm570xState),
        VMSTATE_UINT16(rx_coal_pending, Bcm570xState),
        VMSTATE_UINT16(tx_coal_pending, Bcm570xState),
        VMSTATE_TIMER(coal_timer, Bcm570xState),
        VMSTATE_TIMER(tx_coal_timer, Bcm570xState),
        VMSTATE_STRUCT(phy, Bcm570xState, 0, vmstate_bcm570x_phy,
                       Bcm570xPhyState),
        VMSTATE_BOOL(rx_coal_expired, Bcm570xState),
        VMSTATE_BOOL(tx_coal_expired, Bcm570xState),
        VMSTATE_BOOL(bufmgr_start_pending, Bcm570xState),
        VMSTATE_TIMER(bufmgr_start_timer, Bcm570xState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_bcm570x_nvram,
        NULL
    }
};

static const Property bcm570x_properties[] = {
    DEFINE_PROP_UINT16("vendor-id", Bcm570xState, vendor_id,
                       BCM570X_VENDOR_ID),
    DEFINE_PROP_UINT16("device-id", Bcm570xState, device_id,
                       BCM570X_DEVICE_ID),
    DEFINE_PROP_UINT16("subsystem-vendor-id", Bcm570xState,
                       subsystem_vendor_id, BCM570X_SUBSYS_VENDOR_ID),
    DEFINE_PROP_UINT16("subsystem-id", Bcm570xState, subsystem_id,
                       BCM570X_SUBSYS_ID),
    DEFINE_PROP_STRING("model", Bcm570xState, model),
    DEFINE_PROP_DRIVE("eeprom", Bcm570xState, eeprom_blk),
    DEFINE_PROP_UINT8("eeprom-device-id", Bcm570xState, eeprom_device_id,
                      BCM570X_EEPROM_NO_DEVICE_ID),
    DEFINE_PROP_BOOL("pci-x", Bcm570xState, pcix, false),
    DEFINE_PROP_BOOL("link-change-status", Bcm570xState, link_change_status,
                     false),
    DEFINE_PROP_BOOL("pm-cap", Bcm570xState, pm_cap, false),
    DEFINE_PROP_UINT32("rx-arrival-latency-us", Bcm570xState,
                       rx_arrival_latency_us, SGI_NET_RX_LATENCY_DEFAULT_US),
    DEFINE_NIC_PROPERTIES(Bcm570xState, conf),
};

static void bcm570x_init(Object *obj)
{
    Bcm570xState *s = BCM570X(obj);

    object_initialize_child(obj, "phy", &s->phy, TYPE_BCM570X_PHY);
    qdev_init_gpio_in_named(DEVICE(obj), bcm570x_link_changed, "link-changed",
                            1);
    timer_init_ns(&s->bufmgr_start_timer, QEMU_CLOCK_VIRTUAL,
                  bcm570x_bufmgr_start, s);
    timer_init_ns(&s->coal_timer, QEMU_CLOCK_VIRTUAL, bcm570x_rx_coal_timer,
                  s);
    timer_init_ns(&s->tx_coal_timer, QEMU_CLOCK_VIRTUAL,
                  bcm570x_tx_coal_timer, s);
}

/*
 * The chip is a 64-bit PCI agent: it samples REQ64# as reset ends and
 * reports a 32-bit bus in PCI State bit 4 when it did not see it.
 */
static void bcm570x_req64_sampled(PCIDevice *dev, bool asserted)
{
    uint32_t pcistate = pci_get_long(dev->config + BCM570X_PCI_PCISTATE);

    if (asserted) {
        pcistate &= ~BCM570X_PCISTATE_32BIT_BUS;
    } else {
        pcistate |= BCM570X_PCISTATE_32BIT_BUS;
    }
    pci_set_long(dev->config + BCM570X_PCI_PCISTATE, pcistate);
}

static void bcm570x_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    pc->realize = bcm570x_realize;
    pc->exit = bcm570x_exit;
    pc->config_read = bcm570x_config_read;
    pc->config_write = bcm570x_config_write;
    pc->vendor_id = BCM570X_VENDOR_ID;
    pc->device_id = BCM570X_DEVICE_ID;
    pc->revision = 0x00;
    pc->class_id = PCI_CLASS_NETWORK_ETHERNET;

    rc->phases.hold = bcm570x_reset_hold;
    PCI_64BIT_DEVICE_CLASS(oc)->req64_sampled = bcm570x_req64_sampled;
    dc->vmsd = &vmstate_bcm570x;
    dc->desc = "Broadcom NetXtreme BCM570x Gigabit Ethernet";
    device_class_set_props(dc, bcm570x_properties);
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
}

static const TypeInfo bcm570x_types[] = {
    {
        .name = TYPE_BCM570X,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(Bcm570xState),
        .instance_init = bcm570x_init,
        .class_init = bcm570x_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_CONVENTIONAL_PCI_DEVICE },
            { INTERFACE_PCI_64BIT_DEVICE },
            { },
        },
    },
};

DEFINE_TYPES(bcm570x_types)
