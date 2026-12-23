/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI SN0 Hub: processor, memory/directory, I/O and network interfaces in an
 * 8 MB register window per node. Registers support guest console bring-up;
 * unknown accesses are reported.
*/

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "exec/tb-flush.h"
#include "qemu/units.h"
#include "hw/1wire/crc.h"
#include "hw/1wire/ds2505.h"
#include "hw/misc/sgi-xio-port.h"
#include "hw/misc/sgi-hub.h"
#include "hw/misc/sgi-router.h"
#include "hw/misc/sgi-elsc.h"
#include "hw/misc/sgi-onewire-slot.h"
#include "hw/nvram/sgi-elsc-nvram.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "hw/char/serial-mm.h"
#include "chardev/char.h"
#include "migration/vmstate.h"
#include "qemu/timer.h"
#include "exec/cpu-common.h"
#include "exec/cpu-interrupt.h"
#include "hw/core/cpu.h"
#include "hw/mips/sgi/sgi-cpu.h"
#include "hw/mips/sgi/sgi-synthetic-serial.h"
#include "hw/misc/sgi-xio-widget.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/cpus.h"
#include "qemu/host-utils.h"
#include "system/system.h"
#include "system/runstate.h"
#include "system/tcg.h"
#include "trace.h"

/* Processor interface, at the base of the window. */
#define HUB_PI_REGION_PRESENT   0x000018  /* which memory regions exist */
#define HUB_PI_PROCESSOR_NUMBER 0x000020  /* which processor is reading */
#define HUB_PI_CALIAS_SIZE      0x000028  /* size of the cached alias */
/* the only way to set or clear one */
#define HUB_PI_INT_MODIFY       0x000090
#define HUB_PI_INT_PEND0        0x000098  /* pending interrupts, first bank */
/* pending interrupts, second bank */
#define HUB_PI_INT_PEND1        0x0000a0
/* first bank reaching processor A */
#define HUB_PI_INT_MASK0_A      0x0000a8
/* second bank reaching processor A */
#define HUB_PI_INT_MASK1_A      0x0000b0
/* first bank reaching processor B */
#define HUB_PI_INT_MASK0_B      0x0000b8
/* second bank reaching processor B */
#define HUB_PI_INT_MASK1_B      0x0000c0

/*
 * I/O interface: the Hub's own widget block on the crossbar. It shares
 * the identification, status and control slots of the block every widget
 * begins with (hw/misc/sgi-xio-widget.h); the rest of its registers,
 * the interrupt destination at 0x400138 among them, are its own.
 */
#define HUB_IO_BASE             0x400000
#define HUB_IO_WIDGET_ID        (HUB_IO_BASE + SGI_XIO_WIDGET_ID)
#define HUB_IO_WIDGET_STATUS    (HUB_IO_BASE + SGI_XIO_WIDGET_STATUS)
#define HUB_IO_WIDGET_CONTROL   (HUB_IO_BASE + SGI_XIO_WIDGET_CONTROL)

/* XIO ID layout; the always-one low bit is the XIO contract's. */
#define IO_WIDGET_ID_REVISION_SHIFT 28
#define IO_WIDGET_ID_REVISION_MAX   0xf
#define IO_WIDGET_ID_PART       (0xc101ULL << 12)
#define IO_WIDGET_ID_ONE        1ULL
#define IO_WIDGET_ID_MFG_SHIFT  1

/*
 * Widget number resets to 1 (the address map's Hub widget) and the crossbar
 * credit to 2. The tag-mode bit reports hardware and is not writable.
*/
#define IO_WIDGET_CONTROL_NUMBER    1ULL
#define IO_WIDGET_CONTROL_CREDIT    (2ULL << 13)
#define IO_WIDGET_CONTROL_RESET     (IO_WIDGET_CONTROL_NUMBER | \
                                     IO_WIDGET_CONTROL_CREDIT)
#define IO_WIDGET_CONTROL_TAG_MODE  (1ULL << 4)
#define IO_WIDGET_CONTROL_WRITABLE  (0x7fffffULL & ~IO_WIDGET_CONTROL_TAG_MODE)

/* The first registers Linux writes; both must accept a write at reset. */
#define HUB_IO_XTALK_TIMEOUT    0x4003b8
#define HUB_IO_XTALK_PRESCALE   0x4003c0

/*
 * Graphics node/widget routing, two entries: which node, processor and widget
 * a graphics interrupt targets. Bits 3:0 widget number, bits 12:4 node
 * number, bit 16 processor, bit 20 valid (public SN0 hubio.h IIO_IGFX_INIT
 * layout). Plain storage: the low 21 bits store, the rest read and write as
 * zero.
*/
#define HUB_IO_GFX_INIT_0       0x400140
#define HUB_IO_GFX_INIT_1       0x400148
#define IO_GFX_INIT_MASK        0x1fffffU    /* bits 20:0 */
#define IO_GFX_INIT_VALID       (1U << 20)

/* Scratch: a 36-bit word of four sub-fields, firmware's private boot state. */
/*
 * Access protection, widget access, the inbound device error mask, the
 * interrupt destination and the error-shutdown enables. The model stores
 * them and enforces none, as it does the processor interface's protection.
 */
#define HUB_IO_LOCAL_ACCESS     0x400100
#define HUB_IO_ACCESS_OVERRIDE  0x400108
#define HUB_IO_OUTBOUND_ACCESS  0x400110
#define HUB_IO_INBOUND_ACCESS   0x400118
#define HUB_IO_DEVICE_ERR_MASK  0x400120
#define HUB_IO_INT_DEST         0x400138
#define HUB_IO_MISC_ENABLE      0x4001e8
/* Widget 0 and widgets 8-15; bits 7:1 are reserved. */
#define IO_WIDGET_ACCESS_MASK   0xff01ULL
/* Bit 28 sent, bit 24 enable, 16:8 node, 6:0 interrupt number. */
#define IO_INT_DEST_MASK        0x1101ff7fULL
/* Bit 12 clears the precise-error latch; 8, 4 and 0 report a shutdown. */
#define IO_MISC_PRECISE_CLEAR   BIT_ULL(12)
#define IO_MISC_SHUTDOWN_MASK   0x111

#define HUB_IO_SCRATCH_0        0x400150
#define HUB_IO_SCRATCH_1        0x400158
#define IO_SCRATCH_MASK         0x0000000f00f11fffULL
/* The bit the stock PROM's first processor sets once it has its answer. */
#define IO_SCRATCH_PROM_ALIVE   (1ULL << 23)

/*
 * Incoming XIO request buffers: only slots 7-14's C register, the ones
 * firmware's diagnostic scan reads. They read zero; nothing is in flight.
*/
#define HUB_IO_ICRB_C_BASE      0x4004f0  /* slot 7's C register */
#define HUB_IO_ICRB_C_STRIDE    0x20      /* one slot to the next */
#define HUB_IO_ICRB_C_FIRST     7
#define HUB_IO_ICRB_C_LAST      14

/*
 * Block transfer engines: they work from reset gated on nothing, addresses
 * keep bits 39:7 only, and a transfer completes inside the control store that
 * launches it.
*/
#define HUB_BTE_BASE            0x410000  /* engine 0; engine 1 at +0x10000 */
#define HUB_BTE_STRIDE          0x10000
#define HUB_BTE_LENGTH          0x00      /* length/status */
#define HUB_BTE_SOURCE          0x08
#define HUB_BTE_DEST            0x10
#define HUB_BTE_CONTROL         0x18      /* a store launches; a load stops */
#define HUB_BTE_NOTIFY          0x20      /* notification address */
#define HUB_BTE_INTERRUPT       0x28      /* interrupt level and node */

#define BTE_LENGTH_BUSY         (1ULL << 20)
#define BTE_LENGTH_ERROR        (1ULL << 16)
#define BTE_LENGTH_LINES        0xffffULL
#define BTE_ADDRESS_MASK        0x000000ffffffff80ULL  /* bits 39:7 */
#define BTE_LINE_SIZE           128
#define BTE_CONTROL_POISON      (1ULL << 8)
#define BTE_CONTROL_NOTIFY      (1ULL << 4)
#define BTE_CONTROL_ZFILL       (1ULL << 0)
#define BTE_CONTROL_MASK        (BTE_CONTROL_POISON | BTE_CONTROL_NOTIFY | \
                                 BTE_CONTROL_ZFILL)
#define BTE_INT_LEVEL_SHIFT     16
#define BTE_INT_LEVEL_MASK      (0x7fULL << BTE_INT_LEVEL_SHIFT)
#define BTE_INT_NODE_MASK       0x1ffULL

/* Each engine's bit of the I/O error-clear register below. */
#define IO_ERROR_CLEAR_BTE(engine)  (1ULL << (17 + (engine)))

/* 512 KiB per call: the diagnostic's transfer is one call each way. */
#define BTE_COPY_CHUNK_LINES    4096

/* Memory and directory interface. */
/* real firmware's diagnostic LED, CPU A */
#define HUB_MD_INDICATOR_0      0x220050
#define HUB_MD_INDICATOR_1      0x220058  /* same, CPU B */
/* SN00 diagnostic indicator, CPU A */
#define HUB_MD_SN00_INDICATOR_0 0x220080
#define HUB_MD_SN00_INDICATOR_1 0x2200a0  /* same, CPU B */

/*
 * Slot identity and microcontroller status. The boot flash's ready signal
 * appears at two positions that are one signal; both must read ready.
*/
#define HUB_MD_SLOT_ID_USTAT    0x220048
#define MD_SLOT_FLASH_READY_LOW  (1ULL << 0)
#define MD_SLOT_XJMP_ID          (1ULL << 2)
#define MD_SLOT_FLASH_READY_HIGH (1ULL << 4)
#define MD_SLOT_MASTER_MODULE    (1ULL << 7)
#define MD_SLOT_ID_MASK          0x7
#define MD_SLOT_FLASH_READY     (MD_SLOT_FLASH_READY_LOW | \
                                 MD_SLOT_FLASH_READY_HIGH)
#define IO_XTALK_TIMEOUT_MASK   0xffULL
#define IO_XTALK_PRESCALE_MASK  0xffffffULL

/*
 * Memory configuration, masked storage; the non-zero reset value is the fact
 * that matters.
 */
#define HUB_MD_CONFIG           0x200018

/* One-wire bus master, 34 bits wide: the upper timing phase is bits 33:27. */
#define HUB_MD_ONEWIRE          0x2000a8
#define MD_ONEWIRE_RXDATA       (1ULL << 0)
#define MD_ONEWIRE_DONE         (1ULL << 1)
#define MD_ONEWIRE_SAMPLE_SHIFT 2
#define MD_ONEWIRE_SAMPLE       (0xffULL << MD_ONEWIRE_SAMPLE_SHIFT)
#define MD_ONEWIRE_PULSE_SHIFT  10
#define MD_ONEWIRE_PULSE        (0x3ffULL << MD_ONEWIRE_PULSE_SHIFT)
#define MD_ONEWIRE_PHASE_LO     (0x7fULL << 20)
#define MD_ONEWIRE_PHASE_HI     (0x7fULL << 27)

/* The completion and received-data bits are the device's to report. */
#define MD_ONEWIRE_WRITABLE     (MD_ONEWIRE_SAMPLE | MD_ONEWIRE_PULSE | \
                                 MD_ONEWIRE_PHASE_LO | MD_ONEWIRE_PHASE_HI)

/*
 * Slot duration, chosen not derived: the encodings' real-time meaning is not
 * established. The phase reset value comes from the memory-directory unit's
 * own reset state; the one-wire interface does not otherwise define it.
*/
#define MD_ONEWIRE_SLOT_NS      1000

#define MD_ONEWIRE_PHASE_INIT   0x31ULL
#define MD_ONEWIRE_RESET        ((MD_ONEWIRE_PHASE_INIT << 20) | \
                                 (MD_ONEWIRE_PHASE_INIT << 27))

/*
 * The Hub one-wire responder is a DS2505 holding the PIMM manufacturing
 * record; headless bring-up reads it as the remote NIC. Family code 0Bh; the
 * machine supplies a synthetic 48-bit per-unit serial. The part is
 * unprogrammed, so every memory byte reads 0xff and every redirection byte
 * says "not redirected" by the part's own definition: what the record bytes
 * should say is an open question, and a blank part states nothing.
*/
#define MD_ONEWIRE_ROM_FAMILY      0x0b
#define MD_ONEWIRE_SERIAL_MASK     MAKE_64BIT_MASK(0, 48)
#define MD_CONFIG_MASK          0x003fffffffffffffULL  /* 54-bit register */
#define MD_CONFIG_RESET         0x001e7fbc3fffffffULL

/* All eight read zero: firmware's memory test aborts on any valid bit. */
#define HUB_MD_ERROR_BASE       0x200050
#define HUB_MD_ERROR_STRIDE     8
/* The last error slot, MD_MISC_ERROR_CLR. */
#define HUB_MD_ERROR_LAST_OFF   (HUB_MD_ERROR_BASE + 7 * HUB_MD_ERROR_STRIDE)

/* Per-DIMM mode initialisation: write-only in both sources, unstored. */
#define HUB_MD_MEM_DIMM_INIT    0x200090
#define HUB_MD_DIR_DIMM_INIT    0x200098

#define HUB_MD_PERF_CNT0        0x210010  /* then 1 to 5, eight bytes on */
#define MD_PERF_CNT_MASK        0x00000000000fffffULL  /* 20-bit counter */

/* The PCF8584 (hw/i2c/pcf8584.c) is mapped over this window in realize. */
#define HUB_MD_I2C_BASE         0x220000  /* PCF8584, S0 then S1 eight on */

/*
 * The junk-bus UART: an NS16550 at an eight-byte stride, which belongs to the
 * junk bus, not the chip. A shipped Origin 200 has no such part.
*/
#define HUB_MD_JUNKUART_BASE    0x2200c0
/* eight-byte stride, junk-bus rule */
#define HUB_MD_JUNKUART_REGSHIFT 3
#define HUB_MD_JUNKUART_OSC_HZ  12000000  /* the port's reference crystal */
/* The 16550 wants the oscillator already divided by sixteen. */
#define HUB_MD_JUNKUART_CLOCK   (HUB_MD_JUNKUART_OSC_HZ / 16)

/* Present is hardware-sensed and read-only; enable is firmware's to set. */
#define HUB_PI_CPU_PRESENT_A    0x000040
#define HUB_PI_CPU_PRESENT_B    0x000048
/* Error spool addresses, bits 31:3; firmware parks a reset marker in B's. */
#define HUB_PI_ERR_PENDING      0x000400
#define HUB_PI_ERR_MASK_A       0x000408
#define HUB_PI_ERR_MASK_B       0x000410
#define HUB_PI_ERR_SPOOL_A      0x000418
#define HUB_PI_ERR_SPOOL_B      0x000420
#define HUB_PI_ERR_SPOOL_SIZE   0x000428
#define HUB_PI_ERR_STATUS_BASE  0x000430
#define HUB_PI_ERR_STATUS_LAST  0x000468
#define HUB_PI_ERR_STATUS_STRIDE 8
#define PI_ERR_MASK             0x01ffffffU
#define PI_ERR_SPOOL_MASK       0xfffffff8ULL
#define PI_ERR_SPOOL_SIZE_MASK  0xf
#define PI_ERR_STATUS0_VALID    (1ULL << 63)
#define PI_ERR_STATUS0_OVERRUN  (1ULL << 62)
#define PI_ERR_STATUS0_ADDR_SHIFT 25
#define PI_ERR_STATUS0_ADDR_MASK  0x3ffffffffe000000ULL
/* The processor's physical address is 40 bits; the record keeps 39:3. */
#define PI_ERR_PHYSICAL_BITS    40

/* Timed-out request buffers: nothing times out here, so both read zero. */
#define HUB_PI_TIMEDOUT_BUF_A   0x000480
#define HUB_PI_TIMEDOUT_BUF_B   0x000488

#define HUB_PI_CPU_ENABLE_A     0x000050
#define HUB_PI_NMI_A            0x000070
#define HUB_PI_NMI_B            0x000078
#define HUB_PI_SOFT_RESET       0x000080
#define HUB_PI_CPU_ENABLE_B     0x000058

/*
 * Real-time counter: 52 bits counting the clock the machine connects, read
 * off the virtual clock so it ticks between two reads a few instructions
 * apart, which Linux's arming depends on. A write moves the origin, not the
 * count.
*/
#define HUB_PI_RT_COUNT         0x030100
#define HUB_PI_RT_COMPARE_A     0x000108
#define HUB_PI_RT_COMPARE_B     0x000110
#define HUB_PI_RT_PENDING_A     0x000120
#define HUB_PI_RT_PENDING_B     0x000128
#define HUB_PI_RT_ENABLE_A      0x000140
#define HUB_PI_RT_ENABLE_B      0x000148
/* The profiling comparator, shared by both processors (Linux sn0/hubpi.h). */
#define HUB_PI_PROF_COMPARE     0x000118
#define HUB_PI_PROF_PENDING_A   0x000130
#define HUB_PI_PROF_PENDING_B   0x000138
#define HUB_PI_PROF_ENABLE_A    0x000150
#define HUB_PI_PROF_ENABLE_B    0x000158
/*
 * The rate a machine supplies when it connects nothing, which every machine
 * in-tree overrides; the three supported clock rates include this number.
*/
#define PI_RT_DEFAULT_HZ        1250000ULL
#define PI_RT_MASK              (((uint64_t)1 << 52) - 1)

/* Clock control: bit 16 resets set; the network-clock bits read zero. */
#define HUB_PI_RT_LOCAL_CTRL    0x000160
#define PI_RT_LOCAL_CTRL_MASK   0x100ffULL
#define PI_RT_LOCAL_CTRL_RESET  0x10000ULL

/*
 * Graphics flow control, per processor slot: ten registers from 0x300, five
 * per slot, whose rules live in the shared block (hw/mips/sgi/pi-gfx.c).
 */
#define HUB_PI_GFX_REG(n)       (SGI_PI_GFX_BASE + 8 * (n))
/*
 * 0x2_0068: the graphics credit mode on the succeeding chip (SN1 hubpi.h),
 * and a reset-survivor or hard-reset bit in the SN0 sources. IRIX's flow
 * initialisation stores zero to it on Hubs of revision 4 and later, when
 * transaction credits are off.
 */
#define HUB_PI_GFX_CREDIT_MODE  0x020068

/* I/O interface: the crossbar link. */
#define HUB_IO_LINK_STATUS      0x400128
#define HUB_IO_LLP_LOG          0x400130
#define HUB_IO_ERROR_CLEAR      0x4001f8

/*
 * All read zero, nothing being in flight. A guest polls the deallocation
 * registers for a written pending bit to clear, so those must.
*/
#define HUB_IO_PIO_DEALLOC      0x400388
#define HUB_IO_CRB_DEALLOC      0x400390
#define HUB_IO_IOQ_FIFO_DEPTH   0x400398
#define HUB_IO_CRB_MGMT         0x4003a8
#define HUB_IO_CRB_CONTROL      0x4003b0

/* Link state: 0 failed, 1 down, 2 and 3 up; Linux tests the high bit. */
#define IO_LINK_STATE_SHIFT     12
#define IO_LINK_STATE_UP        (2ULL << IO_LINK_STATE_SHIFT)
#define IO_LINK_STATE_MASK      (3ULL << IO_LINK_STATE_SHIFT)

#define IO_LINK_MAX_BURST       (0x3fcULL << 32)
#define IO_LINK_MAX_RETRY       (0x3ffULL << 16)
#define IO_LINK_NULL_TIMEOUT    0xaULL

/* A control firmware operates (hubii_llp_enable()), so unset at reset. */
#define IO_LINK_ENABLED         (1ULL << 10)

#define IO_LINK_RESET           (IO_LINK_MAX_BURST | IO_LINK_MAX_RETRY | \
                                 IO_LINK_STATE_UP | IO_LINK_NULL_TIMEOUT)

/* The link state and mode stay read-only: nothing may claim the link down. */
#define IO_LINK_WARM_RESET      (1ULL << 8)
#define IO_LINK_WRITABLE        (IO_LINK_MAX_BURST | IO_LINK_MAX_RETRY | \
                                 IO_LINK_ENABLED | \
                                 0x3fULL)

/* Big-window translation table, entry n at 8n. */
#define HUB_IO_BWIN_TABLE       0x400160
#define HUB_IO_BWIN_STRIDE      8

/* Thirteen bits and no valid bit: disable by naming an absent widget. */
#define IO_BWIN_MASK            0x1fff
#define IO_BWIN_SPACE           (1U << 12) /* set selects I/O space */
#define IO_BWIN_WIDGET_SHIFT    8
#define IO_BWIN_WIDGET_MASK     (0xfU << IO_BWIN_WIDGET_SHIFT)
#define IO_BWIN_SLICE_MASK      0x1f       /* XIO address bits 33:29 */
#define IO_BWIN_SLICE_SHIFT     29

/* Network interface. */
#define HUB_NI_STATUS           0x600000  /* status, revision and identity */
#define HUB_NI_SCRATCH_0        0x600100
#define HUB_NI_SCRATCH_1        0x600108
#define HUB_NI_VECTOR_PARMS     0x600200
#define HUB_NI_VECTOR           0x600208
#define HUB_NI_VECTOR_DATA      0x600210
#define HUB_NI_VECTOR_STATUS    0x600300
#define HUB_NI_RETURN_VECTOR    0x600308
#define HUB_NI_VECTOR_READ_DATA 0x600310
#define HUB_NI_VECTOR_CLEAR     0x600380
#define HUB_NI_META_TABLE       0x638000
#define HUB_NI_LOCAL_TABLE      0x638100
#define NI_ROUTE_STRIDE         8
#define NI_ROUTE_MASK           0xf

/*
 * The node numbers an M-mode address can carry: an eight-bit field. The
 * existing M-mode fabric limits destination numbers to 0 through 255.
*/
#define SGI_HUB_NET_NUMBERS     256

#define NI_VECTOR_PIOID_MASK    (0x3ffULL << 40)
#define NI_VECTOR_WRITEID_MASK  (0xffULL << 32)
#define NI_VECTOR_ADDRESS_MASK  0xffff8ULL
#define NI_VECTOR_TYPE_MASK     0x3ULL

#define NI_VECTOR_VALID         (1ULL << 63)
#define NI_VECTOR_TARGET_SHIFT  51
#define NI_VECTOR_STATUS_ADDR_MASK 0xfffffff8ULL

#define NI_VECTOR_READ          0
#define NI_VECTOR_WRITE         1
#define NI_VECTOR_EXCHANGE      3
#define NI_VECTOR_ADDRESS_ERROR 4

/*
 * Port reset: bit 0 resets this Hub's node. The model restarts the whole
 * machine for it (sgi-hub.rst says why). Bit 1 resets the link. Bit 7 sends
 * a warm reset across the link, which no software does without bit 0 and
 * which the model does not carry out. The protection register is not
 * consulted; only OpenBSD arms it.
*/
#define HUB_NI_PORT_RESET       0x600008
#define NI_PORT_RESET_LOCAL     (1ULL << 0)  /* resets this Hub */
#define NI_PORT_RESET_LINK      (1ULL << 1)  /* resets the link */
#define NI_PORT_RESET_WARM      (1ULL << 7)  /* warm reset over the link */

/*
 * Protection configuration: one bit that permits reset, resetting permissive.
 * Storage the model never consults (the port-reset path must not require it
 * armed, because Linux never arms it). Store it because OpenBSD arms it
 * before rebooting.
*/
#define HUB_NI_PROTECTION       0x600010
#define NI_PROTECTION_MASK      0x1ULL
#define NI_PROTECTION_RESET     0x1ULL

/*
 * Diagnostic parameters: nineteen bits of link fault injection and tuning:
 * a port-timeout reset, forced eight-bit mode, port disable, deliberate data
 * errors. The routed fabric consumes the data-error bit, and the next link
 * reset samples the eight-bit bit; the remaining controls are stored and
 * never acted on. No source establishes a reset value for the port-timeout
 * bit or a nonzero reset for the rest; zero at reset is the model's stated
 * choice, the port-error precedent.
*/
#define HUB_NI_DIAG_PARMS       0x600110
#define NI_DIAG_PARMS_MASK      0x7ffffULL
#define NI_DIAG_SEND_DATA_ERROR (1ULL << 0)
#define NI_DIAG_EIGHT_BIT       (1ULL << 12)

/*
 * PIO protection: region-permission storage this model never consults (one
 * bit per region, permissive at reset) and its write-only override, whose
 * only documented semantic is that writing the password "SGIrules" unlocks
 * the protection.
*/
#define HUB_NI_IO_PROTECT       0x600400
#define HUB_NI_IO_PROT_OVRRD    0x600408
#define NI_IO_PROTECT_RESET     (~0ULL)
#define NI_PROT_OVRRD_PASSWORD  0x53474972756c6573ULL  /* "SGIrules" */

/*
 * The LLP port registers. The parameters register is sixteen bits of storage
 * (tuning for a link this machine does not model) whose reset value
 * carries the null-packet timeout in bits 15:10 and the maximum burst in bits
 * 9:0. The routed fabric latches diagnostic traffic errors in the error
 * register; its clearing alias returns and clears them.
*/
#define HUB_NI_PORT_PARMS       0x608000
#define HUB_NI_PORT_ERROR       0x608008
#define HUB_NI_PORT_ERROR_CLEAR 0x608088
#define NI_PORT_PARMS_MASK      0xffffULL
#define NI_PORT_PARMS_RESET     ((6ULL << 10) | 0x3f0)
#define NI_PORT_ERROR_MASK      0x3fffffffffULL
#define NI_PORT_ERROR_LINK_RESET (1ULL << 37)
#define NI_PORT_CHECK_ERROR_SHIFT 8
#define NI_PORT_ERROR_COUNT_MASK 0xffULL
#define HUB_NI_AGEING_BASE      0x600500
#define HUB_NI_AGEING_STRIDE    8
#define HUB_NI_AGEING_COUNT     8
#define NI_AGEING_MASK          0xfffULL

/*
 * Status: M mode, link-up per the product's wiring, the node field programmed
 * by firmware (or the nasid property), region-size resetting set. With the
 * link down, bit 28 gives the reason: one if the link never came out of
 * reset, zero if it came up and then failed. Reset sets it and the link
 * coming up clears it, so a Hub with no cabled peer (Origin 200, the one-node
 * Origin 2000) reads one. IRIX 6.5.30 treats down-and-zero as a fatal
 * CrayLink loss on every bus error while NI protection permits reset, and the
 * stock PROM leaves protection permitting it.
*/
#define NI_STATUS_MORE_NODES    (1ULL << 18)
#define NI_STATUS_EIGHT_BIT     (1ULL << 30)
#define NI_STATUS_LINK_UP       (1ULL << 29)
#define NI_STATUS_NEVER_OUT_OF_RESET (1ULL << 28)
#define NI_STATUS_REGION_SIZE   (1ULL << 17)
#define NI_STATUS_NODE_SHIFT    8
#define NI_STATUS_NODE_MASK     (0x1ffULL << NI_STATUS_NODE_SHIFT)
#define NI_STATUS_REVISION_SHIFT 4
#define NI_STATUS_REVISION_MAX  0xf

#define NI_STATUS_RESET         (NI_STATUS_REGION_SIZE | \
                                 NI_STATUS_NEVER_OUT_OF_RESET)
#define NI_STATUS_WRITABLE      (NI_STATUS_MORE_NODES | \
                                 NI_STATUS_REGION_SIZE | \
                                 NI_STATUS_NODE_MASK)

uint32_t sgi_hub_programmed_nasid(const SGIHubState *s)
{
    return (s->ni_status & NI_STATUS_NODE_MASK) >> NI_STATUS_NODE_SHIFT;
}

bool sgi_hub_sends_data_error(const SGIHubState *s)
{
    return s->ni_diag_parms & NI_DIAG_SEND_DATA_ERROR;
}

void sgi_hub_latch_port_error(SGIHubState *s, uint64_t errors)
{
    s->ni_port_error |= errors & NI_PORT_ERROR_MASK;
}

void sgi_hub_record_port_check_error(SGIHubState *s)
{
    uint64_t count = extract64(s->ni_port_error,
                               NI_PORT_CHECK_ERROR_SHIFT, 8);

    if (count != NI_PORT_ERROR_COUNT_MASK) {
        s->ni_port_error = deposit64(s->ni_port_error,
                                     NI_PORT_CHECK_ERROR_SHIFT, 8,
                                     count + 1);
    }
}


/*
 * Interrupt modify: seven bits of number, the top bit selecting the bank, and
 * a set bit. The only way to change a pending bit; the Bridge writes here.
*/
#define PI_INT_MODIFY_NUMBER    0x7f
#define PI_INT_MODIFY_SET       0x100

/*
 * The cached-alias size is a four-bit code, and resets to the largest. The
 * reset value covers only the pre-store window: the real PROM stores the 4
 * KiB code in its earliest per-processor bring-up, before anything
 * cross-node, and never reads the register back.
*/
#define PI_CALIAS_SIZE_MASK     0xf
#define PI_CALIAS_SIZE_RESET    15

/*
 * One descriptor per decoded doubleword; the ranged families keep their own
 * predicates ahead of the walk. Peek and store are the side-effect-free
 * halves (diagnostic shadow, vector PIO, the 32-bit merge); the read and
 * write hooks carry the guest-visible side effects.
*/
enum {
    HUB_REG_STORE       = 1 << 0, /* a plain write stores val & wmask */
    HUB_REG_DIAG        = 1 << 1, /* the diagnostic shadow reads it */
    HUB_REG_VECTOR      = 1 << 2, /* a remote vector PIO reaches it */
    HUB_REG_TRACE_READ  = 1 << 3, /* in the protocol-read trace set */
    HUB_REG_TRACE_WRITE = 1 << 4, /* in the protocol-write trace set */
    HUB_REG_READ_CLEARS = 1 << 5, /* a full-width read has side effects */
    HUB_REG_WRITE_CLEARS = 1 << 6, /* a write clears each asserted bit */
    HUB_REG_TRACE_COORD = 1 << 7, /* in the coordination trace set */
    HUB_REG_TRACE_PENDING = 1 << 8, /* its reads go to the pending trace */
};

typedef struct SGIHubRegDef {
    hwaddr offset;
    /* which of an A/B pair or bank the hooks get */
    unsigned arg;
    unsigned flags;
    size_t field;               /* backing state, when width is nonzero */
    unsigned width;             /* sizeof that state: 1, 4 or 8; 0 = none */
    uint64_t wmask;             /* what a HUB_REG_STORE write keeps */
    uint64_t (*read)(SGIHubState *s, hwaddr addr, unsigned arg);
    uint64_t (*peek)(SGIHubState *s, unsigned arg);
    void (*store)(SGIHubState *s, unsigned arg, uint64_t val);
    void (*write)(SGIHubState *s, hwaddr addr, unsigned arg, uint64_t val,
                  unsigned size);
} SGIHubRegDef;

static const SGIHubRegDef *sgi_hub_reg_lookup(hwaddr addr);

static uint64_t sgi_hub_reg_peek(SGIHubState *s, const SGIHubRegDef *reg)
{
    const void *p = (const char *)s + reg->field;

    if (reg->peek) {
        return reg->peek(s, reg->arg);
    }
    switch (reg->width) {
    case 1:
        return *(const uint8_t *)p;
    case 4:
        return *(const uint32_t *)p;
    default:
        return *(const uint64_t *)p;
    }
}

static bool sgi_hub_reg_peekable(const SGIHubRegDef *reg)
{
    return reg->peek || reg->width;
}

static bool sgi_hub_reg_storable(const SGIHubRegDef *reg)
{
    return reg->store || ((reg->flags & HUB_REG_STORE) && reg->width);
}

static void sgi_hub_reg_store(SGIHubState *s, const SGIHubRegDef *reg,
                              uint64_t val)
{
    void *p = (char *)s + reg->field;

    if (reg->store) {
        reg->store(s, reg->arg, val);
        return;
    }
    val &= reg->wmask;
    switch (reg->width) {
    case 1:
        *(uint8_t *)p = val;
        break;
    case 4:
        *(uint32_t *)p = val;
        break;
    default:
        *(uint64_t *)p = val;
        break;
    }
}

/*
 * Rendezvous-register protocol traces, separate from the generic MMIO trace
 * and tested on the access's aligned register.
*/
static void sgi_hub_trace_protocol_write(SGIHubState *s, hwaddr addr,
                                         uint64_t value, unsigned int size)
{
    const SGIHubRegDef *reg = sgi_hub_reg_lookup(addr & ~(hwaddr)7);
    CPUState *cpu;

    if (!reg || !(reg->flags & HUB_REG_TRACE_WRITE)) {
        return;
    }

    cpu = current_cpu;
    trace_sgi_hub_protocol_write(
        cpu ? cpu->cpu_index : -1, s->cpu_base,
        sgi_hub_programmed_nasid(s), cpu ? cpu->cc->get_pc(cpu) : 0,
        addr, value, size, qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static void sgi_hub_trace_protocol_read(SGIHubState *s, hwaddr addr,
                                        uint64_t value, unsigned int size)
{
    const SGIHubRegDef *reg = sgi_hub_reg_lookup(addr & ~(hwaddr)7);
    CPUState *cpu;

    if (!reg || !(reg->flags & HUB_REG_TRACE_READ)) {
        return;
    }

    cpu = current_cpu;
    trace_sgi_hub_protocol_read(
        cpu ? cpu->cpu_index : -1, s->cpu_base,
        sgi_hub_programmed_nasid(s), cpu ? cpu->cc->get_pc(cpu) : 0,
        addr, value, size, qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/* Which translation entry an address is, if it is one. */
static bool sgi_hub_bwin_entry(hwaddr addr, unsigned int *n)
{
    hwaddr off = addr - HUB_IO_BWIN_TABLE;

    if (addr < HUB_IO_BWIN_TABLE ||
        off >= SGI_HUB_BWIN_ENTRIES * HUB_IO_BWIN_STRIDE ||
        off % HUB_IO_BWIN_STRIDE) {
        return false;
    }

    *n = off / HUB_IO_BWIN_STRIDE;
    return true;
}

/* Slots 7-14's C register only; the base check keeps the subtraction safe. */
static bool sgi_hub_icrb_c_entry(hwaddr addr)
{
    hwaddr off;
    unsigned int slot;

    if (addr < HUB_IO_ICRB_C_BASE) {
        return false;
    }

    off = addr - HUB_IO_ICRB_C_BASE;
    if (off % HUB_IO_ICRB_C_STRIDE) {
        return false;
    }

    slot = HUB_IO_ICRB_C_FIRST + off / HUB_IO_ICRB_C_STRIDE;
    return slot <= HUB_IO_ICRB_C_LAST;
}

/*
 * Which engine's register an address is: six aligned doublewords per block.
 */
static bool sgi_hub_bte_entry(hwaddr addr, unsigned int *engine, hwaddr *reg)
{
    hwaddr off;

    if (addr < HUB_BTE_BASE) {
        return false;
    }

    off = addr - HUB_BTE_BASE;
    *engine = off / HUB_BTE_STRIDE;
    *reg = off % HUB_BTE_STRIDE;
    return *engine < SGI_HUB_BTES && *reg <= HUB_BTE_INTERRUPT &&
           (*reg % 8) == 0;
}

/* The eight error-cluster registers, all answering zero. */
static bool sgi_hub_md_error_entry(hwaddr addr)
{
    hwaddr off;

    if (addr < HUB_MD_ERROR_BASE || addr > HUB_MD_ERROR_LAST_OFF) {
        return false;
    }

    off = addr - HUB_MD_ERROR_BASE;
    return (off % HUB_MD_ERROR_STRIDE) == 0;
}

/*
 * Aim a window where its entry says. A window naming an absent widget lands
 * over empty XIO space and must not fault: guests disable them so.
*/
static void sgi_hub_bwin_follow(SGIHubState *s, unsigned int n)
{
    uint32_t entry = s->io_bwin[n];
    uint64_t widget = (entry & IO_BWIN_WIDGET_MASK) >> IO_BWIN_WIDGET_SHIFT;
    uint64_t slice = (uint64_t)(entry & IO_BWIN_SLICE_MASK)
                     << IO_BWIN_SLICE_SHIFT;

    memory_region_transaction_begin();
    memory_region_set_enabled(&s->bwin_window[n], false);
    memory_region_set_enabled(&s->bwin_io_window[n], false);
    if (entry & IO_BWIN_SPACE) {
        if (n != 0 || slice) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-hub: unsupported I/O big window %u, widget %"
                          PRIu64 ", slice 0x%" PRIx64 "\n", n, widget, slice);
        } else {
            memory_region_set_alias_offset(&s->bwin_io_window[n],
                                           widget << s->xio_widget_shift);
            memory_region_set_enabled(&s->bwin_io_window[n], true);
        }
    } else {
        memory_region_set_alias_offset(&s->bwin_window[n],
                                       (widget << s->xio_widget_shift) |
                                       slice);
        memory_region_set_enabled(&s->bwin_window[n], true);
    }
    memory_region_transaction_commit();
}

/*
 * Floor beneath the windows: zero is a choice, no source says what is real.
 */
static uint64_t sgi_hub_bwin_empty_read(void *opaque, hwaddr addr,
                                        unsigned size)
{
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: read of %u bytes through big window %u at offset "
                  "0x%" HWADDR_PRIx ", which reaches no widget\n", size,
                  (unsigned)(addr / SGI_HUB_BWIN_SIZE),
                  (hwaddr)(addr % SGI_HUB_BWIN_SIZE));
    return 0;
}

static void sgi_hub_bwin_empty_write(void *opaque, hwaddr addr, uint64_t val,
                                     unsigned size)
{
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " through big window %u at "
                  "offset 0x%" HWADDR_PRIx ", which reaches no widget\n", val,
                  (unsigned)(addr / SGI_HUB_BWIN_SIZE),
                  (hwaddr)(addr % SGI_HUB_BWIN_SIZE));
}

static const MemoryRegionOps sgi_hub_bwin_empty_ops = {
    .read = sgi_hub_bwin_empty_read,
    .write = sgi_hub_bwin_empty_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

/*
 * The floor beneath the claim aliases: a node-qualified access whose number
 * neither Hub has programmed fails, and is never served by a Hub the number
 * does not name. The error, not a timeout, is the conservative response to an
 * unobserved fault; discovery only needs the probe not to complete normally.
*/
static MemTxResult sgi_hub_claim_error_read(void *opaque, hwaddr addr,
                                            uint64_t *val, unsigned size,
                                            MemTxAttrs attrs)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: read of %u bytes at offset 0x%" HWADDR_PRIx
                  " in a node-qualified stride no Hub claims\n", size, addr);
    *val = 0;
    return MEMTX_DECODE_ERROR;
}

static MemTxResult sgi_hub_claim_error_write(void *opaque, hwaddr addr,
                                             uint64_t val, unsigned size,
                                             MemTxAttrs attrs)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: write of 0x%" PRIx64 " at offset 0x%" HWADDR_PRIx
                  " in a node-qualified stride no Hub claims\n", val, addr);
    return MEMTX_DECODE_ERROR;
}

static const MemoryRegionOps sgi_hub_claim_error_ops = {
    .read_with_attrs = sgi_hub_claim_error_read,
    .write_with_attrs = sgi_hub_claim_error_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
    .impl.unaligned = true,
};

/* The claim views this Hub fills: each populated processor's and its own. */
static bool sgi_hub_claim_view_present(const SGIHubState *s, unsigned int view)
{
    return view == SGI_HUB_DEVICE_VIEW || view < s->cpus;
}

/*
 * Forward declarations: sgi_hub_walk() needs sgi_hub_first_turn(), defined
 * with the rest of the route-table register handling below; the claim and
 * link-state machinery above needs both.
*/
static bool sgi_hub_net_neighbor(SGIHubState *s, Object **peer_port,
                                 unsigned int *peer_index);
static SGIHubState *sgi_hub_reach(SGIHubState *s, uint32_t number);

/*
 * Aim this Hub's claim aliases by its own derived reachability: for every
 * peer Hub this Hub's own hop-by-hop walk reaches at that peer's current
 * number, one alias per view and space sits at that node number and resolves
 * into the peer's own stride in the canonical map; every other alias is
 * disabled, so its stride falls to the error floor. This Hub always reaches
 * itself directly: while two Hubs both hold the reset value zero, each keeps
 * zero for itself.
*/
static void sgi_hub_claim_apply(SGIHubState *s)
{
    unsigned int view, space, i;

    if (!s->claim_ready) {
        return;
    }

    memory_region_transaction_begin();
    for (view = 0; view < SGI_HUB_CLAIM_VIEWS; view++) {
        if (!sgi_hub_claim_view_present(s, view)) {
            continue;
        }
        for (space = 0; space < SGI_HUB_CLAIM_SPACES; space++) {
            for (i = 0; i < s->net_peer_count; i++) {
                MemoryRegion *alias = &s->claim_alias[view][space][i];
                SGIHubState *peer = s->net_peers[i];
                uint32_t number = sgi_hub_programmed_nasid(peer);
                bool reachable = number < SGI_HUB_NET_NUMBERS &&
                                 sgi_hub_reach(s, number) == peer;

                if (reachable) {
                    memory_region_set_address(alias,
                        ((hwaddr)space << s->claim_space_shift) |
                        ((hwaddr)number << s->claim_node_shift));
                    memory_region_set_alias_offset(alias,
                        ((hwaddr)space << s->claim_space_shift) |
                        ((hwaddr)peer->stride << s->claim_node_shift));
                }
                memory_region_set_enabled(alias, reachable);
            }
        }
    }
    memory_region_transaction_commit();
}

/*
 * Bring this Hub's end of the link up at the width the two ends settle on
 * now. The link coming up clears the never-out-of-reset reason for good,
 * until the next reset; a later loss reads as a failure.
 */
static void sgi_hub_link_up(SGIHubState *s, Object *peer_port,
                            unsigned int peer_index)
{
    s->ni_status = (s->ni_status & ~(NI_STATUS_NEVER_OUT_OF_RESET |
                                     NI_STATUS_EIGHT_BIT)) |
                   NI_STATUS_LINK_UP;
    if (sgi_net_port_negotiate_eight_bit(OBJECT(s), 0, peer_port,
                                         peer_index)) {
        s->ni_status |= NI_STATUS_EIGHT_BIT;
    }
}

/*
 * This Hub's own network port's link-up bit: a cable present, not down, with
 * the peer port enabled (sgi_net_cable_neighbor() also requires this Hub's
 * own side enabled, always true because a Hub has no admin-disable
 * diagnostic). It is read-only to the guest and set again at every reset.
 * The eight-bit bit is the width the link settled on when it came up or was
 * last reset, so a link that stays up keeps it; a link that is down has no
 * width and reads zero.
*/
static void sgi_hub_link_refresh(SGIHubState *s)
{
    Object *peer_port;
    unsigned int peer_index;
    bool up = sgi_hub_net_neighbor(s, &peer_port, &peer_index);

    if (!up) {
        s->ni_status &= ~(NI_STATUS_LINK_UP | NI_STATUS_EIGHT_BIT);
    } else if (!(s->ni_status & NI_STATUS_LINK_UP)) {
        sgi_hub_link_up(s, peer_port, peer_index);
    }
}

/*
 * A link reset, completed at the moment it is asked for: the link layers
 * re-run their reset handshake and settle the width from both ends' force
 * bits, and both ends latch the port error's link-reset bit. With nothing
 * to answer, the link stays down, never out of reset, and only this end
 * latches. Everything else, the node number and mode, routing, vector and
 * diagnostic state, keeps its value, which is what lets software reset the
 * link and keep running. Finishing at once satisfies every software wait
 * seen: the kernel polls the clearing alias without a bound until the bit
 * reads clear, and the firmware reads it once and then checks the link.
 */
static void sgi_hub_ni_link_reset(SGIHubState *s)
{
    Object *peer_port;
    unsigned int peer_index;

    trace_sgi_hub_ni_link_reset(s->cpu_base, s->nasid);
    sgi_hub_latch_port_error(s, NI_PORT_ERROR_LINK_RESET);
    if (!sgi_hub_net_neighbor(s, &peer_port, &peer_index)) {
        s->ni_status = (s->ni_status & ~(NI_STATUS_LINK_UP |
                                         NI_STATUS_EIGHT_BIT)) |
                       NI_STATUS_NEVER_OUT_OF_RESET;
        return;
    }
    sgi_hub_link_up(s, peer_port, peer_index);
    sgi_net_port_link_reset(peer_port, peer_index);
}

/*
 * This Hub's own derived state (link-up bit, claim aliases) needs
 * re-deriving, whether because this Hub's own port heard peer_changed or
 * because this Hub is the one that just changed locally.
*/
static void sgi_hub_net_changed(SGIHubState *s)
{
    sgi_hub_link_refresh(s);
    sgi_hub_claim_apply(s);
}

/*
 * This Hub's own state changed locally: a route-table write, a
 * programmed-number change, or reset exit. Recompute this Hub's own state and
 * tell this Hub's cable's peer, starting a fresh flood so it reaches every
 * other device transitively (including every other Hub in the machine,
 * whose own claim aliases may need to move too (a duplicate-number tie-break
 * can shift which Hub answers for a number neither side of this Hub's own
 * cable holds).
*/
static void sgi_hub_net_originate(SGIHubState *s)
{
    Object *peer_port;
    unsigned int peer_index;

    /*
     * Every Hub the flood reaches may move its claim aliases in a commit of
     * its own, and every commit re-renders the flat view of every address
     * space in the machine, so one transaction defers them to a single
     * commit. The flood only re-derives link bits, Router port state and
     * claim aliases from the route tables; nothing in it accesses an
     * address space.
     */
    memory_region_transaction_begin();
    sgi_hub_net_changed(s);
    sgi_net_port_flood_start();
    if (s->net_cable && sgi_net_cable_other_end(s->net_cable, OBJECT(s), 0,
                                                &peer_port, &peer_index)) {
        sgi_net_port_peer_changed(peer_port, peer_index);
    }
    memory_region_transaction_commit();
}

/*
 * Power to the Hub's module comes or goes. An unpowered Hub answers nothing:
 * a register access gets the bus's unassigned-access result, as a gated
 * device's blocked access does (tz_mpc_handle_block() in hw/misc/tz-mpc.c),
 * its big window is switched off the way a PCI device's BARs are with the
 * command register (pci_update_mappings() in hw/pci/pci.c), and its port
 * reads disabled, so the peer finds the link lost, link-up zero with the
 * reason left at "failed" (the link was up). The flood that follows
 * re-derives every peer's link bits and claim aliases. Power returning brings
 * the link up through the same flood.
 *
 * The I2C adapter window sits over the register space and keeps answering:
 * the controller is reached through it, and a model that cut it would leave
 * the standby controller unreachable over its own bus. That is an
 * approximation; on hardware the adapter shares the node's supply.
 */
void sgi_hub_set_power(SGIHubState *s, bool on)
{
    if (s->unpowered == !on) {
        return;
    }
    s->unpowered = !on;
    memory_region_set_enabled(&s->bwin, on);
    sgi_hub_net_originate(s);
}

/*
 * The public size table: zero disables the window, one is 4 KiB, and every
 * further code doubles it, up to 64 MiB at fifteen.
*/
static uint64_t sgi_hub_calias_bytes(uint32_t code)
{
    return code ? 4 * KiB << (code - 1) : 0;
}

/*
 * Size the nameless low memory windows to the programmed cached-alias size:
 * within the window a processor's node-field-zero memory access stays on its
 * own node; beyond it the access falls through to the claim layer, which
 * routes stride zero by programmed number. One register serves both
 * processors' views (the PAM idiom again: the machine pre-creates each window
 * at the largest encodable size, and a store, reset or load only resizes and
 * gates it).
*/
static void sgi_hub_calias_update(SGIHubState *s)
{
    uint64_t size = sgi_hub_calias_bytes(s->pi_calias_size);
    unsigned int view;

    memory_region_transaction_begin();
    for (view = 0; view < s->cpus; view++) {
        MemoryRegion *window = s->calias_window[view];

        if (!window) {
            continue;
        }
        if (size) {
            memory_region_set_size(window, size);
        }
        memory_region_set_enabled(window, size != 0);
    }
    memory_region_transaction_commit();
}

/*
 * The programmed number moved, by a store, a reset or a load: recompute this
 * Hub's own reachability and tell whatever this Hub's own port connects to,
 * so every other Hub's claim aliases and link bits that depend on it
 * re-derive too.
*/
static void sgi_hub_report_number(SGIHubState *s)
{
    sgi_hub_net_originate(s);
}

/* Level outputs, recomputed on every change: raise-on-set becomes a storm. */
static void sgi_hub_update_irq(SGIHubState *s)
{
    unsigned int bank;
    unsigned int cpu;

    for (cpu = 0; cpu < SGI_HUB_PROCESSORS; cpu++) {
        for (bank = 0; bank < SGI_HUB_PENDING_BANKS; bank++) {
            qemu_set_irq(s->bank_irq[bank][cpu],
                         !!(s->pi_int_pend[bank] &
                            s->pi_int_mask[cpu * SGI_HUB_PENDING_BANKS +
                                           bank]));
        }
        qemu_set_irq(s->rt_irq[cpu], s->pi_rt_pending[cpu] &&
                                     s->pi_rt_enable[cpu]);
        qemu_set_irq(s->prof_irq[cpu], s->pi_prof_pending[cpu] &&
                                       s->pi_prof_enable[cpu]);
    }
}

/*
 * A request queued on a processor can run after something else has set its
 * enable since: a later guest write, a reset or a snapshot load. The
 * register the Hub holds now is the request that stands, so a request that
 * no longer matches it does nothing. One gap remains: an unhalt runs as
 * exclusive work with the BQL dropped, so with several processors one
 * already running can still check and clear the halt while the main
 * thread resets the machine or loads a snapshot. Record/replay has a
 * single processor and never reaches it.
 */
static bool sgi_hub_cpu_enable_stands(CPUState *cs, run_on_cpu_data data,
                                      bool enabled)
{
    SGIHubState *s = data.host_ptr;

    return !!s->pi_cpu_enable[cs->cpu_index - s->cpu_base] == enabled;
}

static void sgi_hub_rt_partner_stopped(SGIHubState *s, unsigned int slice);

static void sgi_hub_cpu_unhalt(CPUState *cs, run_on_cpu_data data)
{
    if (sgi_hub_cpu_enable_stands(cs, data, true)) {
        cpu_reset_interrupt(cs, CPU_INTERRUPT_HALT);
        cs->halted = 0;
    }
}

static void sgi_hub_cpu_halt(CPUState *cs, run_on_cpu_data data)
{
    if (sgi_hub_cpu_enable_stands(cs, data, false)) {
        cpu_interrupt(cs, CPU_INTERRUPT_HALT);
    }
}

/*
 * A run-loop exit the Hub forces on a processor, whether a bare kick or the
 * one queued work brings: who kicked (-1 for no processor), whom, why.
*/
static void sgi_hub_trace_kick(CPUState *target, const char *reason)
{
    if (trace_event_get_state_backends(TRACE_SGI_HUB_KICK)) {
        trace_sgi_hub_kick(current_cpu ? current_cpu->cpu_index : -1,
                           target->cpu_index, reason);
    }
}

/*
 * This node's processor for a slice. qemu_get_cpu() walks the machine's whole
 * processor list, and the parked-poller paths below ask for one on every
 * poll, so the answer is kept. A slice not yet created resolves on a later
 * call rather than being remembered as absent. A slice past the node's
 * populated sockets has none: the vCPU numbered after this node's last is
 * the next node's, which a write to this Hub's processor B enable must not
 * reach.
*/
static CPUState *sgi_hub_cpu(SGIHubState *s, unsigned int slice)
{
    assert(slice < SGI_HUB_PROCESSORS);
    if (slice >= s->cpus) {
        return NULL;
    }
    if (unlikely(!s->cpu[slice])) {
        s->cpu[slice] = qemu_get_cpu(s->cpu_base + slice);
    }
    return s->cpu[slice];
}

/*
 * A processor that is not executing guest code: the machine is paused, as it
 * is for a system reset, or the accelerator is qtest, which never runs
 * any. Its state is safe to change from here under the BQL, and queued work
 * would only run later.
 */
bool sgi_hub_cpu_paused(SGIHubState *s, unsigned int cpu)
{
    CPUState *cs = sgi_hub_cpu(s, cpu);

    return !cs || cs->stopped || qtest_enabled();
}

static void sgi_hub_queue_cpu_enable(SGIHubState *s, unsigned int cpu,
                                     bool enabled, bool synchronous)
{
    CPUState *cs = sgi_hub_cpu(s, cpu);
    run_on_cpu_func fn = enabled ? sgi_hub_cpu_unhalt : sgi_hub_cpu_halt;
    run_on_cpu_data data = RUN_ON_CPU_HOST_PTR(s);

    if (!cs) {
        return;
    }
    sgi_hub_trace_kick(cs, enabled ? "cpu-enable" : "cpu-disable");
    if (synchronous && sgi_hub_cpu_paused(s, cpu)) {
        /*
         * A system reset runs with every processor paused, and a paused
         * processor's state is safe to change from here under the BQL.
         * Work the guest queued before the pause may still run afterwards,
         * which is why each request checks the enable it was made for
         * (sgi_hub_cpu_enable_stands() names the one gap left). A running
         * processor is never waited for: that deadlocks under
         * record/replay, where its thread needs the replay lock this
         * thread holds, so the change is queued on it instead.
         */
        fn(cs, data);
        return;
    }
    if (enabled) {
        async_safe_run_on_cpu(cs, fn, data);
    } else {
        async_run_on_cpu(cs, fn, data);
    }
}

/*
 * Processors reset outside a Hub reset lost the lines the Hub holds and
 * every halt: drive the lines again and halt the disabled ones. BQL held.
 */
void sgi_hub_resync_cpus(SGIHubState *s)
{
    sgi_hub_update_irq(s);
    for (unsigned int cpu = 0; cpu < SGI_HUB_PROCESSORS; cpu++) {
        CPUState *cs = sgi_hub_cpu(s, cpu);

        if (cs && !s->pi_cpu_enable[cpu]) {
            cpu_interrupt(cs, CPU_INTERRUPT_HALT);
        }
    }
}

void sgi_hub_set_cpu_enable(SGIHubState *s, unsigned int cpu, bool enabled,
                            bool synchronous)
{
    s->pi_cpu_enable[cpu] = enabled;
    sgi_hub_queue_cpu_enable(s, cpu, enabled, synchronous);
    if (!enabled) {
        sgi_hub_rt_partner_stopped(s, cpu);
    }
}

/*
 * A processor whose module lost power keeps nothing, so it is reset as it
 * stops and halted, as QEMU's power controllers turn a processor off. A
 * plain halt would end at the first enabled interrupt the Hub still
 * raises; after reset Status.ERL masks every one, and the module's
 * controller sends no NMI to an unpowered module. The work runs on the
 * processor's own thread, so the reset never races its execution, and
 * only while the disable still stands.
 */
static void sgi_hub_cpu_power_off(CPUState *cs, run_on_cpu_data data)
{
    if (sgi_hub_cpu_enable_stands(cs, data, false)) {
        cpu_reset(cs);
        /* The reset may have changed the byte order the blocks were made in. */
        queue_tb_flush(cs);
        cs->halted = 1;
        cs->exception_index = EXCP_HLT;
    }
}

void sgi_hub_power_off_cpu(SGIHubState *s, unsigned int cpu)
{
    CPUState *cs = sgi_hub_cpu(s, cpu);

    s->pi_cpu_enable[cpu] = false;
    if (!cs) {
        return;
    }
    sgi_hub_trace_kick(cs, "power-off");
    if (sgi_hub_cpu_paused(s, cpu)) {
        sgi_hub_cpu_power_off(cs, RUN_ON_CPU_HOST_PTR(s));
        return;
    }
    async_run_on_cpu(cs, sgi_hub_cpu_power_off, RUN_ON_CPU_HOST_PTR(s));
}

static void sgi_hub_write_cpu_enable(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    bool enabled = val & 1;

    sgi_hub_set_cpu_enable(s, arg, enabled, false);
}

/* Wake the other processor without changing Hub state. */
static void sgi_hub_kick_peer(CPUState *peer, const char *reason)
{
    if (!peer || peer == current_cpu) {
        return;
    }

    sgi_hub_trace_kick(peer, reason);
    qemu_cpu_kick(peer);
}

/*
 * The read assists hand a polling reader's local peer a slice. They exist for
 * single-threaded round-robin execution, where one host slice serves every
 * processor and a bounded guest poll can expire before the peer it waits for
 * has run at all. Under multi-threaded execution that peer holds its own host
 * thread and is already running, so the kick releases nobody and costs the
 * peer a run-loop exit on every poll. Write-side phase changes still kick
 * unconditionally: those are rare, and warm-reset discovery depends on them.
*/
/*
 * Single-threaded round-robin TCG is the only mode that hands slices around,
 * so it is the only one the assist can help. Asking tcg_enabled() first also
 * keeps the accelerator query out of a build configured without TCG, where it
 * has no definition to link against. Callers with more than one peer to kick
 * ask this before their loop, so a suppressed assist does not resolve
 * processors it will not kick.
*/
static bool sgi_hub_polled_kicks_land(void)
{
    return tcg_enabled() && !qemu_tcg_mttcg_enabled();
}

static void sgi_hub_kick_polled_peer(CPUState *peer, const char *reason)
{
    if (!sgi_hub_polled_kicks_land()) {
        return;
    }

    sgi_hub_kick_peer(peer, reason);
}

static void sgi_hub_rt_alive_update(SGIHubState *s);

/* Slice B's PEND1 credit is about to be set or spent; was it held? */
static void sgi_hub_trace_pend1_credit(SGIHubState *s, const char *what,
                                       bool held)
{
    if (trace_event_get_state_backends(TRACE_SGI_HUB_PEND1_CREDIT)) {
        CPUState *cpu = current_cpu;

        trace_sgi_hub_pend1_credit(cpu ? cpu->cpu_index : -1, s->cpu_base,
                                   sgi_hub_programmed_nasid(s), what, held,
                                   cpu ? cpu->cc->get_pc(cpu) : 0);
    }
}

static void sgi_hub_int_modify(SGIHubState *s, uint64_t val)
{
    unsigned int number = val & PI_INT_MODIFY_NUMBER;
    unsigned int bank = number / SGI_HUB_BANK_BITS;
    unsigned int i;
    CPUState *primary = sgi_hub_cpu(s, 0);
    uint64_t bit = 1ULL << (number % SGI_HUB_BANK_BITS);
    uint64_t before = s->pi_int_pend[bank];
    uint64_t after = val & PI_INT_MODIFY_SET ? before | bit : before & ~bit;
    /*
     * Credit slice B a PEND1 snapshot before kicking it: the PROM's bit 113.
     */
    bool credit = bank == 1 && number == 113 && primary &&
                  current_cpu == primary;

    /*
     * Only this function changes a pending bank while the machine runs, and
     * it runs under the BQL. Readers can be on another processor's thread
     * without it, so the bank is published with release order: the PROM uses
     * these bits as mailboxes, and a processor that sees a bit must also see
     * the memory its sender wrote before setting it. The credit goes first so
     * a reader that sees bit 113 also sees its credit.
     */
    if (credit) {
        sgi_hub_trace_pend1_credit(
            s, "set", qatomic_xchg(&s->pi_int_pend1_primary_credit, true));
    }
    qatomic_store_release(&s->pi_int_pend[bank], after);
    sgi_hub_update_irq(s);
    if (credit) {
        sgi_hub_rt_alive_update(s);
    }

    /*
     * The PROM uses pending bits as barrier mailboxes; release the pollers. A
     * write that set a bit already set, or cleared one already clear, has
     * released nobody: every poller on this bank reads back what it read last
     * time. Where the kick can hand a slice on (round-robin) it still
     * goes out either way, because there the yield is the point and
     * warm-reset discovery depends on it. Everywhere else the target is
     * running on its own thread, so the kick costs it a run-loop exit and
     * buys a poll it was about to make anyway.
    */
    if (after != before || sgi_hub_polled_kicks_land()) {
        for (i = 0; i < s->cpus; i++) {
            sgi_hub_kick_peer(sgi_hub_cpu(s, i), "int-modify");
        }
    }
}

static uint64_t sgi_hub_int_pending_read(SGIHubState *s, unsigned int bank);

static uint64_t sgi_hub_int_pend1_read(SGIHubState *s)
{
    CPUState *primary = sgi_hub_cpu(s, 0);
    CPUState *secondary = sgi_hub_cpu(s, 1);
    uint64_t value = qatomic_load_acquire(&s->pi_int_pend[1]);

    if (s->cpus >= 2 && primary && secondary && current_cpu == secondary &&
        (value & (1ULL << (113 - SGI_HUB_BANK_BITS)))) {
        /* One exchange, so a credit set meanwhile is not lost. */
        if (qatomic_xchg(&s->pi_int_pend1_primary_credit, false)) {
            sgi_hub_trace_pend1_credit(s, "consumed", true);
        } else {
            sgi_hub_kick_polled_peer(primary, "pend1-poll");
        }
        return value;
    }

    return sgi_hub_int_pending_read(s, 1);
}

static void sgi_hub_kick_remote_scratch_node(SGIHubState *s)
{
    unsigned int i;

    if (!current_cpu ||
        (current_cpu->cpu_index >= s->cpu_base &&
         current_cpu->cpu_index < s->cpu_base + s->cpus)) {
        return;
    }

    /*
     * A remote scratch write is a discovery phase change; release the node.
     */
    for (i = 0; i < s->cpus; i++) {
        sgi_hub_kick_peer(sgi_hub_cpu(s, i), "remote-scratch");
    }
}

/*
 * Only an unchanged re-read kicks the peers: a read whose value moved is an
 * answered poll. Keyed on neither the bank's value nor the masks; both name
 * the wrong reads.
*/
static uint64_t sgi_hub_int_pending_read(SGIHubState *s, unsigned int bank)
{
    uint64_t value = qatomic_load_acquire(&s->pi_int_pend[bank]);
    unsigned int i;

    if (!current_cpu || current_cpu->cpu_index < s->cpu_base ||
        current_cpu->cpu_index >= s->cpu_base + s->cpus) {
        return value;
    }

    i = current_cpu->cpu_index - s->cpu_base;
    if (s->pi_int_pend_seen_valid[i][bank] &&
        s->pi_int_pend_seen[i][bank] == value) {
        if (sgi_hub_polled_kicks_land()) {
            for (i = 0; i < s->cpus; i++) {
                sgi_hub_kick_polled_peer(sgi_hub_cpu(s, i), "pending-reread");
            }
        }
        return value;
    }

    s->pi_int_pend_seen[i][bank] = value;
    s->pi_int_pend_seen_valid[i][bank] = true;
    return value;
}

/*
 * Bits above 39 drop silently, as firmware depends on; bits 6:0 are logged.
 */
static uint64_t sgi_hub_bte_address(unsigned int engine, const char *what,
                                    uint64_t val)
{
    if (val & (BTE_LINE_SIZE - 1)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-hub: BTE%u %s address 0x%" PRIx64 " is not "
                      "128-byte aligned; bits 6:0 are not stored\n",
                      engine, what, val);
    }
    return val & BTE_ADDRESS_MASK;
}

/*
 * Run the armed transfer inside the launching store, through the node view.
 */
static void sgi_hub_bte_launch(SGIHubState *s, unsigned int engine)
{
    uint64_t lines = s->bte_length[engine] & BTE_LENGTH_LINES;
    uint64_t src = s->bte_source[engine];
    uint64_t dst = s->bte_dest[engine];
    uint64_t control = s->bte_control[engine];
    g_autofree uint8_t *buf = NULL;
    uint64_t chunk;
    uint64_t done;

    trace_sgi_hub_bte_launch(engine, control, src, dst, lines);

    if (control & BTE_CONTROL_POISON) {
        /*
         * The poisoned directory state belongs to a directory not modelled.
         */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: BTE%u launched in poison mode; the copy "
                      "runs but no directory state is poisoned\n", engine);
    }
    if (lines == 0) {
        /* Open on hardware; completing a zero-line transfer is a choice. */
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-hub: BTE%u launched with a zero length\n", engine);
    }

    /*
     * Chunked through one bounce buffer; a failed chunk is retried line by
     * line to latch the first unmoved line, and overlapping ranges go line by
     * line to keep the engine's forward propagation.
    */
    chunk = BTE_COPY_CHUNK_LINES;
    if (!(control & BTE_CONTROL_ZFILL) &&
        src < dst + lines * BTE_LINE_SIZE &&
        dst < src + lines * BTE_LINE_SIZE) {
        chunk = 1;
    }
    if (lines) {
        buf = g_malloc(MIN(chunk, lines) * BTE_LINE_SIZE);
        if (control & BTE_CONTROL_ZFILL) {
            /* Whether zero-fill reads the source is open; not read here. */
            memset(buf, 0, MIN(chunk, lines) * BTE_LINE_SIZE);
        }
    }

    done = 0;
    while (done < lines) {
        uint64_t run = MIN(lines - done, chunk);
        MemTxResult result = MEMTX_OK;

        if (!(control & BTE_CONTROL_ZFILL)) {
            result = address_space_read(&s->bte_as,
                                        src + done * BTE_LINE_SIZE,
                                        MEMTXATTRS_UNSPECIFIED, buf,
                                        run * BTE_LINE_SIZE);
        }
        if (result == MEMTX_OK) {
            result = address_space_write(&s->bte_as,
                                         dst + done * BTE_LINE_SIZE,
                                         MEMTXATTRS_UNSPECIFIED, buf,
                                         run * BTE_LINE_SIZE);
        }
        if (result != MEMTX_OK) {
            if (run > 1) {
                /* Find the first line that does not move. */
                chunk = 1;
                continue;
            }
            /*
             * A failure latches error beside busy and keeps the unmoved
             * count; only the I/O error-clear register absolves it. Neither
             * completion path runs.
            */
            s->bte_length[engine] = BTE_LENGTH_BUSY | BTE_LENGTH_ERROR |
                                    (lines - done);
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-hub: BTE%u transfer failed at line %" PRIu64
                          " (src 0x%" PRIx64 " dst 0x%" PRIx64 ")\n",
                          engine, done, src + done * BTE_LINE_SIZE,
                          dst + done * BTE_LINE_SIZE);
            qemu_log_mask(LOG_UNIMP,
                          "sgi-hub: BTE%u error latched; the Hub error "
                          "interrupt it would raise is not modelled\n",
                          engine);
            return;
        }
        done += run;
    }

    /* Busy and the count clear; a previously latched error bit survives. */
    s->bte_length[engine] &= BTE_LENGTH_ERROR;

    if (control & BTE_CONTROL_NOTIFY) {
        /* Exactly eight bytes: the kernel reads only the first doubleword. */
        MemTxResult res;

        address_space_stq_be(&s->bte_as, s->bte_notify[engine],
                             s->bte_length[engine], MEMTXATTRS_UNSPECIFIED,
                             &res);
        if (res != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-hub: BTE%u notification address 0x%" PRIx64
                          " reaches no memory\n",
                          engine, s->bte_notify[engine]);
        }
    } else {
        /*
         * Completion arrives as a device interrupt, via interrupt modify, on
         * whichever Hub this Hub's own reachability walk reaches for the
         * destination number: this Hub itself when the number is its own. A
         * direct call, not a store through the network port, so the launching
         * store never re-enters this Hub's own register region.
        */
        uint64_t level = (s->bte_interrupt[engine] & BTE_INT_LEVEL_MASK) >>
                         BTE_INT_LEVEL_SHIFT;
        uint64_t node = s->bte_interrupt[engine] & BTE_INT_NODE_MASK;
        SGIHubState *target = sgi_hub_reach(s, node);

        if (!target) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-hub: BTE%u completion interrupt aimed at "
                          "node %" PRIu64 ", which no reachable Hub is "
                          "programmed with\n", engine, node);
            return;
        }
        sgi_hub_int_modify(target, PI_INT_MODIFY_SET | level);
    }
}

static uint64_t sgi_hub_bte_read(SGIHubState *s, unsigned int engine,
                                 hwaddr reg)
{
    switch (reg) {
    case HUB_BTE_LENGTH:
        return s->bte_length[engine];
    case HUB_BTE_SOURCE:
        return s->bte_source[engine];
    case HUB_BTE_DEST:
        return s->bte_dest[engine];
    case HUB_BTE_CONTROL:
        /* A load stops a transfer in progress; there is never one here. */
        return s->bte_control[engine];
    case HUB_BTE_NOTIFY:
        return s->bte_notify[engine];
    case HUB_BTE_INTERRUPT:
        return s->bte_interrupt[engine];
    default:
        g_assert_not_reached();
    }
}

static void sgi_hub_bte_write(SGIHubState *s, unsigned int engine,
                              hwaddr reg, uint64_t val)
{
    switch (reg) {
    case HUB_BTE_LENGTH:
        /*
         * A store arms or disarms but never absolves: a set error bit
         * survives. Whether a store can set it is open; not allowed here.
        */
        s->bte_length[engine] = (s->bte_length[engine] & BTE_LENGTH_ERROR) |
                                (val & (BTE_LENGTH_BUSY | BTE_LENGTH_LINES));
        break;
    case HUB_BTE_SOURCE:
        s->bte_source[engine] = sgi_hub_bte_address(engine, "source", val);
        break;
    case HUB_BTE_DEST:
        s->bte_dest[engine] = sgi_hub_bte_address(engine, "destination",
                                                  val);
        break;
    case HUB_BTE_CONTROL:
        s->bte_control[engine] = val & BTE_CONTROL_MASK;
        /* Launches if armed; busy clear does nothing (proposed behavior). */
        if (s->bte_length[engine] & BTE_LENGTH_BUSY) {
            sgi_hub_bte_launch(s, engine);
        }
        break;
    case HUB_BTE_NOTIFY:
        s->bte_notify[engine] = sgi_hub_bte_address(engine, "notification",
                                                    val);
        break;
    case HUB_BTE_INTERRUPT:
        s->bte_interrupt[engine] = val & (BTE_INT_LEVEL_MASK |
                                          BTE_INT_NODE_MASK);
        break;
    default:
        g_assert_not_reached();
    }
}

/*
 * clock_ns_to_ticks() divides a 128-bit product by the period, which the
 * compiler turns into a call to the 128-by-64 division helper. Every period
 * this machine sets is a whole number of nanoseconds, and for those the
 * division is by a 64-bit number, which an exact reciprocal replaces with a
 * single multiply. With k nanoseconds per tick and m = floor(2^64 / k) + 1,
 * write m*k as 2^64 + excess. Then n*m / 2^64 = n/k + n*excess/(k * 2^64), so
 * for n = qk + r the multiply answers q whenever r + n*excess/2^64 < k, and r
 * is at most k-1, so n*excess <= 2^64 is enough. The limit below is that
 * bound; beyond it the exact division still answers. A period below two
 * nanoseconds per tick has no representable reciprocal (m would be 2^64)
 * and one that is not a whole number of nanoseconds is not this division at
 * all. Both keep clock_ns_to_ticks().
*/
/* Out of line so the read above keeps inlining into its callers. */
static __attribute__((noinline)) void
sgi_hub_rt_reciprocal_build(SGIHubState *s, uint64_t period)
{
    uint64_t ns_per_tick = period >> 32;
    uint64_t reciprocal = 0;
    uint64_t limit = 0;
    uint64_t excess;

    if ((uint32_t)period == 0 && ns_per_tick >= 2) {
        reciprocal = UINT64_MAX / ns_per_tick + 1;
        /* Truncation is the point: this is m * k - 2^64. */
        excess = reciprocal * ns_per_tick;
        limit = excess ? UINT64_MAX / excess : UINT64_MAX;
    }

    BQL_LOCK_GUARD();
    seqlock_write_begin(&s->rt_seq);
    s->rt_period = period;
    s->rt_reciprocal = reciprocal;
    s->rt_reciprocal_limit_ns = limit;
    seqlock_write_end(&s->rt_seq);
}

/*
 * Where the counter has got to, from the clock rather than from stored state.
 * The clock read is what this register costs now, and this register is most
 * of the Hub's traffic, so it gets asked regularly whether a cheaper host
 * time source would do. It would not. The comparator's deadline is a timer on
 * this same virtual clock, so a second time base would fire it at a count the
 * guest never programmed; the virtual clock stops when the machine stops and
 * is stepped outright by the test harness, where host time means nothing; and
 * under instruction counting it is not host time at all. Caching is wrong for
 * the same reason a counter exists: firmware measures elapsed time by polling
 * this register, so a held value shortens what it measures.
*/
static uint64_t sgi_hub_rt_count_at(SGIHubState *s, int64_t now)
{
    uint64_t period = clock_get(s->rt_clk);
    uint64_t rt_period, reciprocal, limit;
    int64_t origin, delta;
    uint64_t low;
    uint64_t ticks;
    unsigned int start;

    /*
     * A consistent copy of what the writers change under the BQL, so a
     * reader without it never pairs one origin or period with another's
     * reciprocal.
     */
    do {
        start = seqlock_read_begin(&s->rt_seq);
        origin = s->pi_rt_origin_ns;
        rt_period = s->rt_period;
        reciprocal = s->rt_reciprocal;
        limit = s->rt_reciprocal_limit_ns;
    } while (seqlock_read_retry(&s->rt_seq, start));

    delta = now - origin;
    if (delta < 0) {
        return 0;
    }
    /* This clock carries no change callback, so notice the period here. */
    if (unlikely(period != rt_period)) {
        sgi_hub_rt_reciprocal_build(s, period);
        return clock_ns_to_ticks(s->rt_clk, delta) & PI_RT_MASK;
    }
    if (likely(reciprocal && (uint64_t)delta <= limit)) {
        mulu64(&low, &ticks, (uint64_t)delta, reciprocal);
        return ticks & PI_RT_MASK;
    }
    return clock_ns_to_ticks(s->rt_clk, delta) & PI_RT_MASK;
}

static uint64_t sgi_hub_rt_count(SGIHubState *s)
{
    return sgi_hub_rt_count_at(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/*
 * Arm a comparator's timer for its next match. One clock sample both reads
 * the counter and places the deadline: sampled twice, the counter can step
 * onto the target in between, and the timer then waits a whole revolution.
 */
static void sgi_hub_comparator_arm(SGIHubState *s, QEMUTimer *timer,
                                   uint64_t compare, bool written)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t count = sgi_hub_rt_count_at(s, now);
    uint64_t ticks = ((compare - count - 1) & PI_RT_MASK) + 1;

    if (written && compare == count) {
        ticks = 0;
    }
    timer_mod(timer, now + clock_ticks_to_ns(s->rt_clk, ticks));
}

/*
 * A hold gives up once its partner has spent the firmware's poll budget in Hub
 * accesses without answering; a partner whose thread is not running makes none.
 * The cap releases a partner that runs without touching the Hub (a fault loop).
 */
#define SGI_HUB_RT_HOLD_PARTNER_ACCESSES 200000
#define SGI_HUB_RT_HOLD_CAP_MS  60000LL
#define SGI_HUB_RT_HOLD_RECHECK_MS 100

/* What a held processor waits for. */
typedef enum SGIHubRTHoldKind {
    SGI_HUB_RT_HOLD_WITHDRAW = 1, /* the partner to read the post it clears */
    SGI_HUB_RT_HOLD_POST,         /* the partner to write its comparator */
    SGI_HUB_RT_HOLD_ALIVE,        /* the first processor's alive signal */
} SGIHubRTHoldKind;

typedef struct SGIHubRTHold {
    SGIHubState *hub;
    unsigned int slice;
    uint64_t id;
    int64_t start; /* realtime it first ran, for the trace */
    uint64_t partner_accesses; /* the partner's count when it first ran */
} SGIHubRTHold;

/* This Hub's slice for the executing processor, or -1 for any other. */
static int sgi_hub_current_slice(SGIHubState *s)
{
    if (!current_cpu || current_cpu->cpu_index < s->cpu_base ||
        current_cpu->cpu_index >= s->cpu_base + s->cpus) {
        return -1;
    }
    return current_cpu->cpu_index - s->cpu_base;
}

/* Whether a slice can still reach a read: enabled, running, not stopped. */
static bool sgi_hub_slice_can_read(SGIHubState *s, unsigned int slice)
{
    CPUState *cs = sgi_hub_cpu(s, slice);

    return cs && s->pi_cpu_enable[slice] &&
           (!cs->halted || sgi_cpu_idle_parked(cs)) && cpu_can_run(cs);
}

static const char *sgi_hub_rt_hold_kind_name(SGIHubRTHoldKind kind)
{
    switch (kind) {
    case SGI_HUB_RT_HOLD_WITHDRAW:
        return "withdraw";
    case SGI_HUB_RT_HOLD_ALIVE:
        return "alive";
    default:
        return "post";
    }
}

static void sgi_hub_rt_arm(SGIHubState *s, unsigned int index);
static void sgi_hub_rt_arm_written(SGIHubState *s, unsigned int index);
static void sgi_hub_rt_release(SGIHubState *s, unsigned int slice,
                               SGIHubRTHoldKind kind);

/* Everything a comparator write does once it is allowed to take effect. */
static void sgi_hub_rt_compare_apply(SGIHubState *s, unsigned int arg,
                                     uint64_t val)
{
    CPUState *other = sgi_hub_cpu(s, arg ^ 1);

    s->pi_rt_writes[arg]++;
    if (s->pi_rt_compare[arg] != (val & PI_RT_MASK)) {
        s->pi_rt_seen[arg] = false;
    }
    if ((arg ^ 1) < s->cpus) {
        sgi_hub_rt_release(s, arg ^ 1, SGI_HUB_RT_HOLD_POST);
    }
    s->pi_rt_compare[arg] = val & PI_RT_MASK;
    sgi_hub_rt_arm_written(s, arg);

    /*
     * A progress mailbox only while the slice's interrupt is disabled: the
     * PROM arbitrates through it that way, so kick the other processor before
     * its instruction-count timeout expires. A deadline writer has the
     * interrupt enabled and does not kick the peer.
    */
    if (!s->pi_rt_enable[arg] && (arg ^ 1) < s->cpus) {
        sgi_hub_kick_peer(other, "rt-compare-post");
    }
}

/* Let a withheld withdrawal take effect, if one is waiting. */
static void sgi_hub_rt_flush_withheld(SGIHubState *s, unsigned int slice)
{
    uint64_t val;

    if (!s->pi_rt_withheld_valid[slice]) {
        return;
    }
    val = s->pi_rt_withheld[slice];
    s->pi_rt_withheld_valid[slice] = false;
    sgi_hub_rt_compare_apply(s, slice, val);
}

/*
 * The event a hold waits for happened on another thread: end the hold here,
 * under the big lock, rather than when the held thread next runs, so the
 * partner can take its own hold at once.
*/
static void sgi_hub_rt_release(SGIHubState *s, unsigned int slice,
                               SGIHubRTHoldKind kind)
{
    CPUState *cs = sgi_hub_cpu(s, slice);

    if (s->pi_rt_hold[slice] && s->pi_rt_hold_kind[slice] == kind) {
        if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_HOLD_RELEASE)) {
            trace_sgi_hub_rt_hold_release(
                current_cpu ? current_cpu->cpu_index : -1, s->cpu_base + slice,
                sgi_hub_rt_hold_kind_name(kind), s->pi_rt_hold[slice],
                qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
                qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        }
        s->pi_rt_hold[slice] = 0;
        if (cs && s->pi_rt_parked[slice]) {
            s->pi_rt_parked[slice] = false;
            async_run_on_cpu(cs, sgi_hub_cpu_unhalt, RUN_ON_CPU_HOST_PTR(s));
        }
        if (cs) {
            sgi_hub_trace_kick(cs, "rt-hold-release");
            qemu_cpu_kick(cs);
        }
    }
}

/* A halted holder whose partner can no longer run is answered by nobody. */
static void sgi_hub_rt_partner_stopped(SGIHubState *s, unsigned int slice)
{
    if (slice < SGI_HUB_PROCESSORS && s->pi_rt_parked[slice ^ 1]) {
        sgi_hub_rt_release(s, slice ^ 1, s->pi_rt_hold_kind[slice ^ 1]);
    }
}

/* The waiting hold's cap, on a clock that stops while the VM does. */
static void sgi_hub_rt_park_expire(void *opaque)
{
    SGIHubState *s = opaque;

    for (unsigned int n = 0; n < SGI_HUB_PROCESSORS; n++) {
        if (s->pi_rt_parked[n]) {
            sgi_hub_rt_release(s, n, s->pi_rt_hold_kind[n]);
        }
    }
}

/*
 * The first processor's alive signal, as the stock PROM gives it: the alive
 * bit in I/O scratch register 0, then interrupt 113 raised through interrupt
 * modify, both from the first processor. Once both stand, the second
 * processor has what it looks for next, so a hold waiting for the signal
 * ends; and the signal counts as given until reset, because firmware clears
 * the bit again much later with no rendezvous to protect.
*/
static void sgi_hub_rt_alive_update(SGIHubState *s)
{
    if (s->pi_rt_alive_seen || s->cpus < 2 ||
        current_cpu != sgi_hub_cpu(s, 0) ||
        !(s->io_scratch[0] & IO_SCRATCH_PROM_ALIVE) ||
        !(s->pi_int_pend[1] & (1ULL << (113 - SGI_HUB_BANK_BITS)))) {
        return;
    }
    s->pi_rt_alive_seen = true;
    sgi_hub_rt_release(s, 1, SGI_HUB_RT_HOLD_ALIVE);
}

/*
 * End a withdrawal hold and land the write it was withholding, whether or not
 * a hold is still outstanding. Every caller is an access that must not see
 * the old post any more.
*/
static void sgi_hub_rt_withdraw_now(SGIHubState *s, unsigned int slice)
{
    sgi_hub_rt_release(s, slice, SGI_HUB_RT_HOLD_WITHDRAW);
    sgi_hub_rt_flush_withheld(s, slice);
}

static void sgi_hub_rt_hold(CPUState *cs, run_on_cpu_data data)
{
    SGIHubRTHold *hold = data.host_ptr;
    SGIHubState *s = hold->hub;
    unsigned int slice = hold->slice;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    const char *outcome;
    bool yield = false;
    bool traced_wait = false;
    int64_t wait_start = 0;
    int64_t wait_end = 0;
    int wait_ms = 0;

    if (!hold->start) {
        hold->start = now;
        hold->partner_accesses =
            qatomic_read(&s->pi_slice_accesses[slice ^ 1]);
    }

    for (;;) {
        now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        if (s->pi_rt_hold[slice] != hold->id) {
            outcome = "answered";
        } else if (!sgi_hub_slice_can_read(s, slice ^ 1)) {
            outcome = "partner stopped";
        } else if (cs->stop || cs->unplug) {
            outcome = "preempted by a stop";
        } else if (cpu_has_work(cs)) {
            outcome = "preempted by an interrupt";
        } else if (!cpu_work_list_empty(cs)) {
            /*
             * Work queued on this processor runs before its next instruction,
             * and a memory map change anywhere in the machine queues some on
             * every processor. Step aside for it and take the hold up again
             * behind it; the guest cannot come between.
            */
            outcome = NULL;
            yield = true;
        } else if (qatomic_read(&s->pi_slice_accesses[slice ^ 1]) -
                   hold->partner_accesses >=
                   SGI_HUB_RT_HOLD_PARTNER_ACCESSES ||
                   now - hold->start >= SGI_HUB_RT_HOLD_CAP_MS * SCALE_MS) {
            outcome = "timed out";
        } else {
            outcome = NULL;
        }

        /*
         * A wake is traced once the loop has decided what it means. The
         * stamps bracket the wait, which retakes the big lock before it
         * returns; it does not say whether it was signalled or timed out.
        */
        if (traced_wait) {
            trace_sgi_hub_rt_hold_wake(cs->cpu_index, hold->id, wait_ms,
                                       wait_start, wait_end,
                                       outcome ? outcome :
                                       yield ? "yielding" : "waiting");
        }
        if (yield) {
            if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_HOLD_YIELD)) {
                trace_sgi_hub_rt_hold_yield(
                    cs->cpu_index, hold->id, (now - hold->start) / SCALE_US,
                    now, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
            }
            async_run_on_cpu(cs, sgi_hub_rt_hold, data);
            return;
        }
        if (outcome) {
            break;
        }

        wait_ms = SGI_HUB_RT_HOLD_RECHECK_MS;
        traced_wait =
            trace_event_get_state_backends(TRACE_SGI_HUB_RT_HOLD_WAKE);
        if (traced_wait) {
            wait_start = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        }
        qemu_cond_timedwait_bql(cs->halt_cond, wait_ms);
        if (traced_wait) {
            wait_end = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        }
    }

    if (s->pi_rt_hold[slice] == hold->id) {
        s->pi_rt_hold[slice] = 0;
    }
    /*
     * However it ended, the withdrawal lands before this processor's next
     * instruction: it cannot observe a post it has already taken back.
    */
    sgi_hub_rt_flush_withheld(s, slice);
    /* End at the clock read the loop decided on, so the length is exact. */
    if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_HOLD_END)) {
        trace_sgi_hub_rt_hold_end(cs->cpu_index, outcome,
                                  (now - hold->start) / SCALE_US,
                                  s->cpu_base + (slice ^ 1), hold->start, now,
                                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                  hold->id);
    }
    object_unref(OBJECT(s));
    g_free(hold);
}

/*
 * With its counter interrupt off, a processor's comparator is a progress
 * mailbox. The stock PROM meets a node's two processors through the pair:
 * each posts the same value to its own comparator and polls the other's, and
 * the second to arrive finds the match on its first read and withdraws its
 * post shortly after. Real processors run continuously, so the first poller
 * always reads that post while it stands, and reaches it well inside its poll
 * budget. Host threads do not run continuously: a poller descheduled across
 * the post misses it, spends its budget and disables its partner. The
 * rendezvous has a second race after the match. The node's first processor
 * then publishes an alive signal (sgi_hub_rt_alive_update), and the second
 * processor's next accesses test for it; if the second gets there first it
 * steps one exchange out of the counting handshake, and the node is lost
 * later. A hold must come before the access that decides, because a hold lets
 * the access complete first, so it sits at the match read, the second
 * processor's last rendezvous access before the test. A reader is therefore
 * held in two cases, each once per partner write. The second processor,
 * reading its own posted value back before the first has given its alive
 * signal since reset, is held until the signal. A processor that has posted,
 * and re-reads anything but its own value with no partner write in between,
 * is held until the partner next writes. The first processor is never held at
 * its match: it is the one that must publish. What its partner needs from it
 * after that is the post, so the hold that keeps the post standing sits at
 * the write that takes it back (sgi_hub_rt_withhold). A hold also ends when
 * the partner can no longer run, when the held processor has a stop or a
 * deliverable interrupt, once the partner has made
 * SGI_HUB_RT_HOLD_PARTNER_ACCESSES Hub accesses, or after
 * SGI_HUB_RT_HOLD_CAP_MS. Work queued on the held
 * processor runs and the hold resumes behind it: a memory map change anywhere
 * in the machine queues such work on every processor, and the stock PROM
 * makes dozens while a node's processors meet. The hold is queued work on the
 * held processor's own vCPU. It starts at that processor's next block
 * boundary, outside the execution loop, and waits on the vCPU's halt
 * condition with the big lock released, so it holds no RCU read-side section
 * and every kick the vCPU honours reaches it. It never waits on another
 * vCPU's queue, and a Hub holds at most one processor at a time. Register
 * values are unchanged; only when the held processor resumes moves.
*/
static void sgi_hub_rt_mailbox_read(SGIHubState *s, unsigned int owner,
                                    uint64_t value)
{
    int reader = sgi_hub_current_slice(s);
    uint64_t posted;
    bool reread;
    SGIHubRTHoldKind kind;
    SGIHubRTHold *hold;
    bool round_robin;

    if (reader < 0 || reader == owner) {
        return;
    }

    s->pi_rt_seen[owner] = true;
    reread = s->pi_rt_read_at[reader] == s->pi_rt_writes[owner];
    s->pi_rt_read_at[reader] = s->pi_rt_writes[owner];
    /* This read is the answer a withheld withdrawal was waiting for. */
    sgi_hub_rt_withdraw_now(s, owner);

    posted = s->pi_rt_compare[reader];
    if (!posted || s->pi_rt_enable[0] || s->pi_rt_enable[1] ||
        s->pi_rt_hold[owner] || !tcg_enabled() ||
        !sgi_hub_slice_can_read(s, owner)) {
        return;
    }
    round_robin = !qemu_tcg_mttcg_enabled();
    if (s->pi_rt_held_at[reader] == s->pi_rt_writes[owner]) {
        return;
    }
    if (value == posted) {
        /* Only the second processor waits, and only before the signal. */
        if (reader != 1 || s->pi_rt_alive_seen) {
            return;
        }
        kind = SGI_HUB_RT_HOLD_ALIVE;
    } else {
        /* Round-robin's slice handoff already serves a missed post. */
        if (!reread || round_robin) {
            return;
        }
        kind = SGI_HUB_RT_HOLD_POST;
    }
    s->pi_rt_held_at[reader] = s->pi_rt_writes[owner];
    s->pi_rt_hold[reader] = ++s->pi_rt_hold_seq;
    s->pi_rt_hold_kind[reader] = kind;
    if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_HOLD)) {
        trace_sgi_hub_rt_hold(current_cpu->cpu_index,
                              sgi_hub_rt_hold_kind_name(kind),
                              posted, value, s->cpu_base + owner,
                              qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
                              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                              s->pi_rt_hold[reader]);
    }

    /*
     * One thread runs every processor, so waiting on it would stop the
     * partner too: halt the reader at its next block instead.
     */
    if (round_robin) {
        s->pi_rt_parked[reader] = true;
        s->pi_rt_park_accesses = qatomic_read(&s->pi_slice_accesses[owner]);
        timer_mod(s->pi_rt_park_timer,
                  qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) +
                  SGI_HUB_RT_HOLD_CAP_MS);
        cpu_interrupt(current_cpu, CPU_INTERRUPT_HALT);
        return;
    }

    hold = g_new0(SGIHubRTHold, 1);
    hold->hub = SGI_HUB(object_ref(OBJECT(s)));
    hold->slice = reader;
    hold->id = s->pi_rt_hold[reader];
    async_run_on_cpu(current_cpu, sgi_hub_rt_hold, RUN_ON_CPU_HOST_PTR(hold));
}

/*
 * The withdrawal. A processor that clears a post the partner has not read
 * takes the rendezvous away from a partner whose host thread was not running
 * across it; real processors run continuously, so on hardware the partner
 * always reads it. So the write is withheld and the processor parked until
 * the partner reads the post, and the value lands on that read (under the
 * big lock, at the access that answers it) or when the hold ends any other
 * way. The partner sees the same values in the same order it sees today; what
 * moves is when the withdrawal appears, which is exactly what parking the
 * processor one instruction earlier did. Only a write of zero over a standing
 * post qualifies. The firmware also uses these registers as progress
 * mailboxes, stepping them through non-zero codes that nothing waits on, and
 * holding those would park a processor for every code it posts.
*/
static bool sgi_hub_rt_withhold(SGIHubState *s, unsigned int arg,
                                uint64_t val)
{
    SGIHubRTHold *hold;

    /* A further write while one is withheld replaces the withheld value. */
    if (s->pi_rt_withheld_valid[arg]) {
        s->pi_rt_withheld[arg] = val;
        return true;
    }
    if (sgi_hub_current_slice(s) != (int)arg || (val & PI_RT_MASK) ||
        !s->pi_rt_compare[arg] || s->pi_rt_seen[arg] ||
        s->pi_rt_enable[0] || s->pi_rt_enable[1] ||
        s->pi_rt_hold[0] || s->pi_rt_hold[1] ||
        !tcg_enabled() || !qemu_tcg_mttcg_enabled() ||
        (arg ^ 1) >= s->cpus || !sgi_hub_slice_can_read(s, arg ^ 1)) {
        return false;
    }

    hold = g_new0(SGIHubRTHold, 1);
    hold->hub = SGI_HUB(object_ref(OBJECT(s)));
    hold->slice = arg;
    hold->id = ++s->pi_rt_hold_seq;
    s->pi_rt_withheld[arg] = val;
    s->pi_rt_withheld_valid[arg] = true;
    s->pi_rt_hold[arg] = hold->id;
    s->pi_rt_hold_kind[arg] = SGI_HUB_RT_HOLD_WITHDRAW;
    if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_HOLD)) {
        trace_sgi_hub_rt_hold(
            current_cpu->cpu_index,
            sgi_hub_rt_hold_kind_name(SGI_HUB_RT_HOLD_WITHDRAW),
            s->pi_rt_compare[arg], val & PI_RT_MASK,
            s->cpu_base + (arg ^ 1),
            qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), hold->id);
    }
    async_run_on_cpu(current_cpu, sgi_hub_rt_hold, RUN_ON_CPU_HOST_PTR(hold));
    return true;
}

/* Release every hold, and forget every post and read: a fresh start. */
static void sgi_hub_rt_hold_reset(SGIHubState *s)
{
    unsigned int n;

    for (n = 0; n < SGI_HUB_PROCESSORS; n++) {
        CPUState *cs = sgi_hub_cpu(s, n);

        if (s->pi_rt_hold[n] && cs) {
            sgi_hub_trace_kick(cs, "rt-hold-reset");
            qemu_cpu_kick(cs);
        }
        s->pi_rt_hold[n] = 0;
        s->pi_rt_parked[n] = false;
        s->pi_rt_seen[n] = false;
        s->pi_rt_writes[n] = 0;
        s->pi_rt_read_at[n] = UINT64_MAX;
        s->pi_rt_held_at[n] = UINT64_MAX;
        /* Reset writes the comparators itself, so a withheld one is moot. */
        s->pi_rt_withheld_valid[n] = false;
    }
}

static uint64_t sgi_hub_read_rt_compare(SGIHubState *s, hwaddr addr,
                                        unsigned arg)
{
    CPUState *owner = sgi_hub_cpu(s, arg);
    uint64_t value;

    /* Nobody reads a post its own processor has already taken back. */
    if (sgi_hub_current_slice(s) == (int)arg) {
        sgi_hub_rt_withdraw_now(s, arg);
    }
    value = s->pi_rt_compare[arg];

    /*
     * A progress mailbox: let the owner publish before the poll budget ends.
     */
    sgi_hub_kick_polled_peer(owner, "rt-compare-poll");
    sgi_hub_rt_mailbox_read(s, arg, value);
    return value;
}

/* Move the origin so the counter reads what was written, and keep running. */
static void sgi_hub_rt_set(SGIHubState *s, uint64_t val)
{
    int64_t origin;

    val &= PI_RT_MASK;
    origin = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
             clock_ticks_to_ns(s->rt_clk, val);
    seqlock_write_begin(&s->rt_seq);
    s->pi_rt_origin_ns = origin;
    seqlock_write_end(&s->rt_seq);
}

static void sgi_hub_rt_match(SGIHubState *s, unsigned int index)
{
    s->pi_rt_pending[index] = 1;
    if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_EXPIRE)) {
        trace_sgi_hub_rt_expire(
            s->cpu_base, sgi_hub_programmed_nasid(s), index,
            sgi_hub_rt_count(s), s->pi_rt_compare[index],
            s->pi_rt_enable[index],
            qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    sgi_hub_update_irq(s);
}

/*
 * The comparator fires when the counter reaches the compare value, never on
 * being merely past it: IRIX parks a processor's tick by writing a value
 * behind the counter and depends on the silence. The next match is the
 * modular distance forward (a whole revolution when the counter is moved
 * onto it) and is the same arithmetic as an ordinary short deadline.
*/
static void sgi_hub_rt_arm(SGIHubState *s, unsigned int index)
{
    /* An unpopulated slice has no line wired. */
    if (index >= s->cpus) {
        return;
    }
    sgi_hub_comparator_arm(s, s->rt_timer[index], s->pi_rt_compare[index],
                           false);
}

/*
 * A comparator written while the counter holds that same value matches at
 * once. IRIX 6.5.21f's set_timer_intr arms a deadline only while it is
 * ahead of the counter, re-reads the counter after the write, and pokes the
 * processor itself only when the deadline is strictly behind. A deadline one
 * count ahead can become equal before the store lands, and waiting a whole
 * revolution then loses that processor's timeouts for good.
 */
static void sgi_hub_rt_arm_written(SGIHubState *s, unsigned int index)
{
    if (index >= s->cpus) {
        return;
    }
    sgi_hub_comparator_arm(s, s->rt_timer[index], s->pi_rt_compare[index],
                           true);
}

/*
 * Completion and the sampled level, once the slot underway has finished.
 * Derived on the spot rather than delivered by a timer, because a timer
 * callback needs the big lock and firmware bit-banging this bus holds it: the
 * callback for a one-microsecond slot arrived roughly four milliseconds late
 * under eight processors, and the guest spent about two hundred more polls of
 * this register waiting for it. The guest-visible contract is the one the
 * one-wire interface requires and is unchanged; starting a slot clears
 * completion, and no read before the deadline reports it finished.
*/
static uint64_t sgi_hub_onewire_value(SGIHubState *s, unsigned arg)
{
    if (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < s->md_onewire_deadline_ns) {
        return s->md_onewire;
    }
    return s->md_onewire | MD_ONEWIRE_DONE |
           (s->onewire_level ? MD_ONEWIRE_RXDATA : 0);
}

static uint64_t sgi_hub_read_onewire(SGIHubState *s, hwaddr addr,
                                     unsigned arg)
{
    return sgi_hub_onewire_value(s, arg);
}

static void sgi_hub_rt_expire(void *opaque)
{
    SGIHubCounterLine *line = opaque;

    sgi_hub_rt_match(line->hub, line->index);
}

/*
 * The profiling comparator matches like the per-processor ones: when the
 * counter reaches it, once, with the next match a whole revolution away.
 */
static void sgi_hub_prof_arm(SGIHubState *s)
{
    sgi_hub_comparator_arm(s, s->prof_timer, s->pi_prof_compare, false);
}

static void sgi_hub_prof_expire(void *opaque)
{
    SGIHubState *s = opaque;

    s->pi_prof_pending[0] = 1;
    s->pi_prof_pending[1] = 1;
    sgi_hub_update_irq(s);
}

static uint8_t *sgi_hub_route_entry(SGIHubState *s, hwaddr addr)
{
    if ((addr & (NI_ROUTE_STRIDE - 1)) != 0) {
        return NULL;
    }
    if (addr >= HUB_NI_META_TABLE &&
        addr < HUB_NI_META_TABLE + SGI_HUB_META_ROUTES * NI_ROUTE_STRIDE) {
        return &s->ni_meta_route[(addr - HUB_NI_META_TABLE) / NI_ROUTE_STRIDE];
    }
    if (addr >= HUB_NI_LOCAL_TABLE &&
        addr < HUB_NI_LOCAL_TABLE + SGI_HUB_LOCAL_ROUTES * NI_ROUTE_STRIDE) {
        return &s->ni_local_route[(addr - HUB_NI_LOCAL_TABLE) /
                                  NI_ROUTE_STRIDE];
    }
    return NULL;
}

/* Undefined reset entries do not establish a programmed route. */
static void sgi_hub_route_written(SGIHubState *s, hwaddr addr)
{
    if (addr >= HUB_NI_LOCAL_TABLE) {
        s->ni_local_route_written |=
            1U << ((addr - HUB_NI_LOCAL_TABLE) / NI_ROUTE_STRIDE);
    } else {
        s->ni_meta_route_written |=
            1U << ((addr - HUB_NI_META_TABLE) / NI_ROUTE_STRIDE);
    }
    sgi_hub_net_originate(s);
}

bool sgi_hub_first_turn(const SGIHubState *s, uint32_t destination,
                         uint8_t *turn)
{
    unsigned int index;

    if (destination >= SGI_HUB_NET_NUMBERS) {
        return false;
    }
    if ((destination >> 4) == (sgi_hub_programmed_nasid(s) >> 4)) {
        index = destination & 0xf;
        if (!(s->ni_local_route_written & (1U << index))) {
            return false;
        }
        *turn = s->ni_local_route[index];
    } else {
        index = destination >> 4;
        if (!(s->ni_meta_route_written & (1U << index))) {
            return false;
        }
        *turn = s->ni_meta_route[index];
    }
    return true;
}

/* ---- The network port interface ---- */

/*
 * Whether this Hub's own network port has a genuinely up neighbor (a cable,
 * not down, both ends administratively enabled on this Hub's
 * side, which has no such diagnostic), and who it is.
*/
static bool sgi_hub_net_neighbor(SGIHubState *s, Object **peer_port,
                                 unsigned int *peer_index)
{
    if (!s->net_cable) {
        return false;
    }
    return sgi_net_cable_neighbor(s->net_cable, OBJECT(s), 0, peer_port,
                                  peer_index);
}

/*
 * Walk this Hub's own port hop by hop through whatever Routers its own
 * routing tables and each Router's own tables select; the same table-driven
 * path a live vector packet takes. Returns the terminal Hub if it currently
 * holds destination, else NULL. Cycle safety: a genuine routing loop still
 * terminates at SGI_NET_PORT_MAX_HOPS, the same bound a live vector obeys,
 * since every observable outcome past that bound is already refused either
 * way (see the packet's own hop cap).
*/
static SGIHubState *sgi_hub_walk(SGIHubState *s, uint32_t destination,
                                 uint64_t *vector_out)
{
    Object *peer_port;
    unsigned int peer_index;
    uint8_t turn = 0;
    unsigned int hops = 0;
    uint64_t vector = 0;

    if (!sgi_hub_net_neighbor(s, &peer_port, &peer_index)) {
        return NULL;
    }
    if (sgi_net_port_forwards(peer_port, peer_index)) {
        if (!sgi_hub_first_turn(s, destination, &turn)) {
            return NULL;
        }
    } else if (destination >= SGI_HUB_NET_NUMBERS) {
        return NULL;
    }
    while (sgi_net_port_forwards(peer_port, peer_index)) {
        SGIRouterState *router = SGI_ROUTER(peer_port);
        unsigned int arrival_port = peer_index;
        unsigned int exit_port;
        uint8_t next_turn;

        if (hops == SGI_NET_PORT_MAX_HOPS) {
            return NULL;
        }
        if (!sgi_router_route(router, arrival_port, turn, destination,
                              &exit_port, &next_turn)) {
            return NULL;
        }
        vector |= (uint64_t)exit_port << (4 * hops);
        hops++;
        if (!sgi_router_port_neighbor(router, exit_port, &peer_port,
                                      &peer_index)) {
            return NULL;
        }
        turn = next_turn;
    }
    if (sgi_hub_programmed_nasid(SGI_HUB(peer_port)) != destination) {
        return NULL;
    }
    if (vector_out) {
        *vector_out = vector;
    }
    return SGI_HUB(peer_port);
}

/*
 * The public form of the walk above, for the machine's read-only "routes"
 * diagnostic property alone: whether this Hub's own tables currently reach
 * destination, and by what vector.
*/
bool sgi_hub_route(SGIHubState *s, uint32_t destination, uint64_t *vector)
{
    return sgi_hub_walk(s, destination, vector) != NULL;
}

/*
 * This Hub's own number always answers for itself first, exactly as
 * sgi_hub_walk()'s neighbor Hub would if asked; while two Hubs both hold
 * the reset value zero, each keeps zero for itself.
*/
static SGIHubState *sgi_hub_reach(SGIHubState *s, uint32_t number)
{
    if (number < SGI_HUB_NET_NUMBERS && number == sgi_hub_programmed_nasid(s)) {
        return s;
    }
    return sgi_hub_walk(s, number, NULL);
}

static bool sgi_hub_vector_target_read(SGIHubState *target, hwaddr addr,
                                       uint64_t *value)
{
    uint8_t *route = sgi_hub_route_entry(target, addr);
    const SGIHubRegDef *reg;

    if (route) {
        *value = *route;
        return true;
    }
    reg = sgi_hub_reg_lookup(addr);
    if (reg && (reg->flags & HUB_REG_VECTOR) &&
        (reg->read || sgi_hub_reg_peekable(reg))) {
        *value = reg->read ? reg->read(target, addr, reg->arg) :
                             sgi_hub_reg_peek(target, reg);
        return true;
    }
    return false;
}

static bool sgi_hub_vector_target_write(SGIHubState *target, hwaddr addr,
                                        uint64_t value)
{
    uint8_t *route = sgi_hub_route_entry(target, addr);
    const SGIHubRegDef *reg;

    if (route) {
        *route = value & NI_ROUTE_MASK;
        sgi_hub_route_written(target, addr);
        return true;
    }
    /*
     * The pure store: a remote vector write has no local write-hook effects.
     */
    reg = sgi_hub_reg_lookup(addr);
    if (reg && (reg->flags & HUB_REG_VECTOR) && sgi_hub_reg_storable(reg)) {
        sgi_hub_reg_store(target, reg, value);
        return true;
    }
    return false;
}

/*
 * The target's half of a vector operation, delivered to whichever Hub the
 * route ends at, whether directly or after a Router forwarded it. The request
 * carries bits 19:3 of the register address; a Hub target supplies the NI
 * base. An exchange reads, and writes only over a zero.
*/
bool sgi_hub_vector_access(SGIHubState *target, SGINetPacket *access)
{
    hwaddr addr = HUB_NI_STATUS + access->addr;

    switch (access->op) {
    case SGI_NET_PACKET_READ:
        return sgi_hub_vector_target_read(target, addr, &access->value);
    case SGI_NET_PACKET_WRITE:
        return sgi_hub_vector_target_write(target, addr, access->data);
    case SGI_NET_PACKET_EXCHANGE:
        if (!sgi_hub_vector_target_read(target, addr, &access->value)) {
            return false;
        }
        if (access->value == 0) {
            return sgi_hub_vector_target_write(target, addr, access->data);
        }
        return true;
    default:
        /* A type the protocol does not define: answered, and refused. */
        return false;
    }
}

/*
 * ---- The network port interface: receive ----
 * A Hub's one network port never forwards (packet->vector arrives here only
 * ever zero; the origin's own launch code and a forwarding Router's own
 * mid-route check both refuse a nonzero vector before ever calling into a
 * Hub). A terminal Hub that declines its own register decode answers with an
 * address error: unlike a terminal Router's unmodeled gap, the Hub's
 * vector-target decode is the defined protocol behavior, so a miss is
 * confidently a refusal, not a timeout.
*/
static SGINetPacketResult sgi_hub_net_port_receive(Object *port,
                                                    unsigned int index,
                                                    SGINetPacket *packet,
                                                    Error **errp)
{
    SGIHubState *target = SGI_HUB(port);
    bool performed;

    if (target->unpowered) {
        return SGI_NET_PACKET_NONE;
    }
    performed = sgi_hub_vector_access(target, packet);
    packet->source = sgi_hub_programmed_nasid(target);
    return performed ? SGI_NET_PACKET_OK : SGI_NET_PACKET_ERROR;
}

static const char *sgi_hub_net_port_describe(Object *port, unsigned int index)
{
    return "the Hub's network port";
}

static bool sgi_hub_net_port_forwards(Object *port, unsigned int index)
{
    return false;
}

static SGINetPortLinkState sgi_hub_net_port_link_state(Object *port,
                                                        unsigned int index)
{
    SGIHubState *s = SGI_HUB(port);

    /* The port-disable diagnostic is stored, not acted on. */
    return (SGINetPortLinkState) {
        .enabled = !s->unpowered,
        .eight_bit = s->ni_diag_parms & NI_DIAG_EIGHT_BIT,
    };
}

/* The peer reset the link: settle the width again and latch the event. */
static void sgi_hub_net_port_link_reset(Object *port, unsigned int index)
{
    SGIHubState *s = SGI_HUB(port);
    Object *peer_port;
    unsigned int peer_index;

    trace_sgi_hub_ni_link_reset(s->cpu_base, s->nasid);
    sgi_hub_latch_port_error(s, NI_PORT_ERROR_LINK_RESET);
    if (sgi_hub_net_neighbor(s, &peer_port, &peer_index)) {
        sgi_hub_link_up(s, peer_port, peer_index);
    }
}

/*
 * A Hub has one port and never relays further. Hearing
 * peer_changed just re-derives this Hub's own state.
*/
static void sgi_hub_net_port_peer_changed(Object *port, unsigned int index)
{
    sgi_hub_net_changed(SGI_HUB(port));
}

static void sgi_hub_net_port_record_check_error(Object *port,
                                                 unsigned int index)
{
    sgi_hub_record_port_check_error(SGI_HUB(port));
}

/*
 * Launch a vector packet from this Hub's own port: the first hop, and the two
 * checks that belong only there: the direct Hub-to-Hub address error a
 * nonzero vector meets with no Router to carry it further, and the write-time
 * data-error charge a Hub's own diagnostic bit places on the first Router's
 * arrival port. Every hop after this one is ordinary SGI_NET_PORT forwarding
 * (hw/misc/sgi-router.c).
*/
static SGINetPacketResult sgi_hub_vector_launch(SGIHubState *s,
                                                SGINetPacket *packet)
{
    Object *peer_port;
    unsigned int peer_index;

    if (!sgi_hub_net_neighbor(s, &peer_port, &peer_index)) {
        return SGI_NET_PACKET_NONE;
    }
    if (!sgi_net_port_forwards(peer_port, peer_index)) {
        if (packet->vector != 0) {
            /*
             * The neighbor Hub is on the wire and answers, but a route past
             * it needs a Router the link does not have: the address-error
             * response, not the timeout a link with nothing on it leaves.
            */
            packet->source = sgi_hub_programmed_nasid(SGI_HUB(peer_port));
            return SGI_NET_PACKET_ERROR;
        }
    } else if (packet->op == SGI_NET_PACKET_WRITE &&
              sgi_hub_sends_data_error(s)) {
        sgi_net_port_record_check_error(peer_port, peer_index);
    }
    return sgi_net_port_receive(peer_port, peer_index, packet, &error_abort);
}

/*
 * Vector PIO: launch a packet from this Hub's own port and perform the access
 * on whatever the route ends at. A route nothing answers latches nothing and
 * lets the poll time out; the proposed response to an unobserved case, not
 * a silicon fact; a device that answers and refuses latches the address-error
 * response.
*/
static void sgi_hub_vector_execute(SGIHubState *s, uint64_t parms)
{
    hwaddr addr = parms & NI_VECTOR_ADDRESS_MASK;
    uint64_t type = parms & NI_VECTOR_TYPE_MASK;
    uint64_t response_type = type;
    SGINetPacket packet = {
        .addr = addr,
        .data = s->ni_vector_data,
        .vector = s->ni_vector,
    };
    SGINetPacketResult result;

    /* The network is serialized by BQL MMIO dispatch alone. */
    assert(bql_locked());

    switch (type) {
    case NI_VECTOR_READ:
        packet.op = SGI_NET_PACKET_READ;
        break;
    case NI_VECTOR_WRITE:
        packet.op = SGI_NET_PACKET_WRITE;
        break;
    case NI_VECTOR_EXCHANGE:
        packet.op = SGI_NET_PACKET_EXCHANGE;
        break;
    default:
        packet.op = SGI_NET_PACKET_INVALID;
        break;
    }
    result = sgi_hub_vector_launch(s, &packet);
    if (result == SGI_NET_PACKET_NONE) {
        /*
         * Refused requests must not expose a previous reply or a partial
         * path: only a fully successful walk commits either.
        */
        packet.reply_vector = 0;
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: vector launch (parms 0x%" PRIx64
                      ") reached nothing that answers\n", parms);
        return;
    }

    if (result == SGI_NET_PACKET_OK) {
        if (packet.op != SGI_NET_PACKET_WRITE) {
            s->ni_vector_read_data = packet.value;
        }
    } else {
        response_type = NI_VECTOR_ADDRESS_ERROR;
    }
    s->ni_vector_status = NI_VECTOR_VALID |
        ((uint64_t)packet.source << NI_VECTOR_TARGET_SHIFT) |
        (parms & (NI_VECTOR_PIOID_MASK | NI_VECTOR_WRITEID_MASK)) |
        (addr & NI_VECTOR_STATUS_ADDR_MASK) | response_type;
    if (trace_event_get_state_backends(TRACE_SGI_HUB_VECTOR_COMPLETE)) {
        CPUState *cpu = current_cpu;

        trace_sgi_hub_vector_complete(
            cpu ? cpu->cpu_index : -1, sgi_hub_programmed_nasid(s),
            (int)packet.source, cpu ? cpu->cc->get_pc(cpu) : 0, parms,
            s->ni_vector_data, packet.value, s->ni_vector_status,
            qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
}

/* Firmware's progress codes. NULL marks a reserved code. */
static const char *const sgi_hub_led_progress[0x61] = {
    [0x00] = "processor reset",
    [0x01] = "initializing the CPU",
    [0x02] = "testing the floating-point unit",
    [0x03] = "running the TLB test",
    [0x04] = "testing the instruction cache",
    [0x05] = "testing the data cache",
    [0x06] = "testing the secondary cache",
    [0x07] = "flushing caches",
    [0x08] = "checking the Hub's local registers",
    [0x09] = "checking the Hub's configuration",
    [0x0a] = "invalidating the instruction cache",
    [0x0b] = "invalidating the data cache",
    [0x0c] = "invalidating the secondary cache",
    [0x0d] = "early main() entry",
    [0x0e] = "preparing to raise the PROM access speed",
    [0x0f] = "PROM access speed raised",
    [0x10] = "initializing the data cache",
    [0x11] = "initializing the instruction cache",
    [0x12] = "initializing coprocessor 0",
    [0x13] = "flushing the TLB",
    [0x14] = "clearing cache tags",
    [0x15] = "UART init failed (one path)",
    [0x16] = "initializing the Hub",
    [0x17] = "UART init failed (another path)",
    [0x18] = "UART init failed, no clock detected",
    [0x19] = "Hub initialization complete",
    [0x1a] = "probing the system controller",
    [0x1b] = "probing the Junk UART",
    [0x1c] = "system-controller probe complete",
    [0x1d] = "initializing the UART",
    [0x1e] = "UART initialization complete",
    [0x1f] = "checking the Hub chip",
    [0x20] = "entering POD diagnostics",
    [0x21] = "running the POD diagnostic loop",
    [0x22] = "at the POD command prompt",
    [0x23] = "POD mode",
    [0x24] = "arbitrating for local resources",
    [0x25] = "initializing the system controller",
    [0x26] = "arbitrating for boot-master status",
    [0x27] = "elected boot master",
    [0x28] = "waiting at a synchronization barrier",
    [0x29] = "checking the primary data cache",
    [0x2a] = "setting up the boot stack",
    [0x2b] = "entering main()",
    [0x2c] = "loading the I/O-board firmware",
    [0x2d] = "checking secondary cache RAM",
    [0x2e] = "checking secondary cache tags",
    [0x2f] = "entering slave-processor mode",
    [0x30] = "jumping into the loaded firmware",
    [0x31] = "handling a non-maskable interrupt",
    [0x32] = "slave processor invalidating instruction/data caches",
    [0x33] = "slave processor invalidating the secondary cache",
    [0x34] = "writing the configuration entry",
    [0x35] = "initializing the real-time clock",
    [0x36] = "real-time clock initialization complete",
    [0x37] = "taking a hardware lock",
    [0x38] = "synchronization barrier cleared",
    [0x39] = "hardware lock acquired",
    [0x3a] = "initializing the flash PROM",
    [0x3b] = "flash PROM initialization complete",
    [0x3c] = "jumping to code running from RAM, uncached",
    [0x3d] = "running from uncached RAM, confirmed",
    [0x3e] = "jumping to code running from RAM, cached",
    [0x3f] = "running from cached RAM, confirmed",
    [0x40] = "switching the stack to RAM",
    [0x41] = "stack running from RAM, confirmed",
    [0x42] = "signalling a slave processor",
    [0x43] = "calling into a slave processor's routine",
    [0x44] = "a slave processor's routine returned",
    [0x45] = "waiting in the processor-launch loop",
    [0x46] = "processor-launch interrupt received",
    [0x47] = "calling the launched routine",
    [0x48] = "processor launch complete",
    [0x49] = "computing the UART base address",
    [0x4a] = "beginning memory/directory unit setup",
    [0x4b] = "configuring the memory/directory unit",
    [0x4c] = "starting I2C bus initialization",
    [0x4d] = "I2C bus initialization complete",
    [0x4e] = "beginning configuration-graph construction",
    [0x4f] = "discovering I/O widgets",
    [0x50] = "writing the Hub's own configuration entry",
    [0x51] = "writing a router's configuration entry",
    [0x52] = "initializing I/O devices",
    [0x53] = "locating the console device",
    [0x54] = "console device located",
    [0x55] = NULL, /* reserved (avoid-use) */
    [0x56] = "I/O device initialization complete",
    [0x57] = "the Hub's error-status registers have been saved off",
    [0x58] = "the Hub's error-status registers have been cleared",
    [0x59] = "Hub error-interrupt checking is now enabled",
    [0x5a] = "I/O widget discovery complete",
    [0x5b] = "setting up the non-maskable-interrupt path",
    [0x5c] = "testing interrupts",
    [0x5d] = "early reset of the Hub I/O section",
    [0x5e] = "the processor has exited its reset state",
    [0x5f] = "about to reset the I2C bus",
    [0x60] = "I2C bus reset complete",
};

/* Firmware's failure codes, 0x81-0xb5. */
static const char *const sgi_hub_led_failure[0xb6 - 0x81] = {
    [0x00] = "floating-point unit failed self-test", /* 0x81 */
    [0x01] = "restarting after failure", /* 0x82 */
    [0x02] = "instruction cache failed self-test", /* 0x83 */
    [0x03] = "data cache failed self-test", /* 0x84 */
    [0x04] = "secondary cache failed self-test", /* 0x85 */
    [0x05] = "processor disabled by another processor", /* 0x86 */
    [0x06] = "real-time counter is broken", /* 0x87 */
    [0x07] = "ECC error", /* 0x88 */
    [0x08] = "unexpected extended TLB miss", /* 0x89 */
    [0x09] = "unexpected user TLB miss", /* 0x8a */
    [0x0a] = "unexpected kernel TLB miss", /* 0x8b */
    [0x0b] = ("the processor took an exception outside every "
              "specifically-handled category"), /* 0x8c */
    [0x0c] = "unimplemented-instruction exception", /* 0x8d */
    [0x0d] = "the processor signaled a cache parity or ECC fault", /* 0x8e */
    [0x0e] = "the operating system requested this code", /* 0x8f */
    [0x0f] = "Hub interrupt self-test failed", /* 0x90 */
    [0x10] = "Hub local-register self-test failed", /* 0x91 */
    [0x11] = "Hub configuration self-test failed", /* 0x92 */
    [0x12] = "a node reported non-premium unexpectedly", /* 0x93 */
    [0x13] = NULL, /* 0x94: reserved (a POD re-entry via NMI was requested) */
    [0x14] = "Hub UART initialization failed", /* 0x95 */
    [0x15] = "Hub cross-processor interrupt self-test failed", /* 0x96 */
    [0x16] = ("execution fell out of the firmware's main() routine, "
              "which should never return"), /* 0x97 */
    [0x17] = "this node has no memory of its own installed", /* 0x98 */
    [0x18] = "an I2C condition that should be impossible occurred", /* 0x99 */
    /* 0x9a */
    [0x19] = "this processor is disabled by an environment variable",
    /* 0x9b */
    [0x1a] = "a data transfer into memory did not complete correctly",
    [0x1b] = "could not set the core-debug register", /* 0x9c */
    [0x1c] = "I/O widget discovery failed", /* 0x9d */
    [0x1d] = "writing the Hub's configuration entry failed", /* 0x9e */
    [0x1e] = "writing a router's configuration entry failed", /* 0x9f */
    [0x1f] = "Hub I/O interface initialization failed", /* 0xa0 */
    [0x20] = "node configuration-graph construction failed", /* 0xa1 */
    [0x21] = "router chip failed diagnostics", /* 0xa2 */
    [0x22] = "a fabric link failed diagnostics", /* 0xa3 */
    [0x23] = "Hub chip failed its built-in self-test", /* 0xa4 */
    [0x24] = "router chip failed its built-in self-test", /* 0xa5 */
    [0x25] = "waiting for a reset to complete", /* 0xa6 */
    [0x26] = "low-level fabric protocol failed after reset", /* 0xa7 */
    [0x27] = "low-level fabric protocol never came up after reset", /* 0xa8 */
    [0x28] = "no good local memory found", /* 0xa9 */
    [0x29] = NULL, /* 0xaa: reserved (avoid-use) */
    /* 0xab */
    [0x2a] = "surveying the rest of the interconnect fabric did not succeed",
    [0x2b] = "node-id calculation failed", /* 0xac */
    [0x2c] = ("computing the paths packets should take between nodes "
              "did not succeed"), /* 0xad */
    [0x2d] = ("sending the computed routing table out to the rest of "
              "the machine did not succeed"), /* 0xae */
    [0x2e] = "node-id distribution failed", /* 0xaf */
    [0x2f] = "boot master assigned no node id", /* 0xb0 */
    [0x30] = "module-id arbitration failed", /* 0xb1 */
    [0x31] = "an SN0 node mixed with an SN00 node", /* 0xb2 */
    [0x32] = "a partition-configuration error", /* 0xb3 */
    [0x33] = "an error copying mode bits", /* 0xb4 */
    [0x34] = "an error calculating the backplane frequency", /* 0xb5 */
};

/* NULL outside the enumeration; undecoded is not a fault. */
static const char *sgi_hub_led_decode(uint8_t code, bool *is_failure)
{
    *is_failure = false;
    if (code <= 0x60) {
        return sgi_hub_led_progress[code];
    }
    if (code >= 0x81 && code <= 0xb5) {
        *is_failure = true;
        return sgi_hub_led_failure[code - 0x81];
    }
    return NULL;
}

/* The per-register hooks the descriptor table names. */

static uint64_t sgi_hub_read_processor_number(SGIHubState *s, hwaddr addr,
                                              unsigned arg)
{
    /* current_cpu is thread-local, so this is sound under MTTCG. */
    if (current_cpu && current_cpu->cpu_index >= s->cpu_base &&
        current_cpu->cpu_index < s->cpu_base + s->cpus) {
        return current_cpu->cpu_index - s->cpu_base;
    }
    return 0;
}

static void sgi_hub_write_processor_number(SGIHubState *s, hwaddr addr,
                                           unsigned arg, uint64_t val,
                                           unsigned size)
{
    /* A logic-analyzer convention on real hardware, not an error. */
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " to the processor-"
                  "number register 0x%" HWADDR_PRIx " (a logic-analyzer "
                  "convention on real firmware, not modelled)\n",
                  val, addr);
}

static uint64_t sgi_hub_read_cpu_present(SGIHubState *s, hwaddr addr,
                                         unsigned arg)
{
    return s->cpus >= arg + 1;
}

static uint64_t sgi_hub_read_int_modify(SGIHubState *s, hwaddr addr,
                                        unsigned arg)
{
    /* An instruction, not a value; its state reads through the banks. */
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: read of the write-only interrupt-modify "
                  "register\n");
    return 0;
}

static void sgi_hub_write_int_modify(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    sgi_hub_int_modify(s, val);
}

static uint64_t sgi_hub_read_int_pend(SGIHubState *s, hwaddr addr,
                                      unsigned arg)
{
    if (arg == 1) {
        return sgi_hub_int_pend1_read(s);
    }
    return sgi_hub_int_pending_read(s, arg);
}

static void sgi_hub_write_read_only(SGIHubState *s, hwaddr addr,
                                    unsigned arg, uint64_t val,
                                    unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: write of 0x%" PRIx64 " to the read-only "
                  "register 0x%" HWADDR_PRIx "\n", val, addr);
}

static void sgi_hub_write_int_mask(SGIHubState *s, hwaddr addr,
                                   unsigned arg, uint64_t val,
                                   unsigned size)
{
    s->pi_int_mask[arg] = val;
    sgi_hub_update_irq(s);
}

static void sgi_hub_write_rt_count(SGIHubState *s, hwaddr addr,
                                   unsigned arg, uint64_t val,
                                   unsigned size)
{
    sgi_hub_rt_set(s, val);
    /* Moving the counter moves every deadline standing against it. */
    sgi_hub_rt_arm(s, 0);
    sgi_hub_rt_arm(s, 1);
    sgi_hub_prof_arm(s);
}

static uint64_t sgi_hub_peek_rt_count(SGIHubState *s, unsigned arg)
{
    return sgi_hub_rt_count(s);
}

static uint64_t sgi_hub_read_rt_count_reg(SGIHubState *s, hwaddr addr,
                                          unsigned arg)
{
    uint64_t value = sgi_hub_rt_count(s);

    if (trace_event_get_state_backends(TRACE_SGI_HUB_RT_COUNT_READ)) {
        CPUState *cpu = current_cpu;

        trace_sgi_hub_rt_count_read(
            cpu ? cpu->cpu_index : -1, s->cpu_base,
            sgi_hub_programmed_nasid(s), cpu ? cpu->cc->get_pc(cpu) : 0,
            value, qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    return value;
}

static void sgi_hub_write_rt_compare(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    /* Anyone else's write orders after the owner's withheld withdrawal. */
    if (sgi_hub_current_slice(s) != (int)arg) {
        sgi_hub_rt_withdraw_now(s, arg);
    }
    if (sgi_hub_rt_withhold(s, arg, val)) {
        return;
    }
    sgi_hub_rt_compare_apply(s, arg, val);
}

static void sgi_hub_write_rt_pending(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    /* The handler acknowledges by writing zero, which drops the line. */
    s->pi_rt_pending[arg] = val & 1;
    sgi_hub_update_irq(s);
}

static void sgi_hub_write_rt_enable(SGIHubState *s, hwaddr addr,
                                    unsigned arg, uint64_t val,
                                    unsigned size)
{
    s->pi_rt_enable[arg] = val & 1;
    sgi_hub_update_irq(s);
}

static void sgi_hub_write_prof_compare(SGIHubState *s, hwaddr addr,
                                       unsigned arg, uint64_t val,
                                       unsigned size)
{
    s->pi_prof_compare = val & PI_RT_MASK;
    /* Equal to the counter matches at once, as for the comparators above. */
    sgi_hub_comparator_arm(s, s->prof_timer, s->pi_prof_compare, true);
}

static void sgi_hub_write_prof_pending(SGIHubState *s, hwaddr addr,
                                       unsigned arg, uint64_t val,
                                       unsigned size)
{
    /* As for the per-processor comparators, writing zero acknowledges. */
    s->pi_prof_pending[arg] = val & 1;
    sgi_hub_update_irq(s);
}

static void sgi_hub_write_prof_enable(SGIHubState *s, hwaddr addr,
                                      unsigned arg, uint64_t val,
                                      unsigned size)
{
    s->pi_prof_enable[arg] = val & 1;
    sgi_hub_update_irq(s);
}

static uint64_t sgi_hub_peek_zero(SGIHubState *s, unsigned arg)
{
    return 0;
}

/*
 * IRIX's zero store there selects doubleword credits, the one mode the
 * model counts, so it is taken. What any other value does, and what the
 * register reads, is not established.
 */
static void sgi_hub_write_gfx_credit_mode(SGIHubState *s, hwaddr addr,
                                          unsigned arg, uint64_t val,
                                          unsigned size)
{
    if (val) {
        qemu_log_mask(LOG_UNIMP, "sgi-hub: write of 0x%" PRIx64 " to the "
                      "graphics credit mode at 0x%" HWADDR_PRIx
                      " (only doubleword mode is modelled)\n", val, addr);
    }
}

/* The graphics block's registers, numbered from 0x300 in doublewords. */
static uint64_t sgi_hub_peek_gfx(SGIHubState *s, unsigned arg)
{
    return sgi_pi_gfx_read(&s->pi_gfx, arg);
}

static void sgi_hub_store_gfx(SGIHubState *s, unsigned arg, uint64_t val)
{
    sgi_pi_gfx_write(&s->pi_gfx, arg, val);
}

static uint64_t sgi_hub_read_zero(SGIHubState *s, hwaddr addr, unsigned arg)
{
    return 0;
}

/*
 * The protection override takes the "SGIrules" password to unlock the
 * protection registers. Nothing here enforces protection, so there is
 * nothing to unlock and the write is accepted as is.
 */
static void sgi_hub_write_access_override(SGIHubState *s, hwaddr addr,
                                          unsigned arg, uint64_t val,
                                          unsigned size)
{
}

/*
 * The miscellaneous enable register reads zero here. Bit 12 is a
 * write-only action that clears the precise-error latch, which this
 * model does not have. Bits 0, 4 and 8 say
 * that widget 0, BTE 0 or BTE 1 shut down after an error (Linux
 * hubio.h); IRIX reads and tests them in its I/O error handlers and
 * writes ones back after handling a BTE error. Nothing here ever shuts
 * down, so they read clear and a write has nothing to clear.
 */
static void sgi_hub_write_misc_enable(SGIHubState *s, hwaddr addr,
                                      unsigned arg, uint64_t val,
                                      unsigned size)
{
    if (val & IO_MISC_PRECISE_CLEAR) {
        qemu_log_mask(LOG_UNIMP, "sgi-hub: precise-error latch clear at "
                      "0x%" HWADDR_PRIx " (no such latch is modelled)\n",
                      addr);
    }
    if (val & IO_MISC_SHUTDOWN_MASK) {
        qemu_log_mask(LOG_UNIMP, "sgi-hub: shutdown-on-error bits 0x%"
                      PRIx64 " written at 0x%" HWADDR_PRIx " (no unit "
                      "here shuts down)\n",
                      val & IO_MISC_SHUTDOWN_MASK, addr);
    }
}

static void sgi_hub_write_err_pending(SGIHubState *s, hwaddr addr,
                                      unsigned arg, uint64_t val,
                                      unsigned size)
{
    /* Write-one-to-clear has no effect while no error source can set it. */
}

static uint64_t sgi_hub_read_err_status_clear(SGIHubState *s, hwaddr addr,
                                              unsigned arg)
{
    uint64_t value = s->pi_err_status0[arg];

    s->pi_err_status0[arg] = 0;
    return value;
}

/*
 * Either clearing alias retires the processor's whole record. IRIX never
 * stores to the status 0 alias: it clears through status 1, both in its
 * per-Hub error setup and after taking a valid status 0 record from its
 * error-stack walker, which then asks again and stops only when status 0
 * reads not valid. Status 0 has to fall for that walk to end.
*/
static void sgi_hub_write_err_status_clear(SGIHubState *s, hwaddr addr,
                                           unsigned arg, uint64_t val,
                                           unsigned size)
{
    /*
     * Only a full-width zero store clears, the same conservative choice the
     * 32-bit read path makes for an unobserved access.
    */
    if (size == 8 && val == 0) {
        s->pi_err_status0[arg] = 0;
    }
}

static void sgi_hub_write_timedout(SGIHubState *s, hwaddr addr,
                                   unsigned arg, uint64_t val,
                                   unsigned size)
{
    /* Nothing timed out for a write to clear. */
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " to processor-interface "
                  "timed-out-buffer register 0x%" HWADDR_PRIx
                  " (no buffer timed out here for a write to clear)\n",
                  val, addr);
}

static uint64_t sgi_hub_read_widget_id(SGIHubState *s, hwaddr addr,
                                       unsigned arg)
{
    return ((uint64_t)s->widget_revision << IO_WIDGET_ID_REVISION_SHIFT) |
           IO_WIDGET_ID_PART |
           ((uint64_t)s->manufacturer << IO_WIDGET_ID_MFG_SHIFT) |
           IO_WIDGET_ID_ONE;
}

static void sgi_hub_write_widget_id(SGIHubState *s, hwaddr addr,
                                    unsigned arg, uint64_t val,
                                    unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: write of 0x%" PRIx64 " to the read-only widget "
                  "register 0x%" HWADDR_PRIx "\n", val, addr);
}

static uint64_t sgi_hub_read_widget_status(SGIHubState *s, hwaddr addr,
                                           unsigned arg)
{
    /* No errors, retries or outstanding requests here; bit 4 is undefined. */
    return 0;
}

static void sgi_hub_write_widget_status(SGIHubState *s, hwaddr addr,
                                        unsigned arg, uint64_t val,
                                        unsigned size)
{
    /* Firmware clears this at power-on; nothing here ever sets it. */
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " to the widget status "
                  "register 0x%" HWADDR_PRIx " (firmware clears this at "
                  "power-on; nothing here ever sets it)\n", val, addr);
}

static void sgi_hub_store_io_scratch(SGIHubState *s, unsigned arg,
                                     uint64_t val)
{
    s->io_scratch[arg] = val & IO_SCRATCH_MASK;
    sgi_hub_rt_alive_update(s);
}

static void sgi_hub_return_gfx_credits(Object *obj, unsigned int widget,
                                       uint32_t credits);

/* Rewriting a valid entry first settles what its widget still owes. */
static void sgi_hub_store_gfx_init(SGIHubState *s, unsigned arg, uint64_t val)
{
    uint32_t old = s->io_gfx_init[arg];
    unsigned int widget = old & 0xf;
    uint32_t owed = s->gfx_owed[widget];

    val &= IO_GFX_INIT_MASK;
    if ((old & IO_GFX_INIT_VALID) && owed && old != val) {
        trace_sgi_hub_gfx_settle(arg, widget, owed);
        s->gfx_owed[widget] = 0;
        sgi_hub_return_gfx_credits(OBJECT(s), widget, owed);
    }
    s->io_gfx_init[arg] = val;
}

static void sgi_hub_store_widget_control(SGIHubState *s, unsigned arg,
                                         uint64_t val)
{
    s->io_widget_control = (s->io_widget_control &
                            ~IO_WIDGET_CONTROL_WRITABLE) |
                           (val & IO_WIDGET_CONTROL_WRITABLE);
}

static void sgi_hub_store_link_status(SGIHubState *s, unsigned arg,
                                      uint64_t val)
{
    s->io_link_status = (s->io_link_status & ~IO_LINK_WRITABLE) |
                        (val & IO_LINK_WRITABLE);
}

/*
 * A write with the warm-reset bit set sends a warm reset down the XIO
 * link, each time, and the bit reads zero: a one-shot. The stock PROM
 * 6.156 writes the bit set from its reset vector, and later, bringing
 * each node's link up, sets the link-enable bit, 10, with a
 * read-modify-write of this register (its routine at 0x1fc453a8); a bit
 * that read back set would send a second warm reset there, resetting the
 * Crossbow and the BaseIO Bridge under whichever node was already using
 * them, and a four-node Origin 2000 run that stored the bit hung loading
 * the BaseIO PROM. On its direct-Bridge path the PROM writes the bit set
 * twice, 10 ms apart, from a saved value, and never clear. That the bit
 * sends the warm-reset pattern is inferred from its name (Linux hubio.h,
 * ILCSR_WARM_RESET) and from the Crossbow specification's account of what
 * arrives; that it reads zero is inferred from the PROM's read-modify-
 * write, the same one-shot the Crossbow's own link reset bit is.
 */
static void sgi_hub_write_link_status(SGIHubState *s, hwaddr addr,
                                      unsigned arg, uint64_t val,
                                      unsigned size)
{
    sgi_hub_store_link_status(s, arg, val);
    if (!(val & IO_LINK_WARM_RESET)) {
        return;
    }
    if (!s->ii_reset_out) {
        qemu_log_mask(LOG_UNIMP, "sgi-hub: warm reset with nothing at the "
                      "far end of the XIO link to receive it\n");
        return;
    }
    qemu_irq_pulse(s->ii_reset_out);
}

/*
 * The crossbar's per-link reset, arriving on the XIO link.
 *
 * The published Crossbow specification establishes three effects at this
 * end and no others: the link-layer transmit buffer is cleared, link-layer
 * protocol state is reset, and width negotiation restarts. This model
 * represents none of the three, so the pulse changes nothing and says so
 * rather than substituting an effect on state the evidence does not reach.
 *
 * There is no transmit buffer to empty, because every XIO access
 * this model makes completes before it returns and nothing is ever queued
 * on the link. There is no link-layer protocol state either -- no running
 * sequence numbers, retry counters or credits -- and the link log's two counts
 * are served as zero from a link that commits none. The one field that
 * would show renegotiation is the link state, and it cannot move: no
 * reviewed source gives the value it reads while negotiation runs, and
 * none gives the predicate that ends negotiation, so both the transient
 * code and the return from it would be invented.
 *
 * Nothing else in the link register moves. The maximum burst and retry
 * counts, the null-packet timeout, the link-enable bit firmware operates
 * for itself and the warm-reset trigger are programmed configuration,
 * which is neither the transmit buffer nor protocol state. The contract's
 * one datum about a link-layer control across this reset says retained:
 * Crossbow's own force-eight-bit control survives the pulse so software
 * can pick a mode before negotiation restarts. Unsetting the link-enable
 * bit would be the most expensive guess available, because a Hub that
 * reports its XIO link down loses the machine quietly.
 *
 * The wider I/O interface is not in this at all. Every non-link-layer Hub
 * reset effect is open.
 */
static void sgi_hub_link_reset(void *opaque, int line, int level)
{
    if (!level) {
        return;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: inbound link reset; nothing this model holds "
                  "changes. No transmit buffer is queued and no link-layer "
                  "protocol state is represented, and the link state cannot "
                  "show renegotiation: no reviewed source gives its value "
                  "while negotiation runs or the predicate that ends it\n");
}

static void sgi_hub_write_error_clear(SGIHubState *s, hwaddr addr,
                                      unsigned arg, uint64_t val,
                                      unsigned size)
{
    unsigned int n;

    /* Each bit clears a latch; only the engines' error bits exist here. */
    for (n = 0; n < SGI_HUB_BTES; n++) {
        if (val & IO_ERROR_CLEAR_BTE(n)) {
            s->bte_length[n] &= ~BTE_LENGTH_ERROR;
        }
    }
    if (val & ~(IO_ERROR_CLEAR_BTE(0) | IO_ERROR_CLEAR_BTE(1))) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: write of 0x%" PRIx64 " to the error "
                      "clear register 0x%" HWADDR_PRIx " (only the two "
                      "block-transfer-engine latches exist here)\n",
                      val, addr);
    }
}

static uint64_t sgi_hub_read_ioq(SGIHubState *s, hwaddr addr, unsigned arg)
{
    /*
     * Nothing in flight, queued or valid; the deallocation polls need zero.
     */
    return 0;
}

static void sgi_hub_write_ioq(SGIHubState *s, hwaddr addr,
                              unsigned arg, uint64_t val, unsigned size)
{
    /*
     * Nothing outstanding: the free completes at once, the bit reads clear.
     */
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " to I/O-queue register "
                  "0x%" HWADDR_PRIx
                  " (no outstanding entry to free; completes at once)\n",
                  val, addr);
}

/*
 * The link log accretes XIO LLP errors (check-bit counts in bits
 * 31:16, sequence-number counts in 15:0) and the emulated link commits
 * none, so the counts hold their reset zero. The 6.5.30 kernel's periodic
 * hub-statistics capture reads the log about once a second and feeds the
 * counts to a rate evaluation, so the value is an input to a decision: never
 * serve an error the link did not commit.
*/
static uint64_t sgi_hub_read_llp_log(SGIHubState *s, hwaddr addr,
                                     unsigned arg)
{
    return 0;
}

static void sgi_hub_write_llp_log(SGIHubState *s, hwaddr addr,
                                  unsigned arg, uint64_t val, unsigned size)
{
    /*
     * The documented idiom is read-then-write-zero to close a sampling
     * interval; clearing zero counts is complete at once. What a nonzero
     * write does to the real counters is unverified, so it is discarded
     * rather than invented.
    */
}

static uint64_t sgi_hub_read_slot_id(SGIHubState *s, hwaddr addr,
                                     unsigned arg)
{
    uint64_t value = MD_SLOT_FLASH_READY | MD_SLOT_XJMP_ID |
                     (s->slave_module ? 0 : MD_SLOT_MASTER_MODULE);

    if (s->slot_bits != SGI_HUB_SLOT_BITS_UNDRIVEN) {
        value = (value & ~MD_SLOT_ID_MASK) | (s->slot_bits & MD_SLOT_ID_MASK);
    }
    return value;
}

static void sgi_hub_write_dimm_init(SGIHubState *s, hwaddr addr,
                                    unsigned arg, uint64_t val,
                                    unsigned size)
{
    /* Firmware's per-DIMM scan; write-only, with no functional signature. */
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " to the DIMM mode "
                  "initialisation register 0x%" HWADDR_PRIx " (write-"
                  "only; no functional signature on this model)\n",
                  val, addr);
}

static void sgi_hub_write_onewire(SGIHubState *s, hwaddr addr,
                                  unsigned arg, uint64_t val,
                                  unsigned size)
{
    /*
     * Programs the timing and starts a slot. Starting clears completion. The
     * bus answers inside the write, but this master reports the answer only
     * from the slot's own deadline; see sgi_hub_onewire_value().
    */
    s->md_onewire = val & MD_ONEWIRE_WRITABLE;
    s->onewire_level = sgi_onewire_slot_wired(
        s->onewire_bus, s->midplane_bus,
        (val & MD_ONEWIRE_PULSE) >> MD_ONEWIRE_PULSE_SHIFT,
        (val & MD_ONEWIRE_SAMPLE) >> MD_ONEWIRE_SAMPLE_SHIFT);
    s->md_onewire_deadline_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                                MD_ONEWIRE_SLOT_NS;
}

static void sgi_hub_write_indicator(SGIHubState *s, hwaddr addr,
                                    unsigned arg, uint64_t val,
                                    unsigned size)
{
    /* Write-only; every write is traced, decoded or flagged undecoded. */
    uint8_t code = val & 0xff;
    bool is_failure = false;
    const char *meaning = sgi_hub_led_decode(code, &is_failure);

    if (meaning) {
        trace_sgi_hub_led(arg, code, is_failure ? "FAILURE" : "progress",
                          meaning);
    } else {
        trace_sgi_hub_led(arg, code, "undecoded",
                          "not one of real firmware's progress or "
                          "failure codes -- may be a guest OS write "
                          "or the firmware's character-wait flash");
    }
}

static void sgi_hub_store_ni_status(SGIHubState *s, unsigned arg,
                                    uint64_t val)
{
    /*
     * Node and region size are firmware's; link state and identity are not.
     */
    s->ni_status = (s->ni_status & ~NI_STATUS_WRITABLE) |
                   (val & NI_STATUS_WRITABLE);
    /* The programmed number moved: the fabric re-derives every map. */
    sgi_hub_report_number(s);
}

static void sgi_hub_store_pi_calias_size(SGIHubState *s, unsigned arg,
                                         uint64_t val)
{
    s->pi_calias_size = val & PI_CALIAS_SIZE_MASK;
    /* The size moved: the nameless low windows resize with it. */
    sgi_hub_calias_update(s);
}

/*
 * The port reset register. Bit 0 restarts the machine (the output
 * "machine-restart" carries it to the machine, which stops every processor
 * and cold-starts every powered module together, from the main loop). Bit 1
 * resets the link, and a restart supersedes it. Bit 7 alone is unknown on
 * hardware and no software does it: it is logged and does nothing. Software
 * that resets the machine writes bits 7 and 0 together.
 */
static void sgi_hub_write_port_reset(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    if ((val & NI_PORT_RESET_WARM) && !(val & NI_PORT_RESET_LOCAL)) {
        qemu_log_mask(LOG_UNIMP, "sgi-hub: port reset bit 7 without bit 0 "
                      "is not implemented\n");
    }
    if (val & NI_PORT_RESET_LOCAL) {
        qemu_irq_pulse(s->machine_restart_irq);
    } else if (val & NI_PORT_RESET_LINK) {
        sgi_hub_ni_link_reset(s);
    }
}

/*
 * A write to the Hub's non-maskable interrupt trigger for a processor, or
 * its soft reset trigger for both, is the trigger and its value is dropped.
 * The processor takes the entry on its own thread (the machine wires the
 * lines).
 */
static void sgi_hub_write_cpu_nmi(SGIHubState *s, hwaddr addr, unsigned arg,
                                  uint64_t val, unsigned size)
{
    if (arg < s->cpus) {
        qemu_irq_pulse(s->nmi_irq[arg]);
    }
}

static void sgi_hub_write_soft_reset(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    unsigned int cpu;

    for (cpu = 0; cpu < s->cpus; cpu++) {
        if (s->pi_cpu_enable[cpu]) {
            qemu_irq_pulse(s->soft_reset_irq[cpu]);
        }
    }
}

static void sgi_hub_store_io_prot_ovrrd(SGIHubState *s, unsigned arg,
                                        uint64_t val)
{
    /*
     * The password unlock is a no-op on a model that never enforces the
     * protection; a non-password write's effect is unstated. Neither stores
     * anything.
    */
    if (val != NI_PROT_OVRRD_PASSWORD) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: write of 0x%" PRIx64 " to the protection "
                      "override register (not the password; effect "
                      "unstated)\n", val);
    }
}

static void sgi_hub_store_ni_port_error(SGIHubState *s, unsigned arg,
                                        uint64_t val)
{
    s->ni_port_error &= ~(val & NI_PORT_ERROR_MASK);
}

static uint64_t sgi_hub_read_ni_port_error_clear(SGIHubState *s, hwaddr addr,
                                                 unsigned arg)
{
    uint64_t value = s->ni_port_error;

    s->ni_port_error = 0;
    return value;
}

static void sgi_hub_write_ni_scratch(SGIHubState *s, hwaddr addr,
                                     unsigned arg, uint64_t val,
                                     unsigned size)
{
    trace_sgi_hub_ni_scratch_write(s->cpu_base, s->nasid, arg, val);
    s->ni_scratch[arg] = val;
    sgi_hub_kick_remote_scratch_node(s);
}

static void sgi_hub_write_vector_parms(SGIHubState *s, hwaddr addr,
                                       unsigned arg, uint64_t val,
                                       unsigned size)
{
    sgi_hub_vector_execute(s, val);
}

static void sgi_hub_write_vector_status(SGIHubState *s, hwaddr addr,
                                        unsigned arg, uint64_t val,
                                        unsigned size)
{
    if (val == 0) {
        s->ni_vector_status = 0;
    }
}

static uint64_t sgi_hub_read_vector_clear(SGIHubState *s, hwaddr addr,
                                          unsigned arg)
{
    s->ni_vector_status = 0;
    return 0;
}

static void sgi_hub_write_vector_clear(SGIHubState *s, hwaddr addr,
                                       unsigned arg, uint64_t val,
                                       unsigned size)
{
    s->ni_vector_status = 0;
}

/* The register map, one row per decoded doubleword, in address order. */
static const SGIHubRegDef sgi_hub_registers[] = {
    { .offset = HUB_PI_REGION_PRESENT,
      .field = offsetof(SGIHubState, pi_region_present), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = ~0ULL },
    { .offset = HUB_PI_PROCESSOR_NUMBER,
      .flags = HUB_REG_TRACE_COORD,
      .read = sgi_hub_read_processor_number,
      .write = sgi_hub_write_processor_number },
    { .offset = HUB_PI_CALIAS_SIZE,
      .field = offsetof(SGIHubState, pi_calias_size), .width = 4,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .store = sgi_hub_store_pi_calias_size },
    { .offset = HUB_PI_CPU_PRESENT_A, .arg = 0,
      .flags = HUB_REG_TRACE_COORD,
      .read = sgi_hub_read_cpu_present },
    { .offset = HUB_PI_CPU_PRESENT_B, .arg = 1,
      .flags = HUB_REG_TRACE_COORD,
      .read = sgi_hub_read_cpu_present },
    { .offset = HUB_PI_CPU_ENABLE_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_cpu_enable[0]), .width = 1,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_WRITE | HUB_REG_TRACE_COORD,
      .write = sgi_hub_write_cpu_enable },
    { .offset = HUB_PI_CPU_ENABLE_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_cpu_enable[1]), .width = 1,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_WRITE | HUB_REG_TRACE_COORD,
      .write = sgi_hub_write_cpu_enable },
    { .offset = HUB_PI_NMI_A, .arg = 0, .write = sgi_hub_write_cpu_nmi },
    { .offset = HUB_PI_NMI_B, .arg = 1, .write = sgi_hub_write_cpu_nmi },
    { .offset = HUB_PI_SOFT_RESET, .write = sgi_hub_write_soft_reset },
    { .offset = HUB_PI_INT_MODIFY,
      .flags = HUB_REG_TRACE_WRITE | HUB_REG_TRACE_COORD,
      .read = sgi_hub_read_int_modify, .write = sgi_hub_write_int_modify },
    { .offset = HUB_PI_INT_PEND0, .arg = 0,
      .flags = HUB_REG_TRACE_READ | HUB_REG_TRACE_COORD |
               HUB_REG_TRACE_PENDING,
      .read = sgi_hub_read_int_pend, .write = sgi_hub_write_read_only },
    { .offset = HUB_PI_INT_PEND1, .arg = 1,
      .flags = HUB_REG_TRACE_READ | HUB_REG_TRACE_COORD |
               HUB_REG_TRACE_PENDING,
      .read = sgi_hub_read_int_pend, .write = sgi_hub_write_read_only },
    { .offset = HUB_PI_INT_MASK0_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_int_mask[0]), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .write = sgi_hub_write_int_mask },
    { .offset = HUB_PI_INT_MASK1_A, .arg = 1,
      .field = offsetof(SGIHubState, pi_int_mask[1]), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .write = sgi_hub_write_int_mask },
    { .offset = HUB_PI_INT_MASK0_B, .arg = 2,
      .field = offsetof(SGIHubState, pi_int_mask[2]), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .write = sgi_hub_write_int_mask },
    { .offset = HUB_PI_INT_MASK1_B, .arg = 3,
      .field = offsetof(SGIHubState, pi_int_mask[3]), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .write = sgi_hub_write_int_mask },
    { .offset = HUB_PI_RT_COMPARE_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_rt_compare[0]), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE,
      .read = sgi_hub_read_rt_compare, .write = sgi_hub_write_rt_compare },
    { .offset = HUB_PI_RT_COMPARE_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_rt_compare[1]), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE,
      .read = sgi_hub_read_rt_compare, .write = sgi_hub_write_rt_compare },
    { .offset = HUB_PI_PROF_COMPARE,
      .field = offsetof(SGIHubState, pi_prof_compare), .width = 8,
      .flags = HUB_REG_DIAG, .write = sgi_hub_write_prof_compare },
    { .offset = HUB_PI_RT_PENDING_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_rt_pending[0]), .width = 1,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE,
      .write = sgi_hub_write_rt_pending },
    { .offset = HUB_PI_RT_PENDING_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_rt_pending[1]), .width = 1,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE,
      .write = sgi_hub_write_rt_pending },
    { .offset = HUB_PI_PROF_PENDING_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_prof_pending[0]), .width = 1,
      .flags = HUB_REG_DIAG, .write = sgi_hub_write_prof_pending },
    { .offset = HUB_PI_PROF_PENDING_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_prof_pending[1]), .width = 1,
      .flags = HUB_REG_DIAG, .write = sgi_hub_write_prof_pending },
    { .offset = HUB_PI_RT_ENABLE_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_rt_enable[0]), .width = 1,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_WRITE,
      .write = sgi_hub_write_rt_enable },
    { .offset = HUB_PI_RT_ENABLE_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_rt_enable[1]), .width = 1,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_WRITE,
      .write = sgi_hub_write_rt_enable },
    { .offset = HUB_PI_PROF_ENABLE_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_prof_enable[0]), .width = 1,
      .flags = HUB_REG_DIAG, .write = sgi_hub_write_prof_enable },
    { .offset = HUB_PI_PROF_ENABLE_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_prof_enable[1]), .width = 1,
      .flags = HUB_REG_DIAG, .write = sgi_hub_write_prof_enable },
    { .offset = HUB_PI_RT_LOCAL_CTRL,
      .field = offsetof(SGIHubState, pi_rt_local_ctrl), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG,
      .wmask = PI_RT_LOCAL_CTRL_MASK },
    { .offset = HUB_PI_GFX_REG(0), .arg = 0,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(1), .arg = 1,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(2), .arg = 2,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(3), .arg = 3,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(4), .arg = 4,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(5), .arg = 5,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(6), .arg = 6,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(7), .arg = 7,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(8), .arg = 8,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_GFX_REG(9), .arg = 9,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_gfx, .store = sgi_hub_store_gfx },
    { .offset = HUB_PI_ERR_PENDING,
      .flags = HUB_REG_DIAG,
      .peek = sgi_hub_peek_zero, .write = sgi_hub_write_err_pending },
    { .offset = HUB_PI_ERR_MASK_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_err_mask[0]), .width = 4,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = PI_ERR_MASK },
    { .offset = HUB_PI_ERR_MASK_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_err_mask[1]), .width = 4,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = PI_ERR_MASK },
    { .offset = HUB_PI_ERR_SPOOL_A, .arg = 0,
      .field = offsetof(SGIHubState, pi_err_spool[0]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = PI_ERR_SPOOL_MASK },
    { .offset = HUB_PI_ERR_SPOOL_B, .arg = 1,
      .field = offsetof(SGIHubState, pi_err_spool[1]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = PI_ERR_SPOOL_MASK },
    { .offset = HUB_PI_ERR_SPOOL_SIZE,
      .field = offsetof(SGIHubState, pi_err_spool_size), .width = 1,
      .flags = HUB_REG_STORE | HUB_REG_DIAG,
      .wmask = PI_ERR_SPOOL_SIZE_MASK },
    /*
     * Error status and its read-to-clear aliases; only the first doubleword
     * of each record is modelled, and the aliases clear on full width only.
     * Status 1 reads zero, but a zero store to its alias ends the record.
    */
    { .offset = HUB_PI_ERR_STATUS_BASE, .arg = 0,
      .field = offsetof(SGIHubState, pi_err_status0[0]), .width = 8 },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x08, .arg = 0,
      .field = offsetof(SGIHubState, pi_err_status0[0]), .width = 8,
      .flags = HUB_REG_READ_CLEARS,
      .read = sgi_hub_read_err_status_clear,
      .write = sgi_hub_write_err_status_clear },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x10,
      .read = sgi_hub_read_zero },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x18, .arg = 0,
      .read = sgi_hub_read_zero,
      .write = sgi_hub_write_err_status_clear },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x20, .arg = 1,
      .field = offsetof(SGIHubState, pi_err_status0[1]), .width = 8 },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x28, .arg = 1,
      .field = offsetof(SGIHubState, pi_err_status0[1]), .width = 8,
      .flags = HUB_REG_READ_CLEARS,
      .read = sgi_hub_read_err_status_clear,
      .write = sgi_hub_write_err_status_clear },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x30,
      .read = sgi_hub_read_zero },
    { .offset = HUB_PI_ERR_STATUS_BASE + 0x38, .arg = 1,
      .read = sgi_hub_read_zero,
      .write = sgi_hub_write_err_status_clear },
    /* No processor-interface request buffer times out on this model. */
    { .offset = HUB_PI_TIMEDOUT_BUF_A,
      .read = sgi_hub_read_zero, .write = sgi_hub_write_timedout },
    { .offset = HUB_PI_TIMEDOUT_BUF_B,
      .read = sgi_hub_read_zero, .write = sgi_hub_write_timedout },
    { .offset = HUB_PI_GFX_CREDIT_MODE,
      .write = sgi_hub_write_gfx_credit_mode },
    { .offset = HUB_PI_RT_COUNT,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_WRITE,
      .read = sgi_hub_read_rt_count_reg, .peek = sgi_hub_peek_rt_count,
      .write = sgi_hub_write_rt_count },
    { .offset = HUB_MD_CONFIG,
      .field = offsetof(SGIHubState, md_config), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .wmask = MD_CONFIG_MASK },
    { .offset = HUB_MD_MEM_DIMM_INIT, .write = sgi_hub_write_dimm_init },
    { .offset = HUB_MD_DIR_DIMM_INIT, .write = sgi_hub_write_dimm_init },
    { .offset = HUB_MD_ONEWIRE,
      .field = offsetof(SGIHubState, md_onewire), .width = 8,
      .flags = HUB_REG_DIAG, .read = sgi_hub_read_onewire,
      .peek = sgi_hub_onewire_value, .write = sgi_hub_write_onewire },
    /* Never counts. The IP27 PROM passes boot status from A to B in 2-5. */
#define HUB_MD_PERF_CNT_ROW(n) \
    { .offset = HUB_MD_PERF_CNT0 + 8 * (n), \
      .field = offsetof(SGIHubState, md_perf_cnt[n]), .width = 8, \
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_COORD, \
      .wmask = MD_PERF_CNT_MASK }
    HUB_MD_PERF_CNT_ROW(0), HUB_MD_PERF_CNT_ROW(1), HUB_MD_PERF_CNT_ROW(2),
    HUB_MD_PERF_CNT_ROW(3), HUB_MD_PERF_CNT_ROW(4), HUB_MD_PERF_CNT_ROW(5),
#undef HUB_MD_PERF_CNT_ROW
    { .offset = HUB_MD_SLOT_ID_USTAT, .read = sgi_hub_read_slot_id },
    { .offset = HUB_MD_INDICATOR_0, .arg = 0,
      .write = sgi_hub_write_indicator },
    { .offset = HUB_MD_INDICATOR_1, .arg = 1,
      .write = sgi_hub_write_indicator },
    { .offset = HUB_MD_SN00_INDICATOR_0, .arg = 0,
      .write = sgi_hub_write_indicator },
    { .offset = HUB_MD_SN00_INDICATOR_1, .arg = 1,
      .write = sgi_hub_write_indicator },
    { .offset = HUB_IO_WIDGET_ID,
      .read = sgi_hub_read_widget_id, .write = sgi_hub_write_widget_id },
    { .offset = HUB_IO_WIDGET_STATUS,
      .read = sgi_hub_read_widget_status,
      .write = sgi_hub_write_widget_status },
    { .offset = HUB_IO_WIDGET_CONTROL,
      .field = offsetof(SGIHubState, io_widget_control), .width = 8,
      .flags = HUB_REG_DIAG, .store = sgi_hub_store_widget_control },
    { .offset = HUB_IO_LOCAL_ACCESS,
      .field = offsetof(SGIHubState, io_local_access), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = ~0ULL },
    /* The protection password is a write with no stored value. */
    { .offset = HUB_IO_ACCESS_OVERRIDE, .read = sgi_hub_read_zero,
      .write = sgi_hub_write_access_override },
    { .offset = HUB_IO_OUTBOUND_ACCESS,
      .field = offsetof(SGIHubState, io_outbound_access), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = IO_WIDGET_ACCESS_MASK },
    { .offset = HUB_IO_INBOUND_ACCESS,
      .field = offsetof(SGIHubState, io_inbound_access), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = IO_WIDGET_ACCESS_MASK },
    { .offset = HUB_IO_DEVICE_ERR_MASK,
      .field = offsetof(SGIHubState, io_device_error_mask), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = ~0ULL },
    { .offset = HUB_IO_LINK_STATUS,
      .field = offsetof(SGIHubState, io_link_status), .width = 8,
      .flags = HUB_REG_DIAG, .store = sgi_hub_store_link_status,
      .write = sgi_hub_write_link_status },
    { .offset = HUB_IO_LLP_LOG,
      .read = sgi_hub_read_llp_log, .write = sgi_hub_write_llp_log },
    { .offset = HUB_IO_INT_DEST,
      .field = offsetof(SGIHubState, io_int_dest), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = IO_INT_DEST_MASK },
    { .offset = HUB_IO_GFX_INIT_0, .arg = 0,
      .field = offsetof(SGIHubState, io_gfx_init[0]), .width = 4,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = IO_GFX_INIT_MASK,
      .store = sgi_hub_store_gfx_init },
    { .offset = HUB_IO_GFX_INIT_1, .arg = 1,
      .field = offsetof(SGIHubState, io_gfx_init[1]), .width = 4,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = IO_GFX_INIT_MASK,
      .store = sgi_hub_store_gfx_init },
    { .offset = HUB_IO_SCRATCH_0, .arg = 0,
      .field = offsetof(SGIHubState, io_scratch[0]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .wmask = IO_SCRATCH_MASK, .store = sgi_hub_store_io_scratch },
    { .offset = HUB_IO_SCRATCH_1, .arg = 1,
      .field = offsetof(SGIHubState, io_scratch[1]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_COORD,
      .wmask = IO_SCRATCH_MASK },
    { .offset = HUB_IO_MISC_ENABLE, .read = sgi_hub_read_zero,
      .write = sgi_hub_write_misc_enable },
    { .offset = HUB_IO_ERROR_CLEAR, .write = sgi_hub_write_error_clear },
    { .offset = HUB_IO_PIO_DEALLOC,
      .read = sgi_hub_read_ioq, .write = sgi_hub_write_ioq },
    { .offset = HUB_IO_CRB_DEALLOC,
      .read = sgi_hub_read_ioq, .write = sgi_hub_write_ioq },
    /* The queue-depth register takes no write; see sgi_hub_write_ioq. */
    { .offset = HUB_IO_IOQ_FIFO_DEPTH, .read = sgi_hub_read_ioq },
    { .offset = HUB_IO_CRB_MGMT,
      .read = sgi_hub_read_ioq, .write = sgi_hub_write_ioq },
    { .offset = HUB_IO_CRB_CONTROL,
      .read = sgi_hub_read_ioq, .write = sgi_hub_write_ioq },
    { .offset = HUB_IO_XTALK_TIMEOUT,
      .field = offsetof(SGIHubState, io_xtalk_timeout), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = IO_XTALK_TIMEOUT_MASK },
    { .offset = HUB_IO_XTALK_PRESCALE,
      .field = offsetof(SGIHubState, io_xtalk_prescale), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG,
      .wmask = IO_XTALK_PRESCALE_MASK },
    { .offset = HUB_NI_STATUS,
      .field = offsetof(SGIHubState, ni_status), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_VECTOR | HUB_REG_TRACE_WRITE,
      .store = sgi_hub_store_ni_status },
    { .offset = HUB_NI_PORT_RESET, .write = sgi_hub_write_port_reset },
    /*
     * Reset permission and link diagnostics: storage nothing consults or acts
     * on. Both answer the remote vector decode; IRIX 6.5.30's fail-soft
     * burst vector-reads and vector-writes the diagnostic parameters at every
     * boot, so on a two-chassis machine an address-error completion there is
     * a phantom failure in the OS.
    */
    { .offset = HUB_NI_PROTECTION,
      .field = offsetof(SGIHubState, ni_protection), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_PROTECTION_MASK },
    { .offset = HUB_NI_SCRATCH_0, .arg = 0,
      .field = offsetof(SGIHubState, ni_scratch[0]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR |
               HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE,
      .wmask = ~0ULL, .write = sgi_hub_write_ni_scratch },
    { .offset = HUB_NI_SCRATCH_1, .arg = 1,
      .field = offsetof(SGIHubState, ni_scratch[1]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR |
               HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE,
      .wmask = ~0ULL, .write = sgi_hub_write_ni_scratch },
    { .offset = HUB_NI_DIAG_PARMS,
      .field = offsetof(SGIHubState, ni_diag_parms), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_DIAG_PARMS_MASK },
    { .offset = HUB_NI_VECTOR_PARMS, .write = sgi_hub_write_vector_parms },
    { .offset = HUB_NI_VECTOR,
      .field = offsetof(SGIHubState, ni_vector), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_WRITE,
      .wmask = ~0ULL },
    { .offset = HUB_NI_VECTOR_DATA,
      .field = offsetof(SGIHubState, ni_vector_data), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_WRITE,
      .wmask = ~0ULL },
    { .offset = HUB_NI_VECTOR_STATUS,
      .field = offsetof(SGIHubState, ni_vector_status), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_READ,
      .write = sgi_hub_write_vector_status },
    { .offset = HUB_NI_RETURN_VECTOR,
      .field = offsetof(SGIHubState, ni_return_vector), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG, .wmask = ~0ULL },
    { .offset = HUB_NI_VECTOR_READ_DATA,
      .field = offsetof(SGIHubState, ni_vector_read_data), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_TRACE_READ,
      .wmask = ~0ULL },
    /* The clear alias's stored value is the status register itself. */
    { .offset = HUB_NI_VECTOR_CLEAR,
      .field = offsetof(SGIHubState, ni_vector_status), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_TRACE_READ | HUB_REG_TRACE_WRITE |
               HUB_REG_READ_CLEARS,
      .read = sgi_hub_read_vector_clear,
      .write = sgi_hub_write_vector_clear },
    /*
     * PIO protection is storage, never consulted: enforcing a register
     * firmware might not open produces a dead machine with no diagnostic.
     * Both rows answer the remote vector decode; the stock PROM's link
     * diagnostic opens its cross-link access by vector-writing the remote
     * Hub's protection register before its link reads, and an address-error
     * completion there counts as a phantom link error. The override is
     * write-only, so its row carries only a store and a read keeps the
     * undecoded register's answer.
    */
    { .offset = HUB_NI_IO_PROTECT,
      .field = offsetof(SGIHubState, ni_io_protect), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = ~0ULL },
    { .offset = HUB_NI_IO_PROT_OVRRD,
      .flags = HUB_REG_VECTOR,
      .store = sgi_hub_store_io_prot_ovrrd },
    { .offset = HUB_NI_AGEING_BASE + 0 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[0]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 1 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[1]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 2 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[2]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 3 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[3]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 4 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[4]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 5 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[5]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 6 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[6]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    { .offset = HUB_NI_AGEING_BASE + 7 * HUB_NI_AGEING_STRIDE,
      .field = offsetof(SGIHubState, ni_ageing[7]), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_AGEING_MASK },
    /*
     * All three LLP port registers answer the remote vector decode as well as
     * plain PIO: the stock PROM's link diagnostic vector-reads the remote
     * Hub's error register, and an address-error completion there counts as a
     * phantom link error on every two-chassis boot. The error register's
     * store applies its write-one-to-clear rule. The alias returns and clears
     * the same traffic-driven state on either a full local read or a remote
     * vector read.
    */
    { .offset = HUB_NI_PORT_PARMS,
      .field = offsetof(SGIHubState, ni_port_parms), .width = 8,
      .flags = HUB_REG_STORE | HUB_REG_DIAG | HUB_REG_VECTOR,
      .wmask = NI_PORT_PARMS_MASK },
    { .offset = HUB_NI_PORT_ERROR,
      .field = offsetof(SGIHubState, ni_port_error), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_VECTOR | HUB_REG_WRITE_CLEARS,
      .store = sgi_hub_store_ni_port_error },
    { .offset = HUB_NI_PORT_ERROR_CLEAR,
      .field = offsetof(SGIHubState, ni_port_error), .width = 8,
      .flags = HUB_REG_DIAG | HUB_REG_VECTOR | HUB_REG_READ_CLEARS,
      .read = sgi_hub_read_ni_port_error_clear },
};

static int sgi_hub_reg_compare(const void *key, const void *element)
{
    const SGIHubRegDef *reg = element;
    hwaddr addr = *(const hwaddr *)key;

    if (addr < reg->offset) {
        return -1;
    }
    return addr > reg->offset;
}

/*
 * The table is in offset order, which sgi_hub_realize() asserts, so a decode
 * does not walk it. Decode runs under the BQL, so a walk here is paid by
 * every processor waiting behind the one doing it.
*/
static const SGIHubRegDef *sgi_hub_reg_lookup(hwaddr addr)
{
    return bsearch(&addr, sgi_hub_registers, ARRAY_SIZE(sgi_hub_registers),
                   sizeof(sgi_hub_registers[0]), sgi_hub_reg_compare);
}

/*
 * Three registers carry nearly all the read traffic. A census of one
 * eight-processor PROM boot counted 992 million reads of this window, of
 * which 988.3 million were the counter and 1.4 million the pending banks;
 * everything else together came to 2.4 million. The general decode walks five
 * range checks and then binary-searches eighty-nine rows before it knows
 * which of them it is looking at, and it does that holding the big lock while
 * seven other processors wait for it. Answer those three here. None of them
 * can belong to a ranged family; sgi_hub_realize() checks that, along with
 * each one still being the row it short-circuits.
*/
static bool sgi_hub_read_hot(SGIHubState *s, hwaddr addr, uint64_t *value)
{
    switch (addr) {
    case HUB_PI_RT_COUNT:
        *value = sgi_hub_read_rt_count_reg(s, addr, 0);
        return true;
    case HUB_PI_INT_PEND0:
        *value = sgi_hub_read_int_pend(s, addr, 0);
        return true;
    case HUB_PI_INT_PEND1:
        *value = sgi_hub_read_int_pend(s, addr, 1);
        return true;
    default:
        return false;
    }
}

static uint64_t sgi_hub_read_internal(void *opaque, hwaddr addr,
                                      unsigned size)
{
    SGIHubState *s = opaque;
    const SGIHubRegDef *reg;
    uint8_t *route;
    unsigned int n;
    hwaddr bte_reg;
    uint64_t hot;

    if (sgi_hub_read_hot(s, addr, &hot)) {
        return hot;
    }
    if (sgi_hub_bwin_entry(addr, &n)) {
        return s->io_bwin[n];
    }
    if (sgi_hub_bte_entry(addr, &n, &bte_reg)) {
        return sgi_hub_bte_read(s, n, bte_reg);
    }
    route = sgi_hub_route_entry(s, addr);
    if (route) {
        return *route;
    }
    if (sgi_hub_icrb_c_entry(addr)) {
        /* No slot has ever tracked a transaction. */
        return 0;
    }
    if (sgi_hub_md_error_entry(addr)) {
        /* No error is ever raised; firmware's memory test requires zero. */
        return 0;
    }

    reg = sgi_hub_reg_lookup(addr);
    if (!reg || (!reg->read && !sgi_hub_reg_peekable(reg))) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: read of unimplemented register 0x%" HWADDR_PRIx
                      "\n", addr);
        return 0;
    }
    if (reg->read) {
        return reg->read(s, addr, reg->arg);
    }
    return sgi_hub_reg_peek(s, reg);
}


static bool sgi_hub_diagnostic_value(SGIHubState *s, hwaddr addr,
                                     uint64_t write_value, uint64_t *value)
{
    const SGIHubRegDef *reg;
    uint8_t *route;
    unsigned int n;
    hwaddr bte_reg;

    if (sgi_hub_bwin_entry(addr, &n)) {
        *value = s->io_bwin[n];
        return true;
    }
    if (sgi_hub_bte_entry(addr, &n, &bte_reg)) {
        *value = sgi_hub_bte_read(s, n, bte_reg);
        return true;
    }
    route = sgi_hub_route_entry(s, addr);
    if (route) {
        *value = *route;
        return true;
    }
    /* Interrupt modify is an instruction; record the bank it names. */
    if (addr == HUB_PI_INT_MODIFY) {
        *value = s->pi_int_pend[
            (write_value & PI_INT_MODIFY_NUMBER) / SGI_HUB_BANK_BITS];
        return true;
    }

    reg = sgi_hub_reg_lookup(addr);
    if (reg && (reg->flags & HUB_REG_DIAG)) {
        *value = sgi_hub_reg_peek(s, reg);
        return true;
    }
    return false;
}

/*
 * The registers a node's processors coordinate through, narrow enough to
 * trace a whole boot. The pending banks answer their own event: the
 * processors waiting to be launched poll bank zero for the whole of a boot,
 * tens of millions of times, and the other registers are quiet.
*/
static void sgi_hub_trace_coordination_read(SGIHubState *s, hwaddr addr,
                                            uint64_t value, unsigned int size)
{
    const SGIHubRegDef *reg = sgi_hub_reg_lookup(addr & ~(hwaddr)7);
    bool pending;
    CPUState *cpu;
    uint64_t pc;
    int index;

    if (!reg || !(reg->flags & HUB_REG_TRACE_COORD)) {
        return;
    }
    /* The event names are macro tokens, so each is tested on its own. */
    pending = reg->flags & HUB_REG_TRACE_PENDING;
    if (pending) {
        if (!trace_event_get_state_backends(TRACE_SGI_HUB_PENDING_READ)) {
            return;
        }
    } else if (!trace_event_get_state_backends(
                   TRACE_SGI_HUB_COORDINATION_READ)) {
        return;
    }

    cpu = current_cpu;
    index = cpu ? cpu->cpu_index : -1;
    pc = cpu ? cpu->cc->get_pc(cpu) : 0;
    if (pending) {
        trace_sgi_hub_pending_read(
            index, s->cpu_base, sgi_hub_programmed_nasid(s), pc,
            addr, value, size, qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    } else {
        trace_sgi_hub_coordination_read(
            index, s->cpu_base, sgi_hub_programmed_nasid(s), pc,
            addr, value, size, qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
}

/*
 * A write is traced once it has landed, so anything it set off is recorded
 * first.
 */

/*
 * The stored value is the one the diagnostic shadow samples after a write, so
 * interrupt modify reports the bank it named; a high-half write reaches that
 * register shifted up, naming bank 0. The shadow samples nothing for
 * processor number, presence or the pending banks, which no write changes,
 * and those report zero.
*/
static void sgi_hub_trace_coordination_write(SGIHubState *s, hwaddr addr,
                                             uint64_t value,
                                             unsigned int size)
{
    hwaddr aligned = addr & ~(hwaddr)7;
    const SGIHubRegDef *reg = sgi_hub_reg_lookup(aligned);
    uint64_t delivered = value;
    uint64_t stored = 0;
    CPUState *cpu;

    if (!reg || !(reg->flags & HUB_REG_TRACE_COORD)) {
        return;
    }

    if (size == 4 && !(addr & 4)) {
        delivered = value << 32;
    }
    sgi_hub_diagnostic_value(s, aligned, delivered, &stored);
    cpu = current_cpu;
    trace_sgi_hub_coordination_write(
        cpu ? cpu->cpu_index : -1, s->cpu_base,
        sgi_hub_programmed_nasid(s), cpu ? cpu->cc->get_pc(cpu) : 0,
        addr, value, size, stored,
        qemu_clock_get_ns(QEMU_CLOCK_REALTIME),
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/*
 * A 32-bit access names half of the aligned doubleword (offset 0 is bits
 * 63:32), composed here rather than by impl.max_access_size = 8, whose
 * read-modify-write would fire read-to-clear side effects on a store. What a
 * half read of a read-to-clear register does on hardware is unobserved; the
 * conservative choice is that only a full-width read clears.
*/
static uint64_t sgi_hub_read_half(SGIHubState *s, hwaddr addr, unsigned size)
{
    hwaddr aligned = addr & ~(hwaddr)7;
    const SGIHubRegDef *reg = sgi_hub_reg_lookup(aligned);
    uint64_t value;

    if (reg && (reg->flags & HUB_REG_READ_CLEARS)) {
        value = sgi_hub_reg_peek(s, reg);
    } else {
        value = sgi_hub_read_internal(s, aligned, size);
    }
    return (addr & 4) ? (uint32_t)value : value >> 32;
}

static uint64_t sgi_hub_read_sized(SGIHubState *s, hwaddr addr, unsigned size)
{
    uint64_t value;

    if (size == 4) {
        value = sgi_hub_read_half(s, addr, size);
    } else {
        value = sgi_hub_read_internal(s, addr, size);
    }
    /* Traced above the halving, as the guest issued it. */
    if (trace_event_get_state_backends(TRACE_SGI_HUB_PROTOCOL_READ)) {
        sgi_hub_trace_protocol_read(s, addr, value, size);
    }
    if (trace_event_get_state_backends(TRACE_SGI_HUB_COORDINATION_READ) ||
        trace_event_get_state_backends(TRACE_SGI_HUB_PENDING_READ)) {
        sgi_hub_trace_coordination_read(s, addr, value, size);
    }
    return value;
}

/*
 * The register window is lockless (sgi_hub_realize()), so each access decides
 * whether it needs the BQL. A doubleword read of the counter or a pending
 * bank does not: those are the registers a waiting processor polls, a
 * hundred thousand times a second while the PROM loads the BASEIO PROM, and
 * under the lock every poll held up the other processor and the main loop.
 * The counter is read from the virtual clock under the counter's seqlock, a
 * bank with acquire order, and a pending read's other state is the reading
 * processor's own (sgi_hub_int_pending_read(), sgi_hub_int_pend1_read()).
 * A word-sized read goes through the general decode's table lookup and
 * keeps the lock, as does every read the protocol, coordination or pending
 * trace is watching, because those trace helpers read other registers.
 */
static bool sgi_hub_read_is_lockless(hwaddr addr, unsigned size)
{
    if (size != 8 || (addr != HUB_PI_RT_COUNT && addr != HUB_PI_INT_PEND0 &&
                      addr != HUB_PI_INT_PEND1)) {
        return false;
    }
    return !trace_event_get_state_backends(TRACE_SGI_HUB_PROTOCOL_READ) &&
           !trace_event_get_state_backends(TRACE_SGI_HUB_COORDINATION_READ) &&
           !trace_event_get_state_backends(TRACE_SGI_HUB_PENDING_READ);
}

/*
 * A lockless region loses the memory core's reentrancy guard
 * (memory_region_enable_lockless_io()). This window still needs it. Its
 * writes start the block-transfer engines and change state that a transfer
 * started inside them could reach again: an interrupt write from the I/O
 * interface lands here, through the engines' own view. So every access
 * that holds the BQL applies the same guard on the same per-device flag
 * and is refused the same way. The BQL serialises every user of the flag,
 * and an unlocked polled read neither uses it nor makes an onward access.
 */
static bool sgi_hub_enter_io(SGIHubState *s, hwaddr addr)
{
    MemReentrancyGuard *guard = &DEVICE(s)->mem_reentrancy_guard;

    if (guard->engaged_in_io) {
        warn_report_once("Blocked re-entrant IO on MemoryRegion: "
                         "%s at addr: 0x%" HWADDR_PRIX,
                         memory_region_name(&s->regs), addr);
        return false;
    }
    guard->engaged_in_io = true;
    return true;
}

static void sgi_hub_exit_io(SGIHubState *s)
{
    DEVICE(s)->mem_reentrancy_guard.engaged_in_io = false;
}

/* Each slice counts its own accesses, so a hold can see its partner run. */
static void sgi_hub_count_access(SGIHubState *s)
{
    int slice = sgi_hub_current_slice(s);

    if (slice >= 0) {
        qatomic_set(&s->pi_slice_accesses[slice],
                    s->pi_slice_accesses[slice] + 1);
        /* A round-robin hold gives up on the same budget as a waiting one. */
        if (unlikely(qatomic_read(&s->pi_rt_parked[slice ^ 1]))) {
            BQL_LOCK_GUARD();
            if (s->pi_rt_parked[slice ^ 1] &&
                s->pi_slice_accesses[slice] - s->pi_rt_park_accesses >=
                SGI_HUB_RT_HOLD_PARTNER_ACCESSES) {
                sgi_hub_rt_release(s, slice ^ 1,
                                   s->pi_rt_hold_kind[slice ^ 1]);
            }
        }
    }
}

static MemTxResult sgi_hub_read(void *opaque, hwaddr addr, uint64_t *data,
                                unsigned size, MemTxAttrs attrs)
{
    SGIHubState *s = opaque;

    if (s->unpowered) {
        *data = 0;
        return MEMTX_DECODE_ERROR;
    }
    sgi_hub_count_access(s);
    /*
     * Only a processor's own read comes here without the BQL. One made with
     * it held, from qtest or from inside another of this Hub's accesses,
     * takes the guarded path, as every read did before.
     */
    if (!bql_locked() && sgi_hub_read_is_lockless(addr, size)) {
        *data = sgi_hub_read_sized(s, addr, size);
        return MEMTX_OK;
    }

    BQL_LOCK_GUARD();
    if (!sgi_hub_enter_io(s, addr)) {
        return MEMTX_ACCESS_ERROR;
    }
    *data = sgi_hub_read_sized(s, addr, size);
    sgi_hub_exit_io(s);
    return MEMTX_OK;
}

static void sgi_hub_write_internal(void *opaque, hwaddr addr, uint64_t val,
                                   unsigned size)
{
    SGIHubState *s = opaque;
    const SGIHubRegDef *reg;
    uint8_t *route;
    unsigned int n;
    hwaddr bte_reg;

    if (sgi_hub_bwin_entry(addr, &n)) {
        /* Stored: OpenBSD's window allocator reads an entry straight back. */
        s->io_bwin[n] = val & IO_BWIN_MASK;
        sgi_hub_bwin_follow(s, n);
        return;
    }
    if (sgi_hub_bte_entry(addr, &n, &bte_reg)) {
        sgi_hub_bte_write(s, n, bte_reg, val);
        return;
    }
    route = sgi_hub_route_entry(s, addr);
    if (route) {
        *route = val & NI_ROUTE_MASK;
        sgi_hub_route_written(s, addr);
        return;
    }
    if (sgi_hub_icrb_c_entry(addr)) {
        /* Filled by transactions, not writes; firmware's scan stores zero. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: write of 0x%" PRIx64 " to the read-only "
                      "incoming-request-buffer register 0x%" HWADDR_PRIx
                      " (real firmware writes 0x0 here every boot; not "
                      "modelled)\n",
                      val, addr);
        return;
    }
    if (sgi_hub_md_error_entry(addr)) {
        /* Nothing latched for a write to clear. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-hub: write of 0x%" PRIx64 " to the memory/"
                      "directory error-cluster register 0x%" HWADDR_PRIx
                      " (nothing here ever latches an error to clear)\n",
                      val, addr);
        return;
    }

    reg = sgi_hub_reg_lookup(addr);
    if (reg && reg->write) {
        reg->write(s, addr, reg->arg, val, size);
        return;
    }
    if (reg && sgi_hub_reg_storable(reg)) {
        sgi_hub_reg_store(s, reg, val);
        return;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-hub: write of 0x%" PRIx64 " to unimplemented "
                  "register 0x%" HWADDR_PRIx "\n", val, addr);
}

/*
 * A 32-bit write replaces its half; the other half comes from the shadow, or
 * zero for a register that stores nothing or clears asserted bits. The merged
 * value takes the ordinary write path, the guest's size riding along.
*/
static void sgi_hub_write_half(SGIHubState *s, hwaddr addr, uint64_t val,
                               unsigned size)
{
    hwaddr aligned = addr & ~(hwaddr)7;
    const SGIHubRegDef *reg = sgi_hub_reg_lookup(aligned);
    uint64_t merged = 0;

    if (aligned == HUB_PI_INT_MODIFY ||
        (reg && (reg->flags & HUB_REG_WRITE_CLEARS)) ||
        !sgi_hub_diagnostic_value(s, aligned, 0, &merged)) {
        merged = 0;
    }
    if (addr & 4) {
        merged = (merged & ~(uint64_t)UINT32_MAX) | (uint32_t)val;
    } else {
        merged = (merged & UINT32_MAX) | (val << 32);
    }
    sgi_hub_write_internal(s, aligned, merged, size);
}

static void sgi_hub_write_sized(SGIHubState *s, hwaddr addr, uint64_t val,
                                unsigned size)
{
    /* Traced above the halving and before any decode. */
    if (trace_event_get_state_backends(TRACE_SGI_HUB_PROTOCOL_WRITE)) {
        sgi_hub_trace_protocol_write(s, addr, val, size);
    }
    if (size == 4) {
        sgi_hub_write_half(s, addr, val, size);
    } else {
        sgi_hub_write_internal(s, addr, val, size);
    }
    if (trace_event_get_state_backends(TRACE_SGI_HUB_COORDINATION_WRITE)) {
        sgi_hub_trace_coordination_write(s, addr, val, size);
    }
}

static MemTxResult sgi_hub_write(void *opaque, hwaddr addr, uint64_t val,
                                 unsigned size, MemTxAttrs attrs)
{
    SGIHubState *s = opaque;

    if (s->unpowered) {
        return MEMTX_DECODE_ERROR;
    }
    sgi_hub_count_access(s);
    BQL_LOCK_GUARD();
    if (!sgi_hub_enter_io(s, addr)) {
        return MEMTX_ACCESS_ERROR;
    }
    sgi_hub_write_sized(s, addr, val, size);
    sgi_hub_exit_io(s);
    return MEMTX_OK;
}

/*
 * What sgi_hub_read_hot() takes on trust: each offset it answers is still the
 * row it stands in for, and none of them is inside a ranged family the
 * general decode would have claimed first. Moving a row or widening a range
 * has to fail here, at realize, rather than by quietly answering the wrong
 * register for the rest of a boot.
*/
static void sgi_hub_assert_hot_reads_match_the_table(void)
{
    static const struct {
        hwaddr offset;
        unsigned arg;
        uint64_t (*read)(SGIHubState *s, hwaddr addr, unsigned arg);
    } hot[] = {
        { HUB_PI_RT_COUNT,  0, sgi_hub_read_rt_count_reg },
        { HUB_PI_INT_PEND0, 0, sgi_hub_read_int_pend },
        { HUB_PI_INT_PEND1, 1, sgi_hub_read_int_pend },
    };
    unsigned int n;

    for (n = 0; n < ARRAY_SIZE(hot); n++) {
        const SGIHubRegDef *reg = sgi_hub_reg_lookup(hot[n].offset);
        unsigned int ranged;
        hwaddr bte_reg;

        assert(reg && reg->read == hot[n].read && reg->arg == hot[n].arg);
        assert(!sgi_hub_bwin_entry(hot[n].offset, &ranged));
        assert(!sgi_hub_bte_entry(hot[n].offset, &ranged, &bte_reg));
        assert(!sgi_hub_icrb_c_entry(hot[n].offset));
        assert(!sgi_hub_md_error_entry(hot[n].offset));
        assert(hot[n].offset < HUB_NI_META_TABLE);
    }
}

/*
 * A read this Hub's processor interface answered with an error: the
 * processor takes a bus error and its slice's status 0 records the
 * refused physical address in bits 61:25. One the processor makes while
 * its record still stands only sets the overrun bit, and the first
 * record stays, the way this family's other error captures keep the
 * first error until software clears it (an inference: the Linux header
 * says only that an overrun means the error stack may hold more). The
 * error type, request number, supplemental and command fields stay
 * zero: which values the chip records in them for such a read is not
 * established.
 */
static void sgi_hub_processor_read_error(SGIHubState *s, unsigned int slice,
                                         hwaddr physaddr)
{
    uint64_t address = physaddr & MAKE_64BIT_MASK(0, PI_ERR_PHYSICAL_BITS);

    assert(slice < s->cpus);
    if (s->pi_err_status0[slice] & PI_ERR_STATUS0_VALID) {
        s->pi_err_status0[slice] |= PI_ERR_STATUS0_OVERRUN;
        return;
    }
    s->pi_err_status0[slice] = PI_ERR_STATUS0_VALID |
        (((address >> 3) << PI_ERR_STATUS0_ADDR_SHIFT) &
         PI_ERR_STATUS0_ADDR_MASK);
}

static const MemoryRegionOps sgi_hub_ops = {
    .read_with_attrs = sgi_hub_read,
    .write_with_attrs = sgi_hub_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 8,
    .impl.min_access_size = 4,
    .impl.max_access_size = 8,
};

static void sgi_hub_reset_enter(Object *obj, ResetType type)
{
    SGIHubState *s = SGI_HUB(obj);
    unsigned int n;

    sgi_hub_rt_hold_reset(s);
    s->pi_region_present = ~0ULL;
    s->pi_calias_size = PI_CALIAS_SIZE_RESET;
    memset(s->pi_cpu_enable, 0, sizeof(s->pi_cpu_enable));
    /* The error-spool addresses survive reset: firmware's reset marker. */
    seqlock_write_begin(&s->rt_seq);
    s->pi_rt_origin_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    seqlock_write_end(&s->rt_seq);
    memset(s->pi_rt_compare, 0, sizeof(s->pi_rt_compare));
    memset(s->pi_rt_pending, 0, sizeof(s->pi_rt_pending));
    memset(s->pi_rt_enable, 0, sizeof(s->pi_rt_enable));
    s->pi_prof_compare = 0;
    memset(s->pi_prof_pending, 0, sizeof(s->pi_prof_pending));
    memset(s->pi_prof_enable, 0, sizeof(s->pi_prof_enable));
    timer_del(s->prof_timer);
    s->pi_rt_local_ctrl = PI_RT_LOCAL_CTRL_RESET;
    sgi_pi_gfx_reset(&s->pi_gfx);
    for (n = 0; n < SGI_HUB_PROCESSORS; n++) {
        timer_del(s->rt_timer[n]);
    }
    memset(s->pi_int_pend, 0, sizeof(s->pi_int_pend));
    memset(s->pi_int_pend_seen_valid, 0, sizeof(s->pi_int_pend_seen_valid));
    s->pi_int_pend1_primary_credit = false;
    memset(s->pi_int_mask, 0, sizeof(s->pi_int_mask));
    memset(s->pi_err_mask, 0, sizeof(s->pi_err_mask));
    s->pi_err_spool_size = 0;
    memset(s->pi_err_status0, 0, sizeof(s->pi_err_status0));
    s->ni_status = NI_STATUS_RESET |
                   ((uint64_t)s->ni_revision << NI_STATUS_REVISION_SHIFT) |
                   ((uint64_t)s->nasid << NI_STATUS_NODE_SHIFT);
    sgi_hub_link_refresh(s);
    s->ni_scratch[0] = 0;
    s->ni_scratch[1] = 0;
    s->ni_vector = 0;
    s->ni_vector_data = 0;
    s->ni_vector_status = 0;
    s->ni_return_vector = 0;
    s->ni_vector_read_data = 0;
    s->ni_port_parms = NI_PORT_PARMS_RESET;
    s->ni_port_error = 0;
    memset(s->ni_ageing, 0, sizeof(s->ni_ageing));
    s->ni_io_protect = NI_IO_PROTECT_RESET;
    s->ni_protection = NI_PROTECTION_RESET;
    s->ni_diag_parms = 0;
    memset(s->ni_meta_route, 0, sizeof(s->ni_meta_route));
    memset(s->ni_local_route, 0, sizeof(s->ni_local_route));
    s->ni_meta_route_written = 0;
    s->ni_local_route_written = 0;

    /*
     * The link comes up reporting itself up, a ratified departure from the
     * documented reset: Linux abandons its XIO probe on a down link.
    */
    s->io_link_status = IO_LINK_RESET;
    s->io_widget_control = IO_WIDGET_CONTROL_RESET;
    s->io_xtalk_timeout = 0;
    s->io_xtalk_prescale = 0;
    s->io_scratch[0] = 0;
    s->io_scratch[1] = 0;
    memset(s->io_gfx_init, 0, sizeof(s->io_gfx_init));
    memset(s->gfx_owed, 0, sizeof(s->gfx_owed));
    /* Protection and the error mask open everything; widget access none. */
    s->io_local_access = ~0ULL;
    s->io_outbound_access = 0;
    s->io_inbound_access = 0;
    s->io_device_error_mask = ~0ULL;
    s->io_int_dest = 0;
    s->pi_rt_alive_seen = false;

    /*
     * No transfer is ever in flight, so zeroing the registers is the reset.
     */
    memset(s->bte_length, 0, sizeof(s->bte_length));
    memset(s->bte_source, 0, sizeof(s->bte_source));
    memset(s->bte_dest, 0, sizeof(s->bte_dest));
    memset(s->bte_control, 0, sizeof(s->bte_control));
    memset(s->bte_notify, 0, sizeof(s->bte_notify));
    memset(s->bte_interrupt, 0, sizeof(s->bte_interrupt));
    memset(s->md_perf_cnt, 0, sizeof(s->md_perf_cnt));
    s->md_config = MD_CONFIG_RESET;
    s->md_onewire = MD_ONEWIRE_RESET;
    /* A slot started before reset must not complete after it. */
    s->md_onewire_deadline_ns = INT64_MAX;
    /* The part's own protocol state is reset by the part, as its child. */
    s->onewire_level = true;

    /*
     * Entries reset to zero with the windows enabled: a guest calls a zero
     * entry free, and zero spells widget 0, OpenBSD's only route there.
     * Zeroed entries with disabled windows would pass every Linux test.
     *
     * Each entry commits on its own, and every commit re-renders the flat
     * view of every address space in the machine, so one transaction
     * defers them to a single commit. Re-aiming a window only moves and
     * gates regions, and nothing here accesses an address space.
    */
    memory_region_transaction_begin();
    for (n = 0; n < SGI_HUB_BWIN_ENTRIES; n++) {
        s->io_bwin[n] = 0;
        sgi_hub_bwin_follow(s, n);
    }
    memory_region_transaction_commit();
}

/* Output lines move in the hold phase, after every enter phase. */
static void sgi_hub_reset_hold(Object *obj, ResetType type)
{
    SGIHubState *s = SGI_HUB(obj);
    unsigned int cpu;

    sgi_hub_update_irq(s);
    for (cpu = 0; cpu < s->cpus; cpu++) {
        sgi_hub_set_cpu_enable(s, cpu, false, true);
    }
}

/*
 * The fabric's maps re-derive once every Hub's programmed number is back at
 * its seeded value. This happens in the exit phase because a map depends on
 * endpoint's number, and every enter phase has run by now. The nameless low
 * windows re-derive with them, back to the reset size.
*/
static void sgi_hub_reset_exit(Object *obj, ResetType type)
{
    SGIHubState *s = SGI_HUB(obj);

    /*
     * The link comes out of reset now, so its width is settled from both
     * ends' force bits as they stand after every enter phase, not from
     * whatever a peer still held when this Hub's own enter phase ran.
     */
    s->ni_status &= ~(NI_STATUS_LINK_UP | NI_STATUS_EIGHT_BIT);
    sgi_hub_report_number(s);
    sgi_hub_calias_update(s);
}

bool sgi_hub_attach_midplane_onewire(SGIHubState *s, OneWireBus *bus,
                                     Error **errp)
{
    if (s->midplane_bus) {
        error_setg(errp, "Hub is already wired to a midplane one-wire net");
        return false;
    }
    s->midplane_bus = bus;
    return true;
}

bool sgi_hub_attach_board_record(SGIHubState *s, const SGIBoardRecord *record,
                                 Error **errp)
{
    if (qdev_is_realized(DEVICE(s))) {
        error_setg(errp, "cannot attach a node board record after realize");
        return false;
    }
    if (s->has_board_record) {
        error_setg(errp, "Hub already has a node board record");
        return false;
    }
    if (!sgi_board_record_check(record, "node", errp)) {
        return false;
    }

    sgi_board_record_build(s->board_record, record);
    s->has_board_record = true;
    return true;
}

/*
 * ---- The processor interface's I/O-space path ----
 *
 * Every I/O-space request a processor makes enters this Hub's processor
 * interface, which issues it and answers the processor. A read that fails
 * -- here, or downstream at a Crossbow refusing its destination or a
 * Bridge whose PCI cycle nobody claims -- comes back to the processor as
 * a bus error and leaves a record in that slice's error status. The
 * machine places one region per slice over the processor's uncached view
 * of the I/O space;
 * each forwards to the processor's own physical view, so the region sees
 * the processor physical address the record keeps. A processor reaches
 * the I/O space only uncached, and only a processor's uncached requests
 * take this view, so neither a debugger's access nor a device's DMA
 * leaves a record. An instruction fetch is a read and records the same
 * way (inferred: the processor's bus error covers both).
 */
#define SGI_HUB_IO_SPACE_SIZE   (1ULL << PI_ERR_PHYSICAL_BITS)

/*
 * One I/O-interface address exists only to fail: "Reads here cause a bus
 * error" (Linux sn0/hubio.h, IIO_IIBUSERR, 0x1400208 from the Hub's
 * register alias at widget 1's small window, so node offset 0x2400208).
 * It is the address the stock PROM's error-status workaround reads and
 * IRIX matches in the error record (sn0/addrs.h, ERR_STS_WAR_ADDR and
 * ERR_STS_WAR_PHYSADDR). The Hub answers the read itself, so nothing
 * leaves on the XIO link. The workaround's read is a doubleword, and that
 * is the one width modelled: whether a narrower read there fails too is
 * not stated, so it goes on down the link as before, as does a write.
 * The match ignores the node number above the node offset, so a
 * doubleword read of any node's 0x2400208 fails at the issuing Hub
 * (inferred: the header gives only the local form, LOCAL_HUB_ADDR).
 */
#define SGI_HUB_IIBUSERR        (0x01000000 + 0x1400208)

/* A Hub's register window, at widget 1's small window (LOCAL_HUB_ADDR). */
#define SGI_HUB_REGISTER_ALIAS  0x01000000

/*
 * Whether a processor read can go out without the BQL: one of the polled
 * registers sgi_hub_read() answers unlocked, at any node's register window,
 * matched the way SGI_HUB_IIBUSERR is. Every other read takes the lock
 * here, as it always did, so the forward can use its remembered page, which
 * it trusts only under the lock (sgi_pio_forward_target()). A polled read
 * goes the long way through the address space instead, and needs no lock
 * there: if the address turns out to land anywhere but a register window,
 * whatever answers still takes the BQL if it needs it.
 */
static bool sgi_hub_pi_read_is_lockless(SGIHubState *s, hwaddr addr,
                                        unsigned size)
{
    hwaddr local = addr & MAKE_64BIT_MASK(0, s->claim_node_shift);

    return local >= SGI_HUB_REGISTER_ALIAS &&
           local < SGI_HUB_REGISTER_ALIAS + SGI_HUB_WINDOW_SIZE &&
           sgi_hub_read_is_lockless(local - SGI_HUB_REGISTER_ALIAS, size);
}

static MemTxResult sgi_hub_pi_io_read(void *opaque, hwaddr addr,
                                      uint64_t *data, unsigned size,
                                      MemTxAttrs attrs)
{
    struct SGIHubProcessorPath *path = opaque;
    SGIHubState *s = path->hub;
    g_autoptr(BQLLockAuto) bql G_GNUC_UNUSED =
        sgi_hub_pi_read_is_lockless(s, addr, size) ?
        NULL : bql_auto_lock(__FILE__, __LINE__);
    uint8_t bytes[8] = { 0 };
    MemTxResult result;
    bool previous;

    if (size == 8 &&
        (addr & MAKE_64BIT_MASK(0, s->claim_node_shift)) ==
        SGI_HUB_IIBUSERR) {
        *data = 0;
        sgi_hub_processor_read_error(s, path->slice, addr);
        return MEMTX_ERROR;
    }
    previous = sgi_pi_gfx_mark_store(false);
    result = sgi_pio_forward_read(&s->pi_forward[path->slice],
                                  s->io_space_base + addr, attrs,
                                  bytes + 8 - size, size);
    sgi_pi_gfx_unmark_store(previous);
    *data = ldq_be_p(bytes);
    if (result != MEMTX_OK) {
        BQL_LOCK_GUARD();

        sgi_hub_processor_read_error(s, path->slice, addr);
    }
    return result;
}

static SGIHubState *sgi_hub_by_number(SGIHubState *s, uint32_t number);

/*
 * The Hub whose I/O interface sends a store at I/O-space address 'addr'
 * onto its XIO link: the one the address's node number names. A Hub with
 * no node geometry (a device test's) sends its own.
 */
static Object *sgi_hub_pio_sender(SGIHubState *s, hwaddr addr)
{
    SGIHubState *sender = s;

    if (s->claim_node_shift && s->claim_node_shift < PI_ERR_PHYSICAL_BITS) {
        sender = sgi_hub_by_number(s, extract64(addr, s->claim_node_shift,
                                                PI_ERR_PHYSICAL_BITS -
                                                s->claim_node_shift));
    }
    return sender ? OBJECT(sender) : NULL;
}

static MemTxResult sgi_hub_pi_io_write(void *opaque, hwaddr addr,
                                       uint64_t data, unsigned size,
                                       MemTxAttrs attrs)
{
    struct SGIHubProcessorPath *path = opaque;
    SGIHubState *s = path->hub;
    uint8_t bytes[8];
    MemTxResult result;
    bool counted, previous;
    Object *previous_source;

    BQL_LOCK_GUARD();

    /*
     * A graphics write: the slice pays a credit when its graphics page is
     * enabled and covers the store. The store goes on either way, marked
     * so a head returns credit only for a store that was counted, and
     * with the Hub that sends it to the head, which its credits go back to.
     */
    counted = sgi_pi_gfx_count_store(&s->pi_gfx, path->slice, addr,
                                     "sgi-hub");
    /* Below the bias: the slice's graphics interrupt, pending bit 1 + slot. */
    if (counted && sgi_pi_gfx_take_starved(&s->pi_gfx, path->slice,
                                           "sgi-hub")) {
        sgi_hub_int_modify(s, PI_INT_MODIFY_SET | (1 + path->slice));
    }
    stq_be_p(bytes, data);
    previous = sgi_pi_gfx_mark_store(counted);
    previous_source = sgi_pi_gfx_mark_source(sgi_hub_pio_sender(s, addr));
    result = sgi_pio_forward_write(&s->pi_forward[path->slice],
                                   s->io_space_base + addr, attrs,
                                   bytes + 8 - size, size);
    sgi_pi_gfx_mark_source(previous_source);
    sgi_pi_gfx_unmark_store(previous);
    return result;
}

static const MemoryRegionOps sgi_hub_pi_io_ops = {
    .read_with_attrs = sgi_hub_pi_io_read,
    .write_with_attrs = sgi_hub_pi_io_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * A Hub built with no processor view at all, as a device test may, has
 * no processor path to offer. One with views for only some of its
 * processors is a wiring mistake and is refused.
 */
static bool sgi_hub_init_processor_paths(SGIHubState *s, Error **errp)
{
    unsigned int slice, views = 0;

    for (slice = 0; slice < s->cpus; slice++) {
        views += !!s->cpu_sysmem[slice];
    }
    if (!views) {
        return true;
    }
    if (views != s->cpus) {
        error_setg(errp, "the Hub has a cpu-sysmem view for %u of its %u "
                   "processors", views, s->cpus);
        return false;
    }
    for (slice = 0; slice < s->cpus; slice++) {
        g_autofree char *view_name =
            g_strdup_printf("sgi-hub.cpu%u.view", slice);
        g_autofree char *io_name = g_strdup_printf("sgi-hub.cpu%u.io", slice);

        s->pi_path[slice].hub = s;
        s->pi_path[slice].slice = slice;
        address_space_init(&s->pi_view_as[slice], s->cpu_sysmem[slice],
                           view_name);
        sgi_pio_forward_init(&s->pi_forward[slice], &s->pi_view_as[slice],
                             view_name);
        memory_region_init_io(&s->pi_io[slice], OBJECT(s),
                              &sgi_hub_pi_io_ops, &s->pi_path[slice],
                              io_name, SGI_HUB_IO_SPACE_SIZE);
        /*
         * Only a polled register read goes out without the BQL
         * (sgi_hub_pi_io_read()). This also drops the reentrancy guard,
         * which a lockless region cannot keep, and which this one did not
         * keep anyway: what it forwards to can be this Hub's own registers.
         */
        memory_region_enable_lockless_io(&s->pi_io[slice]);
    }
    s->pi_io_installed = true;
    return true;
}

/* The slice's I/O-space region for the machine to place, if it has one. */
MemoryRegion *sgi_hub_processor_io(SGIHubState *s, unsigned int slice)
{
    assert(slice < s->cpus);
    return s->pi_io_installed ? &s->pi_io[slice] : NULL;
}

/*
 * ---- The I/O interface's XIO port ----
 *
 * The Hub presents one XIO port (007-3439-002 p.53), whether its link
 * goes to a Bridge or to a Crossbow. Everything this Hub does to and
 * from that link is decoded here, the way the Bedrock's I/O interface
 * decodes its own (hw/misc/sgi-bedrock-io.c): the link itself only
 * hands the two ends each other's faces.
 */

/*
 * One widget's slice of the XIO space the windows reach: the Hub
 * addresses 16 GB per widget, A[33:0] (007-3410-001 p.32).
 */
#define SGI_HUB_II_WIDGET_FACE_SIZE (1ULL << SGI_HUB_XIO_WIDGET_SHIFT)
#define SGI_HUB_II_IO_OUT_SIZE      (SGI_HUB_XIO_WIDGETS * \
                                     SGI_HUB_II_WIDGET_FACE_SIZE)

/* XIO_Address[47] selects the I/O view rather than the memory view. */
#define SGI_HUB_XIO_IO_VIEW         (1ULL << 47)
/* The I/O view's node field: the 9-bit NASID at 46:38 (007-3410-001). */
#define SGI_HUB_XIO_NASID_SHIFT     38
#define SGI_HUB_XIO_NASID_MASK      0xff
/* The memory view carries a system memory address in bits 39:0. */
#define SGI_HUB_XIO_MEMORY_SIZE     (1ULL << 40)
/*
 * The memory view's last doubleword stays with the decode, so an access
 * straddling 2^40 reaches it whole and is refused before any of it lands.
 */
#define SGI_HUB_II_MEMORY_ALIAS_SIZE (SGI_HUB_XIO_MEMORY_SIZE - 8)
/* The node-explicit Hub register window and the interrupt-modify offset. */
#define SGI_HUB_NODE_REGISTERS      0x01800000ULL
#define SGI_HUB_XIO_INT_MODIFY      (SGI_HUB_NODE_REGISTERS + HUB_PI_INT_MODIFY)
/*
 * The bounded peer identity probe: node field zero, small-window field
 * one, local, at the network-interface status register.
 */
#define SGI_HUB_XIO_IDENTITY        0x01600000ULL
#define SGI_HUB_XIO_NI_STATUS       0x600000
/* A peer's four-byte read of this widget's identification word. */
#define SGI_HUB_WIDGET_ID_DATA      4

/*
 * Where an inbound packet goes in this node's engine claim view, which
 * resolves a node-qualified address by programmed number: a memory-view
 * address as it stands, or the interrupt-modify write a Bridge sends,
 * whose node the I/O view carries at 46:38.
 */
static bool sgi_hub_ii_inbound_target(SGIHubState *s, hwaddr addr,
                                      unsigned size, bool write,
                                      hwaddr *target)
{
    unsigned int nasid = (addr >> SGI_HUB_XIO_NASID_SHIFT) &
                         SGI_HUB_XIO_NASID_MASK;
    uint64_t interrupt = SGI_HUB_XIO_IO_VIEW |
        ((uint64_t)nasid << SGI_HUB_XIO_NASID_SHIFT) | SGI_HUB_XIO_INT_MODIFY;

    if (size && addr < SGI_HUB_XIO_MEMORY_SIZE &&
        size <= SGI_HUB_XIO_MEMORY_SIZE - addr) {
        *target = addr;
        return true;
    }
    if (write && size == 8 && addr == interrupt) {
        *target = s->io_space_base +
                  ((uint64_t)nasid << s->claim_node_shift) +
                  SGI_HUB_XIO_INT_MODIFY;
        return true;
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: unsupported inbound XIO %s at 0x%" HWADDR_PRIx
                  " size %u\n", write ? "write" : "read", addr, size);
    return false;
}

static MemTxResult sgi_hub_ii_packet_read(void *opaque, hwaddr addr,
                                          uint64_t *data, unsigned size,
                                          MemTxAttrs attrs)
{
    SGIHubState *s = opaque;
    uint8_t bytes[8] = { 0 };
    AddressSpace *space = &s->ii_inbound_as;
    MemTxResult result;
    hwaddr target;

    trace_sgi_hub_ii_packet_access(addr, size, false);
    *data = 0;
    if (s->unpowered) {
        return MEMTX_DECODE_ERROR;
    }
    if (size == 8 && addr == (SGI_HUB_XIO_IO_VIEW | SGI_HUB_XIO_IDENTITY)) {
        space = &s->ii_local_registers_as;
        target = 0;
    } else if (!sgi_hub_ii_inbound_target(s, addr, size, false, &target)) {
        return MEMTX_ERROR;
    }
    result = address_space_read(space, target, attrs, bytes + 8 - size, size);
    *data = ldq_be_p(bytes);
    return result;
}

static MemTxResult sgi_hub_ii_packet_write(void *opaque, hwaddr addr,
                                           uint64_t data, unsigned size,
                                           MemTxAttrs attrs)
{
    SGIHubState *s = opaque;
    uint8_t bytes[8];
    hwaddr target;

    trace_sgi_hub_ii_packet_access(addr, size, true);
    if (s->unpowered) {
        return MEMTX_DECODE_ERROR;
    }
    if (!sgi_hub_ii_inbound_target(s, addr, size, true, &target)) {
        return MEMTX_ERROR;
    }
    stq_be_p(bytes, data);
    return address_space_write(&s->ii_inbound_as, target, attrs,
                               bytes + 8 - size, size);
}

static const MemoryRegionOps sgi_hub_ii_packet_ops = {
    .read_with_attrs = sgi_hub_ii_packet_read,
    .write_with_attrs = sgi_hub_ii_packet_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * A peer's programmed I/O to this Hub's widget number. The short widget
 * offsets are unresolved, so this answers only the one peer access with
 * evidence, IRIX's
 * four-byte identification read at offset 4, from the identification
 * register. That alias is an approximation, not established hardware
 * behavior. Every other access fails the way an unsupported request
 * does, as a bus error for the processor that made it, rather than
 * inventing a value or stopping the machine.
 */
static MemTxResult sgi_hub_ii_widget_access(SGIHubState *s, hwaddr addr,
                                            uint64_t *data, unsigned size,
                                            bool is_write, MemTxAttrs attrs)
{
    assert(bql_locked());
    if (!is_write && addr == SGI_HUB_WIDGET_ID_DATA && size == 4) {
        return memory_region_dispatch_read(&s->regs,
                                           HUB_IO_WIDGET_ID + addr, data,
                                           MO_32 | MO_BE, attrs);
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-hub: unsupported %u-byte peer %s at 0x%" HWADDR_PRIx
                  " on the Hub's widget face\n", size,
                  is_write ? "write" : "read", addr);
    if (data) {
        *data = 0;
    }
    return MEMTX_ERROR;
}

static MemTxResult sgi_hub_ii_widget_read(void *opaque, hwaddr addr,
                                          uint64_t *data, unsigned size,
                                          MemTxAttrs attrs)
{
    return sgi_hub_ii_widget_access(opaque, addr, data, size, false, attrs);
}

static MemTxResult sgi_hub_ii_widget_write(void *opaque, hwaddr addr,
                                           uint64_t data, unsigned size,
                                           MemTxAttrs attrs)
{
    return sgi_hub_ii_widget_access(opaque, addr, NULL, size, true, attrs);
}

static const MemoryRegionOps sgi_hub_ii_widget_ops = {
    .read_with_attrs = sgi_hub_ii_widget_read,
    .write_with_attrs = sgi_hub_ii_widget_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * A big window whose entry selects I/O space issues a widget-addressed
 * access, a widget number and an offset within that widget's slice of
 * the XIO space, the shape a memory-space window decodes too. On the
 * link it becomes a packet into the I/O view: bit 47 set above the
 * offset, the destination widget in bits 51:48. That space selection
 * supplies the I/O class is inferred from the firmware's peer identity
 * probe.
 */
static bool sgi_hub_ii_io_out_packet(SGIHubState *s, hwaddr addr,
                                     unsigned size, bool write,
                                     hwaddr *packet)
{
    unsigned int widget = addr >> s->xio_widget_shift;
    uint64_t offset = addr & ((1ULL << s->xio_widget_shift) - 1);

    if (!s->ii_connected || !size ||
        size > (1ULL << s->xio_widget_shift) - offset) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-hub: unsupported I/O-space %s at 0x%" HWADDR_PRIx
                      " size %u%s\n", write ? "write" : "read", addr, size,
                      s->ii_connected ? "" : " with no XIO link");
        return false;
    }
    *packet = ((uint64_t)widget << SGI_XIO_PACKET_ADDRESS_BITS) |
              SGI_HUB_XIO_IO_VIEW | offset;
    return true;
}

static MemTxResult sgi_hub_ii_io_out_read(void *opaque, hwaddr addr,
                                          uint64_t *data, unsigned size,
                                          MemTxAttrs attrs)
{
    SGIHubState *s = opaque;
    uint8_t bytes[8] = { 0 };
    MemTxResult result;
    hwaddr packet;

    *data = 0;
    if (!sgi_hub_ii_io_out_packet(s, addr, size, false, &packet)) {
        return MEMTX_ERROR;
    }
    result = address_space_read(&s->ii_peer_packets_as, packet, attrs,
                                bytes + 8 - size, size);
    *data = ldq_be_p(bytes);
    return result;
}

static MemTxResult sgi_hub_ii_io_out_write(void *opaque, hwaddr addr,
                                           uint64_t data, unsigned size,
                                           MemTxAttrs attrs)
{
    SGIHubState *s = opaque;
    uint8_t bytes[8];
    hwaddr packet;

    if (!sgi_hub_ii_io_out_packet(s, addr, size, true, &packet)) {
        return MEMTX_ERROR;
    }
    stq_be_p(bytes, data);
    return address_space_write(&s->ii_peer_packets_as, packet, attrs,
                               bytes + 8 - size, size);
}

static const MemoryRegionOps sgi_hub_ii_io_out_ops = {
    .read_with_attrs = sgi_hub_ii_io_out_read,
    .write_with_attrs = sgi_hub_ii_io_out_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * Take the link peer's faces. A crossbar port's processor face already
 * carries the destination widget at this Hub's own widget stride, so
 * it fills the whole XIO space; a leaf peer accepts every destination,
 * so it answers at every widget number but the Hub's own, which the
 * processor reaches as its own registers instead.
 */
static bool sgi_hub_ii_connect(SGIHubState *s, const SGIXioPeer *peer,
                               Error **errp)
{
    uint64_t widget_size = 1ULL << s->xio_widget_shift;
    unsigned int widget;

    if (s->ii_connected) {
        error_setg(errp, "the Hub's I/O interface (II) is already connected");
        return false;
    }
    if (!s->xio || !peer->cpu_face || !peer->packet_fabric) {
        error_setg(errp, "the Hub's I/O interface (II) needs its XIO space "
                   "and a peer that takes programmed I/O and packets");
        return false;
    }
    for (widget = 0; widget < SGI_HUB_XIO_WIDGETS; widget++) {
        g_autofree char *name = NULL;
        uint64_t size;
        hwaddr offset;

        if (peer->switched ? widget != 0 : widget == SGI_HUB_XIO_WIDGET) {
            continue;
        }
        name = g_strdup_printf("sgi-hub.ii.peer-widget%u", widget);
        offset = peer->switched ? 0 : (hwaddr)widget << s->xio_widget_shift;
        size = MIN(memory_region_size(peer->cpu_face),
                   peer->switched ? memory_region_size(s->xio) : widget_size);
        memory_region_init_alias(&s->ii_peer_widget[widget], OBJECT(s), name,
                                 peer->cpu_face, 0, size);
        memory_region_add_subregion(s->xio, offset, &s->ii_peer_widget[widget]);
    }
    address_space_init(&s->ii_peer_packets_as, peer->packet_fabric,
                       "sgi-hub.ii.peer-packets");
    s->ii_connected = true;
    return true;
}

static void sgi_hub_realize(DeviceState *dev, Error **errp)
{
    SGIHubState *s = SGI_HUB(dev);
    uint32_t unknown_population;
    unsigned int n;

    /*
     * Decode binary searches the table, so an entry added out of order would
     * silently stop being found.
     */
    for (n = 1; n < ARRAY_SIZE(sgi_hub_registers); n++) {
        assert(sgi_hub_registers[n - 1].offset < sgi_hub_registers[n].offset);
    }
    sgi_hub_assert_hot_reads_match_the_table();

    if (!s->xio) {
        error_setg(errp, "the Hub needs the XIO space its big windows "
                   "translate into");
        return;
    }
    if (s->onewire_serial & ~MD_ONEWIRE_SERIAL_MASK) {
        error_setg(errp, "the Hub one-wire serial 0x%" PRIx64
                   " does not fit in 48 bits", s->onewire_serial);
        return;
    }
    unknown_population = s->population & ~SGI_HUB_POPULATION_ALL;
    if (unknown_population) {
        error_setg(errp, "Hub population has unknown bits 0x%x",
                   unknown_population);
        return;
    }
    if (s->onewire_kind > SGI_HUB_ONEWIRE_BLANK_DS2505) {
        error_setg(errp, "Hub one-wire kind %u is unsupported",
                   s->onewire_kind);
        return;
    }
    if ((s->population & SGI_HUB_POPULATION_ELSC) &&
        !(s->population & SGI_HUB_POPULATION_I2C_CONTROLLER)) {
        error_setg(errp, "Hub ELSC requires I2C");
        return;
    }
    if ((s->population & SGI_HUB_POPULATION_ELSC) &&
        (!s->i2c_elsc_addr || s->i2c_elsc_addr > 0x7f)) {
        error_setg(errp, "Hub ELSC needs a nonzero seven-bit I2C address");
        return;
    }
    if (s->i2c_nvram_pages &&
        !(s->population & SGI_HUB_POPULATION_I2C_CONTROLLER)) {
        error_setg(errp, "Hub I2C NVRAM requires I2C");
        return;
    }
    if (s->i2c_nvram_pages &&
        (!s->i2c_nvram_first_addr || s->i2c_nvram_first_addr > 0x7f ||
         s->i2c_nvram_pages > 0x80 - s->i2c_nvram_first_addr)) {
        error_setg(errp, "Hub I2C NVRAM needs consecutive seven-bit "
                   "addresses");
        return;
    }
    if (s->i2c_nvram_pages && s->i2c_nvram_pages != SGI_ELSC_NVRAM_BLOCKS) {
        error_setg(errp, "Hub I2C NVRAM is one store of %u pages",
                   SGI_ELSC_NVRAM_BLOCKS);
        return;
    }
    if (s->ni_revision > NI_STATUS_REVISION_MAX) {
        error_setg(errp, "the Hub NI revision is a four-bit field, so at "
                         "most %u", NI_STATUS_REVISION_MAX);
        return;
    }
    if (s->widget_revision > IO_WIDGET_ID_REVISION_MAX) {
        error_setg(errp, "the Hub widget revision is a four-bit field, so "
                         "at most %u", IO_WIDGET_ID_REVISION_MAX);
        return;
    }
    if (s->xio_widget_shift != SGI_HUB_XIO_WIDGET_SHIFT) {
        error_setg(errp, "the Hub's XIO space gives each widget 16 GB, so "
                   "its widget stride is %u bits", SGI_HUB_XIO_WIDGET_SHIFT);
        return;
    }
    if (!s->net_peer_count) {
        error_setg(errp, "the Hub needs every Hub in the machine, itself "
                         "included, to size and aim its claim aliases");
        return;
    }
    if (s->stride >= s->net_peer_count) {
        error_setg(errp, "the Hub's own stride %u is not one of its %u "
                         "net peers", s->stride, s->net_peer_count);
        return;
    }
    if (s->net_peers[s->stride] != s) {
        error_setg(errp, "the Hub's own stride %u names a different Hub "
                         "among its net peers", s->stride);
        return;
    }
    if (!s->claim_target || !s->claim_node_shift || !s->claim_space_shift) {
        error_setg(errp, "the Hub needs the canonical map and its node and "
                         "space geometry to claim node-qualified strides");
        return;
    }
    for (n = 0; n < SGI_HUB_CLAIM_VIEWS; n++) {
        if (sgi_hub_claim_view_present(s, n) && !s->claim_view[n]) {
            error_setg(errp, "the Hub needs a claim container for each of "
                             "its %u processors' views and for its own",
                       s->cpus);
            return;
        }
    }

    memory_region_init_io(&s->regs, OBJECT(dev), &sgi_hub_ops, s,
                          "sgi-hub.regs", SGI_HUB_WINDOW_SIZE);
    /*
     * Each access takes the BQL, and the reentrancy guard this drops,
     * unless it can do without (sgi_hub_read()).
     */
    memory_region_enable_lockless_io(&s->regs);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->regs);
    /*
     * The engines address memory as a processor does, by programmed node
     * number through the claim layer, minus the per-processor pieces: their
     * space is the device view and nothing else.
    */
    address_space_init(&s->bte_as, s->claim_view[SGI_HUB_DEVICE_VIEW],
                       "sgi-hub.bte");

    /*
     * The I/O interface decodes an inbound packet into the same engine
     * view, and answers the peer identity probe from this Hub's own
     * network-interface status register.
     */
    address_space_init(&s->ii_inbound_as, s->claim_view[SGI_HUB_DEVICE_VIEW],
                       "sgi-hub.ii.inbound");
    /*
     * A memory-view address goes into that view unchanged, with nothing to
     * check on the way, so the face maps it there directly: a transfer
     * resolves to RAM with no inbound callback, and node-qualified routing
     * stays the claim layer's.
     */
    memory_region_init_alias(&s->ii_packet_memory, OBJECT(dev),
                             "sgi-hub.ii.packet-memory",
                             s->claim_view[SGI_HUB_DEVICE_VIEW], 0,
                             SGI_HUB_II_MEMORY_ALIAS_SIZE);
    memory_region_add_subregion_overlap(&s->ii_packet_face, 0,
                                        &s->ii_packet_memory, 1);
    memory_region_init_alias(&s->ii_local_register_view, OBJECT(dev),
                             "sgi-hub.ii.local-register-view", &s->regs,
                             SGI_HUB_XIO_NI_STATUS, 8);
    address_space_init(&s->ii_local_registers_as, &s->ii_local_register_view,
                       "sgi-hub.ii.local-registers");

    if (!sgi_hub_init_processor_paths(s, errp)) {
        return;
    }

    if (s->junk_uart_present) {
        DeviceState *uart;

        object_initialize_child(OBJECT(dev), "uart", &s->junk_uart,
                                TYPE_SERIAL_MM);
        uart = DEVICE(&s->junk_uart);
        qdev_prop_set_uint8(uart, "regshift", HUB_MD_JUNKUART_REGSHIFT);
        qdev_prop_set_uint32(uart, "baudbase", HUB_MD_JUNKUART_CLOCK);
        qdev_prop_set_chr(uart, "chardev", s->junk_uart_chr);
        /* The vmstate identity serial_mm_init() gave the port. */
        qdev_set_legacy_instance_id(uart, HUB_MD_JUNKUART_BASE, 2);
        qdev_prop_set_uint8(uart, "endianness", DEVICE_BIG_ENDIAN);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->junk_uart), errp)) {
            return;
        }
        /* A subregion of s->regs, so both the machine's mappings reach it. */
        memory_region_add_subregion(
            &s->regs, HUB_MD_JUNKUART_BASE,
            sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->junk_uart), 0));
    }

    if (s->population & SGI_HUB_POPULATION_I2C_CONTROLLER) {
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->i2c), errp)) {
            return;
        }
        /* Above the Hub registers, so these bytes reach the controller. */
        memory_region_add_subregion_overlap(
            &s->regs, s->i2c_controller_offset,
            sysbus_mmio_get_region(SYS_BUS_DEVICE(&s->i2c), 0), 1);
    } else {
        object_unparent(OBJECT(&s->i2c));
    }

    /*
     * The module system controller (MSC): a real board on the same I2C bus,
     * not something the Hub reaches through a window, so an ordinary
     * addressed slave on the chip's own bus is nearly the whole of the
     * wiring. It also needs to know how many processors' arbitration signals
     * to rotate through (this node's own populated count), and the chardev
     * behind its AUX serial port. The machine resolves that backend and hands
     * it in through the elsc-chardev property, because every tower has its
     * own physical AUX connector and only the machine knows which -serial
     * index this node's connector answers to; a Hub that resolved an index
     * itself would claim the same backend once per node. NULL is a connector
     * with no cable, exactly like real hardware. The firmware redirects its
     * console to this port after a failed power-on diagnostic; the IRIX
     * console (console=d) is IOC3 serial A, not this one.
    */
    if (s->population & SGI_HUB_POPULATION_ELSC) {
        I2CSlave *elsc = i2c_slave_new(TYPE_SGI_ELSC, s->i2c_elsc_addr);

        object_property_add_child(OBJECT(s), "elsc", OBJECT(elsc));
        qdev_prop_set_uint32(DEVICE(elsc), "num-cpus", s->cpus);
        qdev_prop_set_uint32(DEVICE(elsc), "cpu-base", s->cpu_base);
        qdev_prop_set_bit(DEVICE(elsc), "arbitration", !s->slave_module);
        qdev_prop_set_uint8(DEVICE(elsc), "dip-switches",
                            s->elsc_dip_switches);
        qdev_prop_set_uint32(DEVICE(elsc), "start-delay-ms",
                             s->elsc_start_delay_ms);
        qdev_prop_set_chr(DEVICE(elsc), "chardev", s->elsc_chr);
        s->elsc = SGI_ELSC(elsc);
        if (!i2c_slave_realize_and_unref(elsc, s->i2c.bus, errp)) {
            s->elsc = NULL;
            return;
        }
    }

    /*
     * The controller's 2 KiB configuration NVRAM: one store answering eight
     * I2C addresses of one 256-byte block each (hw/nvram/sgi-elsc-nvram.c).
     */
    if (s->i2c_nvram_pages) {
        I2CSlave *nvram = i2c_slave_new(TYPE_SGI_ELSC_NVRAM,
                                        s->i2c_nvram_first_addr);

        object_property_add_child(OBJECT(s), "nvram", OBJECT(nvram));
        qdev_prop_set_uint8(DEVICE(nvram), "config", s->i2c_nvram_config);
        qdev_prop_set_uint8(DEVICE(nvram), "module", s->i2c_nvram_module);
        qdev_prop_set_uint8(DEVICE(nvram), "clock", s->i2c_nvram_clock);
        if (s->i2c_nvram_drive &&
            !object_property_set_str(OBJECT(nvram), "drive",
                                     s->i2c_nvram_drive, errp)) {
            object_unparent(OBJECT(nvram));
            object_unref(OBJECT(nvram));
            return;
        }
        if (!i2c_slave_realize_and_unref(nvram, s->i2c.bus, errp)) {
            return;
        }
    }

    /*
     * Each list is indexed by processor slice, so a consumer names its line.
     */
    qdev_init_gpio_out_named(dev, s->bank_irq[0], "bank0",
                             SGI_HUB_PROCESSORS);
    qdev_init_gpio_out_named(dev, s->bank_irq[1], "bank1",
                             SGI_HUB_PROCESSORS);
    qdev_init_gpio_out_named(dev, s->rt_irq, "rt", SGI_HUB_PROCESSORS);
    qdev_init_gpio_out_named(dev, s->prof_irq, "prof", SGI_HUB_PROCESSORS);

    /*
     * The MicroLAN wire and the PIMM record part hanging off it, hung here
     * and never again. An EPROM keeps its contents across a reset. Rebuilding
     * a part's bytes on every reset would not match the hardware.
     * Those bytes are the part's own migrated state as well, and state with
     * one owner wants one writer. Reaching into a child device's storage from
     * a parent's reset is the wrong shape whichever order the phases run in,
     * and they run in the safe one: hw/core/resettable.c holds children
     * before the object itself, so the ordering was never the hazard. The
     * generic Hub remains erased; a machine stores the record of whatever
     * its node carries there, the Origin 200's PIMM or the Origin 2000's
     * IP27 node board.
    */
    s->onewire_bus = onewire_create_bus(dev, "onewire");
    if (s->onewire_kind == SGI_HUB_ONEWIRE_BLANK_DS2505) {
        DeviceState *part = qdev_new(TYPE_ONEWIRE_DS2505);

        object_property_add_child(OBJECT(dev), "onewire-part", OBJECT(part));
        qdev_prop_set_uint8(part, "family", MD_ONEWIRE_ROM_FAMILY);
        qdev_prop_set_uint64(part, "serial", s->onewire_serial);
        if (s->has_board_record) {
            ds2505_set_image(part, s->board_record, sizeof(s->board_record));
        }
        if (!qdev_realize_and_unref(part, BUS(s->onewire_bus), errp)) {
            return;
        }
    }

    for (n = 0; n < SGI_HUB_PROCESSORS; n++) {
        s->rt_line[n].hub = s;
        s->rt_line[n].index = n;
        s->rt_timer[n] = timer_new_ns(QEMU_CLOCK_VIRTUAL, sgi_hub_rt_expire,
                                      &s->rt_line[n]);
    }
    s->prof_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sgi_hub_prof_expire, s);
    s->pi_rt_park_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL,
                                       sgi_hub_rt_park_expire, s);

    memory_region_init(&s->bwin, OBJECT(dev), "sgi-hub.bigwin",
                       SGI_HUB_BWIN_TOTAL);
    memory_region_init_io(&s->bwin_empty, OBJECT(dev), &sgi_hub_bwin_empty_ops,
                          s, "sgi-hub.bigwin.empty", SGI_HUB_BWIN_TOTAL);
    memory_region_add_subregion_overlap(&s->bwin, 0, &s->bwin_empty, -1);
    for (n = 0; n < SGI_HUB_BWIN_ENTRIES; n++) {
        char *name = g_strdup_printf("sgi-hub.bigwin%u", n);

        memory_region_init_alias(&s->bwin_window[n], OBJECT(dev), name,
                                 s->xio, 0, SGI_HUB_BWIN_SIZE);
        memory_region_add_subregion(&s->bwin, (hwaddr)n * SGI_HUB_BWIN_SIZE,
                                    &s->bwin_window[n]);
        memory_region_init_alias(&s->bwin_io_window[n], OBJECT(dev), name,
                                 &s->ii_io_out, 0, SGI_HUB_BWIN_SIZE);
        memory_region_set_enabled(&s->bwin_io_window[n], false);
        memory_region_add_subregion_overlap(&s->bwin,
                                            (hwaddr)n * SGI_HUB_BWIN_SIZE,
                                            &s->bwin_io_window[n], 0);
        g_free(name);
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->bwin);

    /*
     * The claim overlays, disabled until this Hub's own first walk aims them
     * (the PAM idiom: pre-created alternatives, switched, never recreated).
     * One error floor per view and space covers every node number's stride,
     * so an unclaimed stride fails rather than falling through to the static
     * placement; one alias per peer Hub moves to wherever that peer's number
     * is.
    */
    memory_region_transaction_begin();
    for (n = 0; n < SGI_HUB_CLAIM_VIEWS; n++) {
        const char *view_name = n == SGI_HUB_DEVICE_VIEW ? "engines" : "cpu";
        unsigned int space, i;

        if (!sgi_hub_claim_view_present(s, n)) {
            continue;
        }
        for (space = 0; space < SGI_HUB_CLAIM_SPACES; space++) {
            hwaddr space_base = (hwaddr)space << s->claim_space_shift;
            uint64_t size = 1ULL << s->claim_node_shift;
            char *name;

            name = g_strdup_printf("sgi-hub.claim.%s%u.space%u.error",
                                   view_name, n, space);
            memory_region_init_io(&s->claim_error[n][space], OBJECT(dev),
                                  &sgi_hub_claim_error_ops, s, name,
                                  (uint64_t)SGI_HUB_NET_NUMBERS <<
                                  s->claim_node_shift);
            /*
             * An engine's transfer that lands on the floor re-enters this Hub
             * from inside the register write that launched it. The floor
             * holds no state the re-entrancy guard could protect, so the
             * guard is lifted for it alone; the register region keeps it.
            */
            s->claim_error[n][space].disable_reentrancy_guard = true;
            memory_region_add_subregion_overlap(s->claim_view[n], space_base,
                                                &s->claim_error[n][space], 0);
            g_free(name);

            s->claim_alias[n][space] = g_new0(MemoryRegion, s->net_peer_count);
            for (i = 0; i < s->net_peer_count; i++) {
                MemoryRegion *alias = &s->claim_alias[n][space][i];

                name = g_strdup_printf(
                    "sgi-hub.claim.%s%u.space%u.peer%u",
                    view_name, n, space, i);
                memory_region_init_alias(alias, OBJECT(dev), name,
                                         s->claim_target, space_base, size);
                memory_region_set_enabled(alias, false);
                memory_region_add_subregion_overlap(s->claim_view[n],
                                                    space_base, alias, 1);
                g_free(name);
            }
        }
    }
    memory_region_transaction_commit();
    s->claim_ready = true;
    sgi_hub_net_changed(s);
}

/* The overlays and the engines' space go with the device. */
static void sgi_hub_unrealize(DeviceState *dev)
{
    SGIHubState *s = SGI_HUB(dev);
    unsigned int view, space, i;

    sgi_hub_rt_hold_reset(s);
    s->claim_ready = false;
    address_space_destroy(&s->bte_as);
    if (s->pi_io_installed) {
        for (i = 0; i < s->cpus; i++) {
            /* The machine placed it; take it back out of that view. */
            if (s->pi_io[i].container) {
                memory_region_del_subregion(s->pi_io[i].container,
                                            &s->pi_io[i]);
            }
            sgi_pio_forward_destroy(&s->pi_forward[i]);
            address_space_destroy(&s->pi_view_as[i]);
        }
        s->pi_io_installed = false;
    }
    /* Embedded and on the system bus: see bedrock_unrealize(). */
    if (s->junk_uart_present) {
        object_unparent(OBJECT(&s->junk_uart));
    }
    if (s->population & SGI_HUB_POPULATION_I2C_CONTROLLER) {
        object_unparent(OBJECT(&s->i2c));
    }
    memory_region_del_subregion(&s->ii_packet_face, &s->ii_packet_memory);
    object_unparent(OBJECT(&s->ii_packet_memory));
    address_space_destroy(&s->ii_inbound_as);
    address_space_destroy(&s->ii_local_registers_as);
    if (s->ii_connected) {
        address_space_destroy(&s->ii_peer_packets_as);
    }
    for (view = 0; view < SGI_HUB_CLAIM_VIEWS; view++) {
        if (!sgi_hub_claim_view_present(s, view)) {
            continue;
        }
        for (space = 0; space < SGI_HUB_CLAIM_SPACES; space++) {
            for (i = 0; i < s->net_peer_count; i++) {
                MemoryRegion *alias = &s->claim_alias[view][space][i];

                memory_region_del_subregion(s->claim_view[view], alias);
                object_unparent(OBJECT(alias));
            }
            g_free(s->claim_alias[view][space]);
            s->claim_alias[view][space] = NULL;
            memory_region_del_subregion(s->claim_view[view],
                                        &s->claim_error[view][space]);
            object_unparent(OBJECT(&s->claim_error[view][space]));
        }
    }
}

static int sgi_hub_post_load(void *opaque, int version_id);

/*
 * A withheld withdrawal is a comparator write the guest has made, so the
 * saved state must show it. The hold itself is host scheduling and is not
 * carried; landing the value here leaves the destination the register
 * contents a machine with no hold would have had.
*/
static int sgi_hub_pre_save(void *opaque)
{
    SGIHubState *s = opaque;
    unsigned int n;

    for (n = 0; n < SGI_HUB_PROCESSORS; n++) {
        sgi_hub_rt_flush_withheld(s, n);
    }
    return 0;
}

static bool sgi_hub_gfx_owed_needed(void *opaque)
{
    SGIHubState *s = opaque;

    for (unsigned int i = 0; i < ARRAY_SIZE(s->gfx_owed); i++) {
        if (s->gfx_owed[i]) {
            return true;
        }
    }
    return false;
}

static const VMStateDescription vmstate_sgi_hub_gfx_owed = {
    .name = "sgi-hub/gfx-owed",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = sgi_hub_gfx_owed_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(gfx_owed, SGIHubState, 16),
        VMSTATE_END_OF_LIST()
    }
};

static bool sgi_hub_rt_parked_needed(void *opaque)
{
    SGIHubState *s = opaque;

    return s->pi_rt_parked[0] || s->pi_rt_parked[1];
}

/* Names the halted processor, which the processor's own state cannot. */
static const VMStateDescription vmstate_sgi_hub_rt_parked = {
    .name = "sgi-hub/rt-parked",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = sgi_hub_rt_parked_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL_ARRAY(pi_rt_parked, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_sgi_hub = {
    .name = "sgi-hub",
    .version_id = 33,
    .minimum_version_id = 33,
    .pre_save = sgi_hub_pre_save,
    .post_load = sgi_hub_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(pi_region_present, SGIHubState),
        VMSTATE_UINT8_ARRAY(pi_cpu_enable, SGIHubState, 2),
        VMSTATE_INT64(pi_rt_origin_ns, SGIHubState),
        VMSTATE_UINT64_ARRAY(pi_rt_compare, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_UINT8_ARRAY(pi_rt_pending, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_UINT8_ARRAY(pi_rt_enable, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_TIMER_PTR_ARRAY(rt_timer, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_UINT64(pi_prof_compare, SGIHubState),
        VMSTATE_UINT8_ARRAY(pi_prof_pending, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_UINT8_ARRAY(pi_prof_enable, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_TIMER_PTR(prof_timer, SGIHubState),
        VMSTATE_UINT32(pi_calias_size, SGIHubState),
        VMSTATE_UINT64_ARRAY(pi_int_pend, SGIHubState, 2),
        VMSTATE_BOOL(pi_int_pend1_primary_credit, SGIHubState),
        VMSTATE_UINT64_ARRAY(pi_int_mask, SGIHubState, 4),
        VMSTATE_UINT64(ni_status, SGIHubState),
        VMSTATE_UINT32(ni_meta_route_written, SGIHubState),
        VMSTATE_UINT16(ni_local_route_written, SGIHubState),
        VMSTATE_UINT64_ARRAY(ni_scratch, SGIHubState, 2),
        VMSTATE_UINT64(ni_vector, SGIHubState),
        VMSTATE_UINT64(ni_vector_data, SGIHubState),
        VMSTATE_UINT64(ni_vector_status, SGIHubState),
        VMSTATE_UINT64(ni_return_vector, SGIHubState),
        VMSTATE_UINT64(ni_vector_read_data, SGIHubState),
        VMSTATE_UINT64(ni_port_parms, SGIHubState),
        VMSTATE_UINT64(ni_port_error, SGIHubState),
        VMSTATE_UINT64_ARRAY(ni_ageing, SGIHubState, HUB_NI_AGEING_COUNT),
        VMSTATE_UINT64(ni_io_protect, SGIHubState),
        VMSTATE_UINT64(ni_protection, SGIHubState),
        VMSTATE_UINT64(ni_diag_parms, SGIHubState),
        VMSTATE_UINT8_ARRAY(ni_meta_route, SGIHubState, SGI_HUB_META_ROUTES),
        VMSTATE_UINT8_ARRAY(ni_local_route, SGIHubState, SGI_HUB_LOCAL_ROUTES),
        VMSTATE_UINT64(io_link_status, SGIHubState),
        VMSTATE_UINT64(io_widget_control, SGIHubState),
        VMSTATE_UINT64(io_xtalk_timeout, SGIHubState),
        VMSTATE_UINT64(io_xtalk_prescale, SGIHubState),
        VMSTATE_UINT32_ARRAY(io_bwin, SGIHubState, SGI_HUB_BWIN_ENTRIES),
        VMSTATE_UINT64_ARRAY(io_scratch, SGIHubState, 2),
        VMSTATE_UINT64_ARRAY(md_perf_cnt, SGIHubState, SGI_HUB_MD_PERF_CNTS),
        VMSTATE_UINT64(md_config, SGIHubState),
        VMSTATE_UINT64(md_onewire, SGIHubState),
        VMSTATE_INT64(md_onewire_deadline_ns, SGIHubState),
        VMSTATE_UINT64_ARRAY(pi_err_spool, SGIHubState, 2),
        VMSTATE_UINT32_ARRAY(pi_err_mask, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_UINT8(pi_err_spool_size, SGIHubState),
        VMSTATE_UINT64_ARRAY(pi_err_status0, SGIHubState, SGI_HUB_PROCESSORS),
        VMSTATE_UINT64(pi_rt_local_ctrl, SGIHubState),
        VMSTATE_BOOL(pi_rt_alive_seen, SGIHubState),
        VMSTATE_STRUCT(pi_gfx, SGIHubState, 0, vmstate_sgi_pi_gfx, SGIPIGfx),
        VMSTATE_UINT32_ARRAY(io_gfx_init, SGIHubState, 2),
        /* The registers are the whole of an engine's state. */
        VMSTATE_UINT64_ARRAY(bte_length, SGIHubState, SGI_HUB_BTES),
        VMSTATE_UINT64_ARRAY(bte_source, SGIHubState, SGI_HUB_BTES),
        VMSTATE_UINT64_ARRAY(bte_dest, SGIHubState, SGI_HUB_BTES),
        VMSTATE_UINT64_ARRAY(bte_control, SGIHubState, SGI_HUB_BTES),
        VMSTATE_UINT64_ARRAY(bte_notify, SGIHubState, SGI_HUB_BTES),
        VMSTATE_UINT64_ARRAY(bte_interrupt, SGIHubState, SGI_HUB_BTES),
        /*
         * The level the wire sampled in the slot now running, which is this
         * master's own state: it is what the timer reports when the slot's
         * deadline arrives. The responder's protocol state belongs to the
         * part on the bus and travels in the part's own section.
         */
        VMSTATE_BOOL(onewire_level, SGIHubState),
        VMSTATE_UINT64(io_local_access, SGIHubState),
        VMSTATE_UINT64(io_outbound_access, SGIHubState),
        VMSTATE_UINT64(io_inbound_access, SGIHubState),
        VMSTATE_UINT64(io_device_error_mask, SGIHubState),
        VMSTATE_UINT64(io_int_dest, SGIHubState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_sgi_hub_gfx_owed,
        &vmstate_sgi_hub_rt_parked,
        NULL
    }
};

/* The windows' aim is re-derived from the restored entries. */
static int sgi_hub_post_load(void *opaque, int version_id)
{
    SGIHubState *s = opaque;
    unsigned int n;

    /* A round-robin halt is host scheduling: the destination runs on. */
    for (n = 0; n < SGI_HUB_PROCESSORS; n++) {
        if (s->pi_rt_parked[n]) {
            if (!sgi_hub_cpu(s, n)) {
                return -EINVAL;
            }
            sgi_hub_cpu_unhalt(sgi_hub_cpu(s, n), RUN_ON_CPU_HOST_PTR(s));
        }
    }
    sgi_hub_rt_hold_reset(s);
    if (s->ni_port_error & ~NI_PORT_ERROR_MASK) {
        return -EINVAL;
    }

    /*
     * Each re-derivation below commits its own region changes (one per big
     * window, one per Hub the fabric flood reaches, one for the cached
     * alias), and every commit re-renders the flat view of every address
     * space in the machine. That was most of an incoming load's time. One
     * transaction defers them to a single commit. Until it commits, an
     * access through an address space would resolve against the old view;
     * nothing inside makes one. The big windows, the cached alias and the
     * fabric flood (link bits, Router port state, every Hub's claim
     * aliases) only move, resize and gate regions and set register state.
     */
    memory_region_transaction_begin();
    for (n = 0; n < SGI_HUB_BWIN_ENTRIES; n++) {
        sgi_hub_bwin_follow(s, n);
    }
    /*
     * The fabric's maps re-derive from the just-restored programmed number. A
     * map also depends on every other endpoint's number, which may not have
     * loaded yet; the recompute in whichever Hub's section loads last
     * leaves every map aimed by restored state.
    */
    sgi_hub_report_number(s);
    /* The nameless low windows re-derive from the restored size code. */
    sgi_hub_calias_update(s);
    memory_region_transaction_commit();
    /*
     * Re-driving outputs from post_load is sound here only because each
     * drives an idempotent level input on the CPU, whose cause bits migrate
     * with it; an edge-detecting consumer would not converge.
    */
    sgi_hub_update_irq(s);
    return 0;
}

static const Property sgi_hub_properties[] = {
    DEFINE_PROP_UINT32("nasid", SGIHubState, nasid, 0),
    DEFINE_PROP_UINT8("slot-bits", SGIHubState, slot_bits,
                      SGI_HUB_SLOT_BITS_UNDRIVEN),
    DEFINE_PROP_BOOL("slave-module", SGIHubState, slave_module, false),
    DEFINE_PROP_LINK("net-cable", SGIHubState, net_cable, TYPE_SGI_NET_CABLE,
                     SGINetCableState *),
    DEFINE_PROP_UINT32("stride", SGIHubState, stride, 0),
    DEFINE_PROP_UINT32("cpus", SGIHubState, cpus, 1),
    DEFINE_PROP_UINT8("ni-revision", SGIHubState, ni_revision, 3),
    DEFINE_PROP_UINT8("widget-revision", SGIHubState, widget_revision, 1),
    DEFINE_PROP_UINT8("elsc-dip-switches", SGIHubState,
                      elsc_dip_switches, 0),
    DEFINE_PROP_UINT32("elsc-start-delay-ms", SGIHubState,
                       elsc_start_delay_ms, 0),
    DEFINE_PROP_UINT32("cpu-base", SGIHubState, cpu_base, 0),
    DEFINE_PROP_UINT64("onewire-serial", SGIHubState, onewire_serial,
                       SGI_SYNTHETIC_ONEWIRE_SERIAL('N', 0)),
    DEFINE_PROP_UINT32("population", SGIHubState, population,
                       SGI_HUB_POPULATION_ALL),
    DEFINE_PROP_UINT64("i2c-controller-offset", SGIHubState,
                       i2c_controller_offset, HUB_MD_I2C_BASE),
    DEFINE_PROP_UINT8("i2c-elsc-addr", SGIHubState, i2c_elsc_addr, 0),
    DEFINE_PROP_UINT8("i2c-nvram-first-addr", SGIHubState,
                      i2c_nvram_first_addr, 0),
    DEFINE_PROP_UINT32("i2c-nvram-pages", SGIHubState, i2c_nvram_pages,
                       SGI_ELSC_NVRAM_BLOCKS),
    DEFINE_PROP_STRING("i2c-nvram-drive", SGIHubState, i2c_nvram_drive),
    /* The Hub's embedded controller is the Origin 200 build. */
    DEFINE_PROP_UINT8("i2c-nvram-config", SGIHubState, i2c_nvram_config,
                      SGI_ELSC_NVRAM_CONFIG_AUTO_POWER),
    DEFINE_PROP_UINT8("i2c-nvram-module", SGIHubState, i2c_nvram_module, 0),
    DEFINE_PROP_UINT8("i2c-nvram-clock", SGIHubState, i2c_nvram_clock,
                      SGI_ELSC_NVRAM_CLOCK_FULL),
    DEFINE_PROP_UINT8("onewire-kind", SGIHubState, onewire_kind,
                      SGI_HUB_ONEWIRE_BLANK_DS2505),
    DEFINE_PROP_UINT32("manufacturer", SGIHubState, manufacturer, 0x36),
    DEFINE_PROP_UINT32("xio-widget-shift", SGIHubState,
                       xio_widget_shift, 0),
    DEFINE_PROP_LINK("xio", SGIHubState, xio, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_LINK("cpu-sysmem0", SGIHubState, cpu_sysmem[0],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("cpu-sysmem1", SGIHubState, cpu_sysmem[1],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_UINT64("io-space-base", SGIHubState, io_space_base, 0),
    DEFINE_PROP_LINK("claim-view0", SGIHubState, claim_view[0],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("claim-view1", SGIHubState, claim_view[1],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("claim-device-view", SGIHubState,
                     claim_view[SGI_HUB_DEVICE_VIEW], TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_LINK("claim-target", SGIHubState, claim_target,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("calias-window0", SGIHubState, calias_window[0],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("calias-window1", SGIHubState, calias_window[1],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_UINT32("claim-node-shift", SGIHubState, claim_node_shift, 0),
    DEFINE_PROP_UINT32("claim-space-shift", SGIHubState, claim_space_shift, 0),
    DEFINE_PROP_BOOL("junk-uart", SGIHubState, junk_uart_present, false),
    DEFINE_PROP_LINK("elsc-chardev", SGIHubState, elsc_chr,
                     TYPE_CHARDEV, Chardev *),
    DEFINE_PROP_LINK("junk-uart-chardev", SGIHubState, junk_uart_chr,
                     TYPE_CHARDEV, Chardev *),
};

static void sgi_hub_init(Object *obj)
{
    SGIHubState *s = SGI_HUB(obj);

    /*
     * One XIO link, so one line: what the crossbar drives at us. It
     * exists from instance init so a link can wire it before realize.
     */
    qdev_init_gpio_in_named(DEVICE(obj), sgi_hub_link_reset, "link-reset", 1);
    qdev_init_gpio_out_named(DEVICE(obj), s->nmi_irq, "nmi",
                             SGI_HUB_PROCESSORS);
    qdev_init_gpio_out_named(DEVICE(obj), s->soft_reset_irq, "soft-reset",
                             SGI_HUB_PROCESSORS);
    qdev_init_gpio_out_named(DEVICE(obj), &s->machine_restart_irq,
                             "machine-restart", 1);

    object_initialize_child(obj, "i2c", &s->i2c, TYPE_PCF8584);
    seqlock_init(&s->rt_seq);
    s->rt_clk = qdev_init_clock_in(DEVICE(obj), "rt-clk", NULL, NULL, 0);
    clock_set_hz(s->rt_clk, PI_RT_DEFAULT_HZ);

    /*
     * The I/O interface's faces exist from here, so a link can hand them
     * to its peer before this Hub realizes. They consult the Hub's
     * realized state only when an access arrives.
     */
    memory_region_init(&s->ii_packet_face, obj, "sgi-hub.ii.packet",
                       SGI_XIO_PACKET_SIZE);
    memory_region_init_io(&s->ii_packet_decode, obj, &sgi_hub_ii_packet_ops,
                          s, "sgi-hub.ii.packet-decode", SGI_XIO_PACKET_SIZE);
    memory_region_add_subregion(&s->ii_packet_face, 0, &s->ii_packet_decode);
    memory_region_init_io(&s->ii_widget_face, obj, &sgi_hub_ii_widget_ops, s,
                          "sgi-hub.ii.widget", SGI_HUB_II_WIDGET_FACE_SIZE);
    memory_region_init_io(&s->ii_io_out, obj, &sgi_hub_ii_io_out_ops, s,
                          "sgi-hub.ii.io-out", SGI_HUB_II_IO_OUT_SIZE);
    /*
     * An inbound packet re-enters this Hub by design -- a Bridge's
     * interrupt write lands on this node's own interrupt-modify register
     * -- and an outbound one can come back through a peer the same way.
     * None of the three holds state the re-entrancy guard could protect,
     * so the guard is lifted for them alone; the register region keeps it.
     */
    s->ii_packet_decode.disable_reentrancy_guard = true;
    s->ii_widget_face.disable_reentrancy_guard = true;
    s->ii_io_out.disable_reentrancy_guard = true;
}

/*
 * ---- The XIO port interface ----
 *
 * The Hub has one XIO port, its I/O interface's, and it is a leaf: a
 * peer's programmed I/O lands on the widget face, and a packet on the
 * inbound decode, with no destination widget in either.
 */

static const char *sgi_hub_xio_port_describe(Object *port, unsigned int index)
{
    return "the Hub's I/O interface (II)";
}

static MemoryRegion *sgi_hub_xio_port_cpu_face(Object *port,
                                               unsigned int index)
{
    return &SGI_HUB(port)->ii_widget_face;
}

static MemoryRegion *sgi_hub_xio_port_packet_face(Object *port,
                                                  unsigned int index)
{
    return &SGI_HUB(port)->ii_packet_face;
}

static bool sgi_hub_xio_port_connect(Object *port, unsigned int index,
                                     const SGIXioPeer *peer, Error **errp)
{
    return sgi_hub_ii_connect(SGI_HUB(port), peer, errp);
}

void sgi_hub_set_net_peers(SGIHubState *s, SGIHubState *const *peers,
                           unsigned int count)
{
    g_assert(!DEVICE(s)->realized);
    g_free(s->net_peers);
    s->net_peers = g_memdup2(peers, count * sizeof(*peers));
    s->net_peer_count = count;
}

static void sgi_hub_finalize(Object *obj)
{
    SGIHubState *s = SGI_HUB(obj);
    unsigned int n;

    for (n = 0; n < SGI_HUB_PROCESSORS; n++) {
        timer_free(s->rt_timer[n]);
    }
    timer_free(s->prof_timer);
    timer_free(s->pi_rt_park_timer);
    g_free(s->net_peers);
}

/* The link's far end takes the warm reset this Hub sends. */
static void sgi_hub_xio_port_reset_output(Object *port, unsigned int index,
                                          qemu_irq target)
{
    SGI_HUB(port)->ii_reset_out = target;
}

/* The far end's link reset reaches the Hub's link state. */
static qemu_irq sgi_hub_xio_port_reset_input(Object *port, unsigned int index)
{
    return qdev_get_gpio_in_named(DEVICE(port), "link-reset", 0);
}

/*
 * The Hub a node number names: this one first, then the machine's other
 * Hubs by the number each was programmed with. The same number on two Hubs
 * (before firmware numbers them) finds the first.
 */
static SGIHubState *sgi_hub_by_number(SGIHubState *s, uint32_t number)
{
    unsigned int i;

    if (number == sgi_hub_programmed_nasid(s)) {
        return s;
    }
    for (i = 0; i < s->net_peer_count; i++) {
        if (s->net_peers[i] &&
            sgi_hub_programmed_nasid(s->net_peers[i]) == number) {
            return s->net_peers[i];
        }
    }
    return NULL;
}

/*
 * A graphics head behind this Hub returned credits: the node-widget map
 * says which node and slot the widget's credits belong to.
 */
static void sgi_hub_return_gfx_credits(Object *obj, unsigned int widget,
                                       uint32_t credits)
{
    SGIHubState *s = SGI_HUB(obj);
    uint64_t map[2] = { s->io_gfx_init[0], s->io_gfx_init[1] };
    SGIPIGfxRoute route;
    SGIHubState *target;

    if (!sgi_pi_gfx_route_hub(map, widget, &route)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-hub: %u graphics credits from "
                      "widget 0x%x match no valid node-widget map entry\n",
                      credits, widget);
        return;
    }
    target = sgi_hub_by_number(s, route.node);
    if (!target) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-hub: %u graphics credits from "
                      "widget 0x%x name node %u, which no Hub carries\n",
                      credits, widget, route.node);
        return;
    }
    sgi_pi_gfx_add_credits(&target->pi_gfx, route.slot, credits, "sgi-hub");
}

/* Owed credits settle at a map rewrite and their repayment is dropped. */
static void sgi_hub_owe_gfx_credits(Object *obj, unsigned int widget,
                                    int32_t credits)
{
    SGIHubState *s = SGI_HUB(obj);
    int64_t owed = (int64_t)s->gfx_owed[widget & 0xf] + credits;

    s->gfx_owed[widget & 0xf] = MAX(owed, 0);
}

static void sgi_hub_repay_gfx_credits(Object *obj, unsigned int widget,
                                      uint32_t credits)
{
    SGIHubState *s = SGI_HUB(obj);
    uint32_t repaid = MIN(credits, s->gfx_owed[widget & 0xf]);

    if (repaid) {
        s->gfx_owed[widget & 0xf] -= repaid;
        sgi_hub_return_gfx_credits(obj, widget, repaid);
    }
    if (repaid < credits) {
        trace_sgi_hub_gfx_repay_settled(widget, credits - repaid);
    }
}

static void sgi_hub_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGIXioPortClass *xpc = SGI_XIO_PORT_CLASS(oc);
    SGINetPortClass *npc = SGI_NET_PORT_CLASS(oc);
    SGIPIGfxClass *gpc = SGI_PI_GFX_CLASS(oc);

    dc->desc = "SGI SN0 Hub ASIC";
    dc->realize = sgi_hub_realize;
    dc->unrealize = sgi_hub_unrealize;
    /*
     * The machine supplies the XIO space, the network cable and the
     * views.
     */
    dc->user_creatable = false;
    dc->vmsd = &vmstate_sgi_hub;
    device_class_set_props(dc, sgi_hub_properties);
    rc->phases.enter = sgi_hub_reset_enter;
    rc->phases.hold = sgi_hub_reset_hold;
    rc->phases.exit = sgi_hub_reset_exit;
    xpc->describe = sgi_hub_xio_port_describe;
    xpc->cpu_face = sgi_hub_xio_port_cpu_face;
    xpc->packet_face = sgi_hub_xio_port_packet_face;
    xpc->connect = sgi_hub_xio_port_connect;
    xpc->reset_input = sgi_hub_xio_port_reset_input;
    xpc->reset_output = sgi_hub_xio_port_reset_output;
    npc->describe = sgi_hub_net_port_describe;
    npc->forwards = sgi_hub_net_port_forwards;
    npc->link_state = sgi_hub_net_port_link_state;
    npc->link_reset = sgi_hub_net_port_link_reset;
    npc->peer_changed = sgi_hub_net_port_peer_changed;
    npc->receive = sgi_hub_net_port_receive;
    npc->record_check_error = sgi_hub_net_port_record_check_error;
    gpc->return_credits = sgi_hub_return_gfx_credits;
    gpc->owe_credits = sgi_hub_owe_gfx_credits;
    gpc->repay_credits = sgi_hub_repay_gfx_credits;
}

static const TypeInfo sgi_hub_types[] = {
    {
        .name = TYPE_SGI_HUB,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(SGIHubState),
        .instance_init = sgi_hub_init,
        .instance_finalize = sgi_hub_finalize,
        .class_init = sgi_hub_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_SGI_XIO_PORT },
            { TYPE_SGI_NET_PORT },
            { TYPE_SGI_PI_GFX },
            { }
        },
    },
};

DEFINE_TYPES(sgi_hub_types)
