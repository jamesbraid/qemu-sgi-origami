/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI SHub 1: the registers the reviewed register notes define or the PROM's
 * reset path needs. Anything else is refused and logged, never answered.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/block/flash.h"
#include "qemu/host-utils.h"
#include "qemu/units.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "hw/core/cpu.h"
#include "hw/ia64/sapic.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-sn2-nasid-target.h"
#include "hw/misc/sgi-xio-port.h"
#include "hw/mips/sgi-net-port.h"
#include "hw/ia64/sgi-shub-regs.h"
#include "hw/ia64/sgi-shub-ii-regs.h"

/* Event bits 29 and 30 (II_INT0, II_INT1); the generated header lacks them. */
#define SHUB_EVENT_OCCURRED_II_INT0_SHIFT 29

typedef enum {
    K_STORE,            /* plain 64-bit storage in a slot */
    K_ELECT_SET,        /* write-only side of the election word */
    K_IPI_INT,
    K_RTC_INT_CONFIG,
    K_RTC_INT_ENABLE,
    K_EVENT,
    K_EVENT_ALIAS,
    K_EVENT_OVERFLOW_ALIAS,
    K_SHUB_ID,
    K_PTC,
    K_INT_CMP,
    K_RTC,
    K_RTC_CTL,
    K_PI_CAM_CONTROL,
    K_PI_CAM_READ,      /* CAM entry words: read 0, no writes */
    K_PIO_WRITE_STATUS,
    K_PIO_WRITE_STATUS_ALIAS,
    K_LED,
    K_CHIP_ID,
    K_WRITE_ONLY,       /* writes accepted and ignored, reads stop */
    K_MBIST_CTL,
    K_CLK_SEL,
    K_BTE_LEN,
    K_BTE_CTL,
    K_SLICE_REC,
    K_SLICE_PRESENT,
    K_PIO_ERR_HOLE,     /* unnamed LB address: a write raises a PIO error */
    K_PI_CREDITS,       /* PI-to-memory credits: reads 8, no writes */
    K_DIR_RESULT,       /* directory-entry read result: reads 0, no writes */
    K_LB_ERROR_SUMMARY, /* local block error summary: reads 0, no writes */
    K_LOCK,
    K_LOCK_STATUS,
    K_LOCK2,
    K_LOCK2_STATUS,
    K_LLP_CSR,          /* II link control: the link reads up */
    K_CRB_MSG,          /* CRB message control; the quiesce store stops */
    K_II_INT,           /* a PIC interrupt packet's target */
    K_VEC_PARMS,        /* vector request: a start bit sends it at once */
    K_VEC_STATUS,       /* vector reply; a write of 0 clears it */
    K_NI_STAT,          /* network port link status, per port */
    K_NI_ERR,           /* network port link errors, set by the cable */
    K_NI_FLOW,          /* a port's link credit words; slot is the port */
    K_ALIAS_READ,       /* an alias that reads its register's slot */
} ShubKind;

/* The coherent request buffer's message control resets to 6 (notes). */
#define SHUB_CRB_MESSAGE_CONTROL_RESET 6ULL
/* The PROM's die path stores this to stop coherent traffic, then spins. */
#define SHUB_CRB_QUIESCE 0x1000100000000ULL

#define SHUB_WIDGET_WINDOW (16 * MiB)
#define SHUB_WIDGET_SPACE (4 * GiB)
#define SHUB_BIG_WINDOW (512 * MiB)

/* The directory read's four result registers, picked by address bits 11, 7. */
#define SHUB_LB_HOLE_0608 0x110050608ULL
#define SHUB_PIO_ERR_MULTI 1ULL
#define SHUB_PIO_ERR_WRITE 4ULL
#define SHUB_UART_INT_ENABLE (1ULL << 13)
#define SHUB_PIO_ERR_ADDR_MASK 0x3fffffffffff8ULL
#define SHUB_LB_ERROR_DETAIL_1 0x110050200ULL
#define SHUB_LB_ERROR_DETAIL_2 0x110050280ULL
#define SHUB_LB_ERROR_SUMMARY 0x110050580ULL
#define SHUB_PI_ERROR_DETAIL_1 0x120060500ULL
#define SHUB_LB_ERROR_DETAIL_VALID (1ULL << 63)
#define SHUB_LB_ERROR_CMD_WRITE 0xea
#define SHUB_PI_ERROR_ADDR_MASK 0x1fffffff8ULL
#define SHUB_PIO_ALIAS_CLEAR_ALL 0x3fffffffffffdULL
/* SH1_PTC_0: A in bit 0, log2 page size in 7:2, region id from bit 8. */
#define SHUB_PTC_0_ALAT 1ULL
#define SHUB_PTC_0_PS_SHIFT 2
#define SHUB_PTC_0_PS_MASK 0x3fULL
#define SHUB_PTC_0_RID_SHIFT 8
#define SHUB_PTC_0_RID_MASK 0xffffffULL
#define SHUB_MD_DIR_RESULT 0x100032000ULL
#define SHUB_MD_DIR_RESULT_HIGH 0x100032800ULL
#define SHUB_MD_DIR_RESULT_STRIDE 0x20000ULL

/* The vector engine's registers: no public names in the generated header. */
#define SHUB_VEC_DATA 0x110066000ULL
#define SHUB_VEC_PARMS 0x110066080ULL
#define SHUB_VEC_ROUTE 0x110066100ULL
#define SHUB_VEC_RDDATA 0x110074000ULL
#define SHUB_VEC_STATUS 0x110074100ULL
#define SHUB_VEC_START (1ULL << 62)
#define SHUB_VEC_BUSY (1ULL << 63)
#define SHUB_VEC_VALID (1ULL << 63)
#define SHUB_VEC_ADDR_MASK 0x7fffffff8ULL
#define SHUB_VEC_PIO_ID_MASK (0x7ffULL << 35)
/* The nibble that ends a route; a zero nibble ends it as well. */
#define SHUB_VEC_ROUTE_END 0xf

/*
 * Network port link block, as an Altix 350's SHub reads it. Status 9 is
 * up; a port that is down moves among 1 to 6, most often 3. The credit words
 * hold virtual channel 0's cap (30:24), dynamic (22:16) and test (14:8)
 * counts, and a port that is down has only the last.
 */
#define SHUB_NI_BLOCK 0x150000000ULL
#define SHUB_NI_STRIDE 0x2000ULL
#define SHUB_NI_LLP_LINKED 9ULL
#define SHUB_NI_LLP_DOWN 3ULL
/* POWER_NOT_OK and RCV_LINK_RESET, which every open port of a real one has. */
#define SHUB_NI_ERR_DOWN 0x0a000000ULL
#define SHUB_NI_FLOW_UP 0x18171800ULL
#define SHUB_NI_FLOW_DOWN 0x1800ULL
#define SHUB_NI_CHAN_MODE_RESET 5ULL    /* 32-bit channel, automatic tuning */
#define SHUB_NI_TEST_CTL_RESET 0xa000000a5fffffULL

/* The I/O interface's widget identity: revision 3, part 0xc120. */
#define SHUB_II_WIDGET_ID_RESET 0x3c120049ULL
/* Defined fields of a big window's entry: offset, widget, I/O space. */
#define SHUB_II_ITTE_KEEP 0x1f1fULL
/* A PRB's overflow count, bits 47:43, does not take a write. */
#define SHUB_II_PRB_KEEP (~(0x1fULL << 43))
/* The I/O interface's routing entries: valid, port, channel, direction. */
#define SHUB_IILB_TABLE_KEEP (1ULL << 63 | 0x3f)

#define SHUB_SCRATCH2_ALIAS 0x1101d0108ULL
#define SHUB_VEC_STATUS_ALIAS 0x110074108ULL
/* SH_FSB_SYMMETRIC_AGENT_STATUS: set beside the two active bits. */
#define SHUB_FSB_CPUS_READY (1ULL << 2)

/* A physical address: NASID in bits 48:38, address space in 37:36. */
#define SHUB_ADDR_NASID(a) \
    (((a) >> SGI_SHUB_NASID_SHIFT) & SHUB_SHUB_ID_NASID_MASK)
#define SHUB_ADDR_SPACE(a) (((a) >> 36) & 3)
#define SHUB_SPACE_LOCAL 0
#define SHUB_SPACE_MEMORY 3
#define SHUB_GLOBAL_WINDOW_BIT (1ULL << 35)

/* The PROM's lock bit in the word at 0x1_5003_1540. */
#define SHUB_FW_1540_LOCK (1ULL << 6)

/* SH_FSB_VGA_REMAP, from the 2.4 header; not yet in the generated list. */
#define SHUB_FSB_VGA_REMAP 0x120010180ULL

/* The II block is reached at global offset 0x1800000 plus its register. */
#define II_REG(r) (0x1800000ULL + (r))

typedef struct {
    ShubKind kind;
    uint64_t base;
    unsigned count;
    uint64_t stride;
    int slot;           /* K_STORE: first slot, one per instance */
    uint64_t keep;      /* K_STORE: the bits a write keeps; 0 is all */
} ShubRegSpec;

/* XN compare words the PROM zeroes at node set-up: stored cells, reset 0. */
#define SHUB_XN_ZERO_0                               0x150031220
#define SHUB_XN_ZERO_1                               0x150031230
#define SHUB_XN_ZERO_2                               0x1500313c0
#define SHUB_XN_ZERO_3                               0x1500313e0
#define SHUB_XN_ZERO_4                               0x1500315b0
#define SHUB_XN_ZERO_5                               0x1500315c0
#define SHUB_XN_ZERO_6                               0x1500315a0
#define SHUB_XN_ZERO_7                               0x150031360
#define SHUB_XN_ZERO_8                               0x150031370

static const ShubRegSpec shub_regs[] = {
    { K_STORE, SHUB_MD_DQLP_DIR_PRIVILEGE_VECTOR, 1, 0, SHUB_SLOT_PRIV0 },
    { K_STORE, SHUB_MD_DQRP_DIR_PRIVILEGE_VECTOR, 1, 0, SHUB_SLOT_PRIV1 },
    { K_STORE, SHUB_IPI_ACCESS, 1, 0, SHUB_SLOT_IPI_ACCESS },
    { K_STORE, SHUB_CPU_HIST, SHUB_CPU_HIST_COUNT, SHUB_CPU_HIST_STRIDE,
      SHUB_SLOT_HIST },
    { K_STORE, SHUB_FW_WORD_1540, 1, 0, SHUB_SLOT_FW_1540 },
    { K_STORE, SHUB_CPU_BITS, 1, 0, SHUB_SLOT_CPU_BITS },
    { K_STORE, SHUB_FW_DEBUG_WORD, 1, 0, SHUB_SLOT_FW_DEBUG },
    { K_STORE, SHUB_XN_ZERO_0, 1, 0, SHUB_SLOT_XN_ZERO },
    { K_STORE, SHUB_XN_ZERO_1, 1, 0, SHUB_SLOT_XN_ZERO + 1 },
    { K_STORE, SHUB_XN_ZERO_2, 1, 0, SHUB_SLOT_XN_ZERO + 2 },
    { K_STORE, SHUB_XN_ZERO_3, 1, 0, SHUB_SLOT_XN_ZERO + 3 },
    { K_STORE, SHUB_XN_ZERO_4, 1, 0, SHUB_SLOT_XN_ZERO + 4 },
    { K_STORE, SHUB_XN_ZERO_5, 1, 0, SHUB_SLOT_XN_ZERO + 5 },
    { K_STORE, SHUB_XN_ZERO_6, 1, 0, SHUB_SLOT_XN_ZERO + 6 },
    { K_STORE, SHUB_XN_ZERO_7, 1, 0, SHUB_SLOT_XN_ZERO + 7 },
    { K_STORE, SHUB_XN_ZERO_8, 1, 0, SHUB_SLOT_XN_ZERO + 8 },
    { K_STORE, 0x150031270, 1, 0, SHUB_SLOT_XN_ZERO + 9 },
    { K_STORE, 0x150031110, 1, 0, SHUB_SLOT_XN_ZERO + 10 },
    { K_STORE, 0x150031120, 1, 0, SHUB_SLOT_XN_ZERO + 11 },
    { K_STORE, 0x150031130, 1, 0, SHUB_SLOT_XN_ZERO + 12 },
    { K_STORE, 0x150031140, 1, 0, SHUB_SLOT_XN_ZERO + 13 },
    { K_STORE, 0x150031150, 1, 0, SHUB_SLOT_XN_ZERO + 14 },
    { K_STORE, 0x150031160, 1, 0, SHUB_SLOT_XN_ZERO + 15 },
    { K_STORE, 0x150031170, 1, 0, SHUB_SLOT_XN_ZERO + 16 },
    { K_STORE, 0x150031180, 1, 0, SHUB_SLOT_XN_ZERO + 17 },
    { K_STORE, 0x150031190, 1, 0, SHUB_SLOT_XN_ZERO + 18 },
    { K_STORE, 0x1500311a0, 1, 0, SHUB_SLOT_XN_ZERO + 19 },
    { K_STORE, 0x1500311b0, 1, 0, SHUB_SLOT_XN_ZERO + 20 },
    { K_STORE, 0x1500311c0, 1, 0, SHUB_SLOT_XN_ZERO + 21 },
    { K_STORE, 0x1500311d0, 1, 0, SHUB_SLOT_XN_ZERO + 22 },
    { K_STORE, 0x1500311e0, 1, 0, SHUB_SLOT_XN_ZERO + 23 },
    { K_STORE, 0x1500311f0, 1, 0, SHUB_SLOT_XN_ZERO + 24 },
    { K_STORE, 0x150031200, 1, 0, SHUB_SLOT_XN_ZERO + 25 },
    { K_STORE, 0x150031210, 1, 0, SHUB_SLOT_XN_ZERO + 26 },
    { K_STORE, 0x150031240, 1, 0, SHUB_SLOT_XN_ZERO + 27 },
    { K_STORE, 0x150031260, 1, 0, SHUB_SLOT_XN_ZERO + 28 },
    { K_STORE, 0x150031610, 1, 0, SHUB_SLOT_XN_ZERO + 29 },
    { K_STORE, 0x150031620, 1, 0, SHUB_SLOT_XN_ZERO + 30 },
    { K_STORE, 0x150031630, 1, 0, SHUB_SLOT_XN_ZERO + 31 },
    { K_STORE, 0x150031640, 1, 0, SHUB_SLOT_XN_ZERO + 32 },
    { K_STORE, 0x150031650, 1, 0, SHUB_SLOT_XN_ZERO + 33 },
    { K_STORE, 0x150031660, 1, 0, SHUB_SLOT_XN_ZERO + 34 },
    { K_STORE, 0x150031670, 1, 0, SHUB_SLOT_XN_ZERO + 35 },
    { K_STORE, 0x150031300, 1, 0, SHUB_SLOT_XN_ZERO + 36 },
    { K_STORE, 0x150031310, 1, 0, SHUB_SLOT_XN_ZERO + 37 },
    { K_STORE, 0x150031320, 1, 0, SHUB_SLOT_XN_ZERO + 38 },
    { K_STORE, 0x150031330, 1, 0, SHUB_SLOT_XN_ZERO + 39 },
    { K_STORE, 0x150031340, 1, 0, SHUB_SLOT_XN_ZERO + 40 },
    { K_STORE, 0x1500315e0, 1, 0, SHUB_SLOT_XN_ZERO + 41 },
    { K_STORE, 0x150031590, 1, 0, SHUB_SLOT_XN_ZERO + 42 },
    { K_STORE, 0x1500313f0, 1, 0, SHUB_SLOT_XN_ZERO + 43 },
    { K_STORE, 0x1500313d0, 1, 0, SHUB_SLOT_XN_ZERO + 44 },
    { K_STORE, 0x150031570, 1, 0, SHUB_SLOT_XN_ZERO + 45 },
    { K_STORE, 0x150031580, 1, 0, SHUB_SLOT_XN_ZERO + 46 },
    { K_STORE, 0x150031600, 1, 0, SHUB_SLOT_XN_ZERO + 47 },
    { K_STORE, SHUB_PI_REG_2001_0100, 1, 0, SHUB_SLOT_PI_2001_0100 },
    { K_STORE, SHUB_SCRATCH2, 1, 0, SHUB_SLOT_L1_STATE },
    { K_STORE, SHUB_SCRATCH1, 1, 0, SHUB_SLOT_ELECT },
    /* A write here shows up in a read of the election register. */
    { K_ELECT_SET, SHUB_SCRATCH1_ALIAS, 1, 0, SHUB_SLOT_ELECT },
    { K_ALIAS_READ, SHUB_SCRATCH2_ALIAS, 1, 0, SHUB_SLOT_L1_STATE },
    { K_RTC_CTL, SHUB_RTC_CTL, 1, 0, SHUB_SLOT_RTC_CTL },
    { K_IPI_INT, SHUB_IPI_INT, 1, 0, 0 },
    /* Comparator 0 is the firmware's; the rest follow at the same stride. */
    { K_RTC_INT_CONFIG, SHUB_RTC0_INT_CONFIG, 4, SHUB_RTC_INT_CONFIG_STRIDE,
      0 },
    { K_RTC_INT_ENABLE, SHUB_RTC0_INT_ENABLE, 4, SHUB_RTC_INT_ENABLE_STRIDE,
      0 },
    { K_STORE, SHUB_INT_NODE_ID_CONFIG, 1, 0, SHUB_SLOT_INT_NODE },
    { K_STORE, SHUB_IPI_INT_ENABLE, 1, 0, SHUB_SLOT_IPI_ENABLE },
    { K_STORE, SHUB_LOCAL_INT_CONFIG, SHUB_LOCAL_INT_CONFIG_COUNT,
      SHUB_LOCAL_INT_CONFIG_STRIDE, SHUB_SLOT_LOCAL_CFG },
    { K_STORE, SHUB_LOCAL_INT0_ENABLE, SHUB_LOCAL_INT0_ENABLE_COUNT,
      SHUB_LOCAL_INT0_ENABLE_STRIDE, SHUB_SLOT_LOCAL_EN },
    { K_STORE, SHUB_EVENT_OVERFLOW, 1, 0, SHUB_SLOT_EVENT_OVF },
    { K_EVENT_OVERFLOW_ALIAS, SHUB_EVENT_OVERFLOW_ALIAS, 1, 0, 0 },
    { K_STORE, SHUB_PTC_PARMS, 1, 0, SHUB_SLOT_PTC_PARMS },
    { K_STORE, SHUB_FSB_VGA_REMAP, 1, 0, SHUB_SLOT_FSB_VGA_REMAP },
    { K_STORE, II_REG(SHUB_II_ITTE), SHUB_II_ITTE_COUNT, SHUB_II_ITTE_STRIDE,
      SHUB_SLOT_ITTE, SHUB_II_ITTE_KEEP },
    { K_PIO_ERR_HOLE, SHUB_LB_HOLE_0608, 1, 0, 0 },
    { K_STORE, 0x150000010ULL, 2, 0x2000, SHUB_SLOT_LLP_RESET_EN },
    { K_NI_STAT, SHUB_NI_BLOCK, 2, SHUB_NI_STRIDE, 0 },
    { K_NI_ERR, SHUB_NI_BLOCK + 0x48, 2, SHUB_NI_STRIDE, 0 },
    { K_NI_FLOW, SHUB_NI_BLOCK + 0x1040, 4, 16, 0 },
    { K_NI_FLOW, SHUB_NI_BLOCK + SHUB_NI_STRIDE + 0x1040, 4, 16, 1 },
    /* The vector engine that sends a request out of a network port. */
    { K_STORE, SHUB_VEC_DATA, 1, 0, SHUB_SLOT_VEC_DATA },
    { K_STORE, SHUB_VEC_ROUTE, 1, 0, SHUB_SLOT_VEC_ROUTE },
    { K_STORE, SHUB_VEC_RDDATA, 1, 0, SHUB_SLOT_VEC_RDDATA },
    { K_VEC_PARMS, SHUB_VEC_PARMS, 1, 0, SHUB_SLOT_VEC_PARMS },
    { K_VEC_STATUS, SHUB_VEC_STATUS, 1, 0, SHUB_SLOT_VEC_STATUS },
    { K_ALIAS_READ, SHUB_VEC_STATUS_ALIAS, 1, 0, SHUB_SLOT_VEC_STATUS },
    { K_PI_CREDITS, 0x120060980ULL, 1, 0, 0 },
    { K_EVENT, SHUB_EVENT_OCCURRED, 1, 0, 0 },
    { K_EVENT_ALIAS, SHUB_EVENT_OCCURRED_ALIAS, 1, 0, 0 },
    { K_SHUB_ID, SHUB_SHUB_ID, 1, 0, 0 },
    { K_PTC, SHUB_PTC, SHUB_PTC_COUNT, SHUB_PTC_STRIDE, 0 },
    { K_INT_CMP, SHUB_INT_CMPA, 4, SHUB_INT_CMP_STRIDE, 0 },
    { K_RTC, SHUB_RTC, 1, 0, 0 },
    { K_PI_CAM_CONTROL, SHUB_PI_CAM_CONTROL, 1, 0, 0 },
    { K_PI_CAM_READ, SHUB_PI_CAM_READ0, 3, SHUB_PI_CAM_READ_STRIDE, 0 },
    { K_PIO_WRITE_STATUS, SHUB_PIO_WRITE_STATUS, SHUB_PIO_WRITE_STATUS_COUNT,
      SHUB_PIO_WRITE_STATUS_STRIDE, 0 },
    { K_PIO_WRITE_STATUS_ALIAS, SHUB_PIO_WRITE_STATUS_ALIAS,
      SHUB_PIO_WRITE_STATUS_ALIAS_COUNT, SHUB_PIO_WRITE_STATUS_ALIAS_STRIDE,
      0 },
    { K_LED, SHUB_JUNK_BUS_LED, SHUB_JUNK_BUS_LED_COUNT,
      SHUB_JUNK_BUS_LED_STRIDE, 0 },
    { K_CHIP_ID, SHUB_MD_REG_0000_0000, 1, 0, 0 },
    { K_STORE, SHUB_PIO_RQ_CRD_CTL, 1, 0, SHUB_SLOT_MD_0068 },
    /* Memory bring-up: devices/shub/memory-init.md in the chips repository. */
    { K_STORE, SHUB_X_DIMM_CFG, 1, 0, SHUB_SLOT_MD_BANK_CFG },
    { K_STORE, SHUB_Y_DIMM_CFG, 1, 0, SHUB_SLOT_MD_BANK_CFG + 1 },
    { K_STORE, SHUB_JNR_DIMM_CFG, 1, 0, SHUB_SLOT_MD_BANK_CFG + 2 },
    { K_STORE, SHUB_Y_CFG, 1, 0, SHUB_SLOT_MD_TIMING_2 },
    { K_STORE, SHUB_Y_DQCT_CFG, 1, 0, SHUB_SLOT_MD_TIMING_3 },
    { K_STORE, SHUB_Y_REFRESH_CONTROL, 1, 0, SHUB_SLOT_MD_REFRESH_1 },
    { K_STORE, SHUB_X_REFRESH_CONTROL, 1, 0, SHUB_SLOT_MD_REFRESH_0 },
    { K_STORE, SHUB_MD_REG_0003_0000, 1, 0, SHUB_SLOT_MD_0003_0000 },
    { K_STORE, SHUB_MD_DQRP_MMR_DIR_CONFIG, 1, 0, SHUB_SLOT_MD_0005_0000 },
    { K_STORE, SHUB_MMRBIST_ERR, 1, 0, SHUB_SLOT_MBIST_STATUS },
    { K_STORE, SHUB_MMRBIST_BASE, 1, 0, SHUB_SLOT_MBIST_CMD },
    { K_MBIST_CTL, SHUB_MMRBIST_CTL, 1, 0, SHUB_SLOT_MBIST_CTL },
    { K_CLK_SEL, SHUB_JTAG_CONFIG, 1, 0, 0 },
    /* The rest of the I/O interface: plain cells (PROM I/O interface notes). */
    { K_STORE, II_REG(SHUB_II_WIDGET_ID), 1, 0, SHUB_SLOT_II + 0 },
    { K_STORE, II_REG(SHUB_II_WIDGET_STATUS), 1, 0, SHUB_SLOT_II + 1 },
    { K_STORE, II_REG(SHUB_II_WIDGET_CONTROL), 1, 0, SHUB_SLOT_II + 2 },
    { K_STORE, II_REG(SHUB_II_LOCAL_ACCESS_PROTECTION), 1, 0,
      SHUB_SLOT_II + 3 },
    { K_STORE, II_REG(SHUB_II_LOCAL_ACCESS_OVERRIDE), 1, 0, SHUB_SLOT_II + 4 },
    { K_STORE, II_REG(SHUB_II_OUTBOUND_WIDGET_ACCESS), 1, 0, SHUB_SLOT_II + 5 },
    { K_STORE, II_REG(SHUB_II_INBOUND_WIDGET_ACCESS), 1, 0, SHUB_SLOT_II + 6 },
    { K_STORE, II_REG(SHUB_II_LLP_LOG), 1, 0, SHUB_SLOT_II + 7 },
    { K_STORE, II_REG(SHUB_II_INTERRUPT_DESTINATION), 1, 0, SHUB_SLOT_II + 8 },
    { K_STORE, II_REG(SHUB_II_GRAPHICS_MAP), 2, 8, SHUB_SLOT_II + 9 },
    { K_STORE, II_REG(SHUB_II_SCRATCH), 2, 8, SHUB_SLOT_II + 11 },
    { K_STORE, II_REG(SHUB_II_PRB), 9, 8, SHUB_SLOT_II + 13,
      SHUB_II_PRB_KEEP },
    { K_STORE, II_REG(SHUB_II_CROSSTALK_CREDIT_TIMEOUT), 1, 0,
      SHUB_SLOT_II + 22 },
    { K_STORE, II_REG(SHUB_II_CROSSTALK_TIMEOUT_THRESHOLD), 1, 0,
      SHUB_SLOT_II + 23 },
    { K_STORE, II_REG(SHUB_II_BTE_COMMON_CONTROL), 1, 0, SHUB_SLOT_II + 24 },
    { K_STORE, II_REG(SHUB_II_SPURIOUS_MESSAGE), 1, 0, SHUB_SLOT_II + 25 },
    { K_STORE, II_REG(SHUB_II_SPURIOUS_SIDEBAND), 1, 0, SHUB_SLOT_II + 26 },
    { K_STORE, II_REG(SHUB_II_LLP_CHANNEL_TEST), 1, 0, SHUB_SLOT_II + 27 },
    { K_STORE, II_REG(SHUB_II_ERROR_PACKET_HEADER_1), 1, 0, SHUB_SLOT_II + 28 },
    { K_STORE, II_REG(SHUB_II_ERROR_PACKET_HEADER_2), 1, 0, SHUB_SLOT_II + 29 },
    { K_STORE, II_REG(SHUB_II_SXB_ACCESS_PROTECTION), 1, 0, SHUB_SLOT_II + 30 },
    { K_STORE, II_REG(SHUB_II_SXB_ACCESS_OVERRIDE), 1, 0, SHUB_SLOT_II + 31 },
    { K_STORE, II_REG(SHUB_II_WRAPPER_INTERRUPT), 1, 0, SHUB_SLOT_II + 32 },
    { K_STORE, II_REG(SHUB_II_WRAPPER_ERROR_LOG), 1, 0, SHUB_SLOT_II + 33 },
    { K_STORE, II_REG(SHUB_II_WRAPPER_CONTROL), 1, 0, SHUB_SLOT_II + 34 },
    { K_STORE, II_REG(SHUB_II_WRAPPER_STATUS), 1, 0, SHUB_SLOT_II + 35 },
    { K_STORE, II_REG(SHUB_II_PRB_COUNTER_ADJUST), 1, 0, SHUB_SLOT_II + 36 },
    { K_STORE, II_REG(SHUB_II_PIO_READ_ENTRY_A), 8, 8, SHUB_SLOT_II + 37 },
    { K_STORE, II_REG(SHUB_II_PIO_READ_ENTRY_B), 8, 8, SHUB_SLOT_II + 45 },
    { K_STORE, II_REG(SHUB_II_PIO_DEALLOCATE), 1, 0, SHUB_SLOT_II + 53 },
    { K_STORE, II_REG(SHUB_II_CRB_DEALLOCATE), 1, 0, SHUB_SLOT_II + 54 },
    { K_STORE, II_REG(SHUB_II_IOQ_FIFO_DEPTH), 1, 0, SHUB_SLOT_II + 55 },
    { K_STORE, II_REG(SHUB_II_IIQ_ARBITRATION), 1, 0, SHUB_SLOT_II + 56 },
    { K_STORE, II_REG(SHUB_II_CRB_MANAGEMENT), 1, 0, SHUB_SLOT_II + 57 },
    { K_STORE, II_REG(SHUB_II_CRB_CONTROL), 1, 0, SHUB_SLOT_II + 58 },
    { K_STORE, II_REG(SHUB_II_CRB_TIMEOUT), 1, 0, SHUB_SLOT_II + 59 },
    { K_STORE, II_REG(SHUB_II_CRB_TIMEOUT_PRESCALER), 1, 0, SHUB_SLOT_II + 60 },
    { K_STORE, II_REG(SHUB_II_CRB_A), 15, 48, SHUB_SLOT_II + 61 },
    { K_STORE, II_REG(SHUB_II_CRB_B), 15, 48, SHUB_SLOT_II + 76 },
    { K_STORE, II_REG(SHUB_II_CRB_C), 15, 48, SHUB_SLOT_II + 91 },
    { K_STORE, II_REG(SHUB_II_CRB_D), 15, 48, SHUB_SLOT_II + 106 },
    { K_STORE, II_REG(SHUB_II_CRB_E), 15, 48, SHUB_SLOT_II + 121 },
    { K_STORE, II_REG(SHUB_II_SPURIOUS_CRB_MESSAGE_LOW), 1, 0,
      SHUB_SLOT_II + 136 },
    { K_STORE, II_REG(SHUB_II_SPURIOUS_CRB_MESSAGE_MID), 1, 0,
      SHUB_SLOT_II + 137 },
    { K_STORE, II_REG(SHUB_II_SPURIOUS_CRB_MESSAGE_HIGH), 1, 0,
      SHUB_SLOT_II + 138 },
    { K_STORE, II_REG(SHUB_II_DEBUG_SUBMENU_SELECT), 1, 0, SHUB_SLOT_II + 139 },
    { K_STORE, II_REG(SHUB_II_PERF_CONTROL), 1, 0, SHUB_SLOT_II + 140 },
    { K_STORE, II_REG(SHUB_II_PERF_PROFILE), 1, 0, SHUB_SLOT_II + 141 },
    { K_STORE, II_REG(SHUB_II_WRAPPER_ERROR_INTERRUPT_MASK), 1, 0,
      SHUB_SLOT_II + 142 },
    { K_LLP_CSR, II_REG(SHUB_II_LLP_CONTROL_STATUS), 1, 0, SHUB_SLOT_LLP_CSR },
    /* Coherent request buffer controls; only the first has a known reset. */
    { K_CRB_MSG, SHUB_CRB_MESSAGE_CONTROL, 1, 0, SHUB_SLOT_CRB_MSG },
    { K_STORE, SHUB_CRB_NACK_LIMIT, 1, 0, SHUB_SLOT_CRB_NACK },
    { K_STORE, SHUB_CRB_TIMEOUT_PRESCALE, 1, 0, SHUB_SLOT_CRB_PRESCALE },
    { K_STORE, SHUB_CRB_TIMEOUT_SKID, 1, 0, SHUB_SLOT_CRB_SKID },
    /* Where the PIC's interrupt packets land, with their destination. */
    { K_II_INT, SHUB_II_INT, SHUB_II_INT_COUNT, SHUB_II_INT_STRIDE, 0 },
    { K_STORE, SHUB_II_INT_CONFIG, SHUB_II_INT_CONFIG_COUNT,
      SHUB_II_INT_CONFIG_STRIDE, SHUB_SLOT_II_INT_CFG },
    { K_STORE, SHUB_II_INT_ENABLE, SHUB_II_INT_ENABLE_COUNT,
      SHUB_II_INT_ENABLE_STRIDE, SHUB_SLOT_II_INT_EN },
    /* Network routing tables and per-port flow words the PROM programs. */
    { K_STORE, 0x1500303a0, 2, 512, SHUB_SLOT_TOPO + 0 },
    { K_STORE, 0x150030400, 2, 512, SHUB_SLOT_TOPO + 2 },
    { K_STORE, 0x150022000, 128, 8, SHUB_SLOT_TOPO + 4 },
    { K_STORE, 0x150023000, 128, 8, SHUB_SLOT_TOPO + 132 },
    { K_STORE, 0x150022400, 16, 8, SHUB_SLOT_TOPO + 260 },
    { K_STORE, 0x150023400, 16, 8, SHUB_SLOT_TOPO + 276 },
    { K_STORE, 0x150022480, 1, 0, SHUB_SLOT_TOPO + 292 },
    { K_STORE, 0x150023480, 1, 0, SHUB_SLOT_TOPO + 293 },
    { K_STORE, 0x150024000, 128, 8, SHUB_SLOT_TOPO + 294 },
    { K_STORE, 0x150024400, 16, 8, SHUB_SLOT_TOPO + 422 },
    { K_STORE, 0x150020000, 128, 8, SHUB_SLOT_TOPO + 438,
      SHUB_IILB_TABLE_KEEP },
    { K_STORE, 0x150020400, 16, 8, SHUB_SLOT_TOPO + 566,
      SHUB_IILB_TABLE_KEEP },
    { K_STORE, 0x150021000, 128, 8, SHUB_SLOT_TOPO + 582 },
    { K_STORE, 0x150021400, 16, 8, SHUB_SLOT_TOPO + 710 },
    { K_STORE, 0x150024480, 1, 0, SHUB_SLOT_TOPO + 726 },
    { K_STORE, 0x150020480, 1, 0, SHUB_SLOT_TOPO + 727 },
    { K_STORE, 0x150021480, 1, 0, SHUB_SLOT_TOPO + 728 },
    { K_WRITE_ONLY, II_REG(SHUB_II_ERROR_CLEAR), 1, 0, 0 },
    /* The two block transfer engines of the I/O interface. */
    { K_BTE_LEN, II_REG(SHUB_II_BTE_LENGTH_STATUS),
      SHUB_II_BTE_LENGTH_STATUS_COUNT, SHUB_II_BTE_LENGTH_STATUS_STRIDE,
      SHUB_SLOT_BTE_LEN },
    { K_STORE, II_REG(SHUB_II_BTE_SOURCE), SHUB_II_BTE_SOURCE_COUNT,
      SHUB_II_BTE_SOURCE_STRIDE, SHUB_SLOT_BTE_SRC },
    { K_STORE, II_REG(SHUB_II_BTE_DESTINATION), SHUB_II_BTE_DESTINATION_COUNT,
      SHUB_II_BTE_DESTINATION_STRIDE, SHUB_SLOT_BTE_DST },
    { K_BTE_CTL, II_REG(SHUB_II_BTE_CONTROL), SHUB_II_BTE_CONTROL_COUNT,
      SHUB_II_BTE_CONTROL_STRIDE, SHUB_SLOT_BTE_CTL },
    { K_STORE, II_REG(SHUB_II_BTE_NOTIFY), SHUB_II_BTE_NOTIFY_COUNT,
      SHUB_II_BTE_NOTIFY_STRIDE, SHUB_SLOT_BTE_NOTIFY },
    { K_STORE, II_REG(SHUB_II_BTE_INTERRUPT), SHUB_II_BTE_INTERRUPT_COUNT,
      SHUB_II_BTE_INTERRUPT_STRIDE, SHUB_SLOT_BTE_INT },
    { K_SLICE_REC, SHUB_JUNK_BUS_LED0, SHUB_JUNK_BUS_LED0_COUNT,
      SHUB_JUNK_BUS_LED0_STRIDE, 0 },
    { K_SLICE_PRESENT, SHUB_FSB_SYMMETRIC_AGENT_STATUS, 1, 0, 0 },
    { K_LB_ERROR_SUMMARY, SHUB_LB_ERROR_SUMMARY, 1, 0, 0 },
    { K_DIR_RESULT, SHUB_MD_DIR_RESULT, 2, SHUB_MD_DIR_RESULT_STRIDE, 0 },
    { K_DIR_RESULT, SHUB_MD_DIR_RESULT_HIGH, 2, SHUB_MD_DIR_RESULT_STRIDE, 0 },
    { K_LOCK, SHUB_LB_LOCK, 1, 0, 0 },
    { K_LOCK_STATUS, SHUB_LB_LOCK_STATUS, 1, 0, 0 },
    { K_LOCK2, SHUB_LB_LOCK2, 1, 0, 0 },
    { K_LOCK2_STATUS, SHUB_LB_LOCK2_STATUS, 1, 0, 0 },
};

#define MBIST_GO (1ULL << 40)
#define MBIST_FAIL (1ULL << 41)
#define MBIST_OP(v) (((v) >> 32) & 0x7f)

/* Part number the PROM's method table needs; a wrong one calls NULL. */
#define SHUB_MD_REG_0000_0000_PART 0x4363ULL

#define SHUB_ID_WRITABLE \
    ((SHUB_SHUB_ID_NASID_MASK << SHUB_SHUB_ID_NASID_SHIFT) | \
     (SHUB_SHUB_ID_SIZE_CODE_MASK << SHUB_SHUB_ID_SIZE_CODE_SHIFT) | \
     (SHUB_SHUB_ID_NODES_PER_BIT_MASK << SHUB_SHUB_ID_NODES_PER_BIT_SHIFT))

/*
 * Bits 27:0 are the chip's own: part 0x4363, manufacturer 0x24, a fixed 1.
 * They read so on hardware, and a write leaves them.
 */
#define SHUB_ID_IDENTITY 0x04363049ULL
#define SHUB_ID_IDENTITY_MASK 0xfffffffULL

#define SHUB_RTC_CTL_ENABLE 1ULL
#define SHUB_RTC_CTL_RESET 0x100000000ULL
#define SHUB_RTC_CTL_SOURCE_SHIFT 32
#define SHUB_RTC_CTL_SOURCE_MASK 3
#define SHUB_RTC_SOURCE_OWN 1

#define SHUB_RTC_PERIOD_FIELD(ctl) \
    (((ctl) >> SHUB_RTC_CTL_PERIOD_SHIFT) & SHUB_RTC_CTL_PERIOD_MASK)

typedef struct ShubDecoded {
    const ShubRegSpec *spec;
    unsigned index;
} ShubDecoded;

/* Offset to register and index, built once; the first matching spec wins. */
static GHashTable *shub_decode_table;

static void shub_decode_table_build(void)
{
    shub_decode_table = g_hash_table_new_full(g_int64_hash, g_int64_equal,
                                              g_free, g_free);
    for (unsigned i = 0; i < ARRAY_SIZE(shub_regs); i++) {
        const ShubRegSpec *spec = &shub_regs[i];

        for (unsigned n = 0; n < spec->count; n++) {
            int64_t k = spec->base + n * spec->stride;
            int64_t *key;
            ShubDecoded *d;

            if (g_hash_table_contains(shub_decode_table, &k)) {
                continue;
            }
            key = g_new(int64_t, 1);
            d = g_new(ShubDecoded, 1);
            *key = k;
            *d = (ShubDecoded){ spec, n };
            g_hash_table_insert(shub_decode_table, key, d);
        }
    }
}

static const ShubRegSpec *shub_decode(hwaddr offset, unsigned *index)
{
    int64_t key;
    const ShubDecoded *d;

    /* The local window reaches the II block 0x800000 lower than the global. */
    if (offset >= 0x1400000 && offset < 0x1440000) {
        offset += 0x800000;
    }
    key = offset;
    d = g_hash_table_lookup(shub_decode_table, &key);
    if (!d) {
        return NULL;
    }
    *index = d->index;
    return d->spec;
}

/*
 * An access the model does not implement: log it and fail the transaction.
 * @r is MEMTX_DECODE_ERROR when no register is there, else MEMTX_ERROR.
 */
static MemTxResult shub_refuse(hwaddr offset, unsigned size, bool write,
                               uint64_t value, const char *why, MemTxResult r)
{
    qemu_log_mask(LOG_UNIMP, "sgi-shub: unsupported %s at 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 ": %s\n",
                  write ? "write" : "read", offset, size, value, why);
    return r;
}

static MemTxResult shub_unmodelled(hwaddr offset, unsigned size, bool write,
                                   uint64_t value, const char *why)
{
    return shub_refuse(offset, size, write, value, why, MEMTX_ERROR);
}

static unsigned shub_rtc_period_ns(SGIShubState *s)
{
    return 10 * (SHUB_RTC_PERIOD_FIELD(s->slot[SHUB_SLOT_RTC_CTL].value) + 1);
}

static unsigned shub_rtc_source(SGIShubState *s)
{
    return (s->slot[SHUB_SLOT_RTC_CTL].value >> SHUB_RTC_CTL_SOURCE_SHIFT) &
           SHUB_RTC_CTL_SOURCE_MASK;
}

static SGIShubState *shub_rtc_clock(SGIShubState *s);
static void shub_rtc_rearm_slaves(SGIShubState *master);

/*
 * Whether @s's own clock ticks: own-clock mode needs the enable bit. A slave
 * with no master to follow ticks without it (approximation: unknown).
 */
static bool shub_rtc_running(SGIShubState *s)
{
    return (s->slot[SHUB_SLOT_RTC_CTL].value & SHUB_RTC_CTL_ENABLE) ||
           shub_rtc_source(s) != SHUB_RTC_SOURCE_OWN;
}

/* The counter at the current rate; a slave reads its master's. */
static uint64_t shub_rtc_count(SGIShubState *s)
{
    SGIShubState *clock = shub_rtc_clock(s);
    int64_t ns;

    if (clock != s) {
        return shub_rtc_count(clock);
    }
    ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->rtc_base_ns;
    if (!shub_rtc_running(s)) {
        return s->rtc_base_count & SHUB_RTC_MASK;
    }
    return (s->rtc_base_count + ns / shub_rtc_period_ns(s)) & SHUB_RTC_MASK;
}

uint64_t sgi_shub_rtc_count(SGIShubState *s)
{
    return shub_rtc_count(s);
}

/* A processor's slice: its id's low bit picks the pair, its eid the member. */
static unsigned shub_slice_of(CPUState *cs)
{
    uint16_t lid = ia64_cpu_sapic_id(cs);

    return ((lid >> 8) & 1) << 1 | (lid & 1);
}

/* The slice that issued the access in progress; a test access is slice 0. */
static unsigned shub_issuing_slice(void)
{
    return current_cpu ? shub_slice_of(current_cpu) : 0;
}

/* True once the board names this SHub's own processors. */
static bool shub_has_slice_cpus(SGIShubState *s)
{
    return s->no_cpus || s->slice_cpu[0] || s->slice_cpu[1] ||
           s->slice_cpu[2] || s->slice_cpu[3];
}

/* The CPU a pid names: pid bits 10:7 pick a linked slice, else any CPU. */
static CPUState *shub_cpu_for_pid(SGIShubState *s, uint16_t pid)
{
    CPUState *cs, *only = NULL;
    unsigned count = 0, slice = (pid >> 7) & 0xf;

    if (shub_has_slice_cpus(s)) {
        return slice < 4 ? s->slice_cpu[slice] : NULL;
    }
    CPU_FOREACH(cs) {
        if (ia64_cpu_sapic_id(cs) == pid) {
            return cs;
        }
        only = cs;
        count++;
    }
    return count == 1 ? only : NULL;
}

static bool shub_vector_reserved(unsigned vector)
{
    return vector != 0 && vector != 2 && vector < 16;
}

#define SHUB_IPI_TYPE_INIT 5

/* Raise the message's vector, or an INIT, on the processor its pid names. */
static MemTxResult shub_deliver(SGIShubState *s, hwaddr offset, uint64_t msg)
{
    unsigned type = (msg >> SHUB_IPI_INT_TYPE_SHIFT) & SHUB_IPI_INT_TYPE_MASK;
    unsigned vector = (msg >> SHUB_IPI_INT_IDX_SHIFT) & SHUB_IPI_INT_IDX_MASK;
    CPUState *cs = shub_cpu_for_pid(s, (msg >> SHUB_IPI_INT_PID_SHIFT) &
                                       SHUB_IPI_INT_PID_MASK);

    if (type == SHUB_IPI_TYPE_INIT && cs) {
        ia64_sapic_set_init(cs, 0);
        return MEMTX_OK;
    }
    if (type != 0) {
        return shub_unmodelled(offset, 8, true, msg,
                               "only the interrupt delivery type is modelled");
    }
    if (shub_vector_reserved(vector)) {
        return shub_unmodelled(offset, 8, true, msg, "reserved vector");
    }
    if (!cs) {
        return shub_unmodelled(offset, 8, true, msg,
                               "no processor with that id");
    }
    ia64_sapic_set_irq(cs, vector);
    return MEMTX_OK;
}

bool sgi_shub_deliver_vector(SGIShubState *s, unsigned pid, uint8_t vector)
{
    CPUState *cs = shub_cpu_for_pid(s, pid & SHUB_IPI_INT_PID_MASK);

    if (!cs || shub_vector_reserved(vector)) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub: vector 0x%x for pid 0x%x not "
                      "delivered: no processor or reserved vector\n",
                      vector, pid);
        return false;
    }
    ia64_sapic_set_irq(cs, vector);
    return true;
}

/*
 * Schedule comparator n for the tick the counter reaches its value; one
 * already reached fires at once only when it is (re)programmed.
 */
static void shub_comparator_arm(SGIShubState *s, unsigned n, bool if_reached)
{
    SGIShubState *clock = shub_rtc_clock(s);
    uint64_t period = shub_rtc_period_ns(clock);
    uint64_t count, delta;
    int64_t ticks;

    timer_del(s->comparator[n]);
    if (!s->rtc_int_enable[n] || !shub_rtc_running(clock)) {
        return;
    }
    count = shub_rtc_count(s);
    if (!if_reached && s->int_cmp[n] <= count) {
        return;
    }
    delta = s->int_cmp[n] > count ? s->int_cmp[n] - count : 0;
    /* A compare that far ahead, like the driver's all-ones, never fires. */
    if (delta > (uint64_t)INT64_MAX / 4 / period) {
        return;
    }
    ticks = (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - clock->rtc_base_ns) /
            period;
    timer_mod(s->comparator[n],
              clock->rtc_base_ns + (ticks + (int64_t)delta) * (int64_t)period);
}

/* The counter moved or the state was loaded: only matches still ahead. */
static void shub_comparator_rearm_all(SGIShubState *s)
{
    for (unsigned n = 0; n < 4; n++) {
        shub_comparator_arm(s, n, false);
    }
    if (shub_rtc_source(s) == SHUB_RTC_SOURCE_OWN) {
        shub_rtc_rearm_slaves(s);
    }
}

static void shub_comparator_fire(void *opaque)
{
    struct SGIShubTimerArg *arg = opaque;
    SGIShubState *s = arg->shub;
    unsigned n = arg->index;

    /* Comparator n sets event bit 23 + n; 23 is the firmware's. */
    s->event |= 1ULL << (23 + n);
    shub_deliver(s, SHUB_RTC0_INT_CONFIG + n * SHUB_RTC_INT_CONFIG_STRIDE,
                 s->rtc_int_config[n]);
}

/* Latch event bit 20; only a latching from clear sends a message. */
static void shub_uart_latch(SGIShubState *s)
{
    bool latched = s->event & SHUB_EVENT_OCCURRED_UART_INT_INPLACE;

    s->event |= SHUB_EVENT_OCCURRED_UART_INT_INPLACE;
    if (!latched && (s->slot[SHUB_SLOT_LOCAL_EN + 5].value &
                     SHUB_UART_INT_ENABLE)) {
        shub_deliver(s, SHUB_LOCAL_INT_CONFIG +
                     5 * SHUB_LOCAL_INT_CONFIG_STRIDE,
                     s->slot[SHUB_SLOT_LOCAL_CFG + 5].value);
    }
}

/* A rising edge of the line latches event bit 20. */
static void shub_uart_irq(void *opaque, int n, int level)
{
    SGIShubState *s = opaque;
    bool was = s->uart_line;

    s->uart_line = level;
    if (level && !was) {
        shub_uart_latch(s);
    }
}

unsigned sgi_shub_nasid(SGIShubState *s)
{
    return (s->shub_id >> SHUB_SHUB_ID_NASID_SHIFT) & SHUB_SHUB_ID_NASID_MASK;
}

void sgi_shub_add_nasid_notifier(SGIShubState *s, Notifier *notifier)
{
    notifier_list_add(&s->nasid_notifiers, notifier);
}

/* The NASID was written, reset or loaded: move the window, tell the board. */
static void shub_global_remap(SGIShubState *s)
{
    sgi_sn2_nasid_changed();
    memory_region_set_address(&s->global_mmr, SGI_SHUB_GLOBAL_MMR_BASE +
                              ((uint64_t)sgi_shub_nasid(s) <<
                               SGI_SHUB_NASID_SHIFT));
    notifier_list_notify(&s->nasid_notifiers, s);
}

/*
 * Error, mask and alias words the PROM writes at set-up: stored, reset 0,
 * but for the rules below.
 */
static const hwaddr shub_blind_cells[] = {
    /* Link-buffer words the PROM sets by read-modify-write. */
    0x110040000, 0x110040100, 0x110040180, 0x110040300,
    /* The memory set-up's presence, local, privilege and present-SHub words. */
    0x100030200, 0x100050200,
    0x100030100, 0x100030110, 0x100030120, 0x100030130, 0x100030210,
    0x100030220, 0x100030230, 0x100030240, 0x100030250, 0x100030260,
    0x100030270, 0x100030310, 0x100030320, 0x100030330, 0x100030340,
    0x100030350, 0x100030360, 0x100030370, 0x100050100, 0x100050110,
    0x100050120, 0x100050130, 0x100050210, 0x100050220, 0x100050230,
    0x100050240, 0x100050250, 0x100050260, 0x100050270, 0x100050310,
    0x100050320, 0x100050330, 0x100050340, 0x100050350, 0x100050360,
    0x100050370, 0x110060600, 0x110060680, 0x110060700, 0x110060780,
    /* The CPU and I/O permission words the PROM writes after the credits. */
    0x110060000, 0x110060100, 0x110060180, 0x110060380, 0x110060400,
    0x1000000c0, 0x1000000d0, 0x1000000d8, 0x100033000, 0x100033020,
    0x100033040, 0x100033800, 0x100033820, 0x100033840, 0x10004a000,
    0x100053000, 0x100053020, 0x100053040, 0x100053800, 0x100053820,
    0x100053840, 0x10006a000, 0x110010008, 0x110010088, 0x110050200,
    0x110050280, 0x110050300, 0x110050380, 0x110050400, 0x110050480,
    0x110050508, 0x110050588, 0x110050600, 0x110071000, 0x110071100,
    0x110071180, 0x110071200, 0x110071280, 0x110071300, 0x110071380,
    0x110071400, 0x110071880, 0x110071900, 0x110071980, 0x120050080,
    0x120050500, 0x120050a80, 0x120060080, 0x120060480, 0x120060500,
    0x120060608, 0x120060688, 0x120060788, 0x120060580,
    0x110030200,
    /* Processor and profile interrupt pairs the NASID change walks. */
    0x110000c80, 0x110000d00, 0x110000d80, 0x110000e00, 0x110001080,
    0x110001100, 0x110001180, 0x110001200, 0x110000a80, 0x110000b00,
    0x110000b80, 0x110000c00, 0x110000e80, 0x110000f00, 0x110000f80,
    0x110001000, 0x110001280, 0x110001300,
    /* Network port link set-up: reset, mode, config, test control, flow. */
    0x150000008, 0x150002008, 0x150000018, 0x150002018, 0x150000020,
    0x150002020, 0x150000028, 0x150002028, 0x1500303c0, 0x1500303d0,
    0x1500303f0, 0x1500305c0, 0x1500305d0, 0x1500305f0, 0x150040008,
    0x150040028, 0x150040040, 0x150040060, 0x150040070, 0x150040080,
    0x150040090,
    0x1500400a0, 0x1500400b0, 0x1500400c0, 0x1500400d0, 0x1500400e0,
    0x1500400f0, 0x150040100, 0x150040110, 0x150040120, 0x150040130,
    0x150040140, 0x150040150, 0x150040208, 0x150040228, 0x150040240,
    0x150040260, 0x150040308, 0x150040328, 0x150040340, 0x150040360,
    0x150040408, 0x150040428, 0x150040440, 0x150040460, 0x150040508,
    0x150040518, 0x150040528, 0x150040538, 0x150040540, 0x150040550,
    0x150040560, 0x150040570, 0x150040580, 0x150040590, 0x150040608,
    0x150040618, 0x150040628, 0x150040638, 0x150040640, 0x150040650,
    0x150040660, 0x150040670, 0x150040680, 0x150040690,
};

/* Registers only stored, with SGI's reset value and implemented bits. */
static const struct {
    hwaddr offset;
    uint64_t reset;
    uint64_t keep;
} shub_named_cells[] = {
#include "sgi-shub-cells.c.inc"
};
QEMU_BUILD_BUG_ON(ARRAY_SIZE(shub_blind_cells) + ARRAY_SIZE(shub_named_cells) !=
                  SGI_SHUB_BLIND_CELLS);

/*
 * Error words a write of ones clears. An alias sits 8 above its register and
 * reads as it does: on an Altix 350 every alias whose register held still
 * read the same as it, where the PROM had written the alias all ones.
 */
static const hwaddr shub_alias_cells[] = {
    0x1000000c0, 0x1000000d0, 0x110050508, 0x110050588, 0x120060608,
    0x120060688, 0x120060788, 0x150040008, 0x150040028, 0x150040208,
    0x150040228, 0x150040308, 0x150040328, 0x150040408, 0x150040428,
    0x150040508, 0x150040518, 0x150040528, 0x150040538, 0x150040608,
    0x150040618, 0x150040628, 0x150040638,
};

/* The two unit first-error words, which have no alias (same source). */
static const hwaddr shub_clear_cells[] = { 0x120060080, 0x120060480 };

/* Cells that keep only some of a write; the rest keep all of it. */
static const struct {
    hwaddr offset;
    uint64_t keep;
} shub_masked_cells[] = {
    /* The credit force, bit 18, is a pulse. */
    { 0x110040000, 0x30f1f },
    /* Directory and data error captures: the arm bit reads 0. */
    { 0x100033000, 0x3fffffffffULL }, { 0x100033020, 0x3fffffffffULL },
    { 0x100033800, 0x3fffffffffULL }, { 0x100033820, 0x3fffffffffULL },
    { 0x100053000, 0x3fffffffffULL }, { 0x100053020, 0x3fffffffffULL },
    { 0x100053800, 0x3fffffffffULL }, { 0x100053820, 0x3fffffffffULL },
    { 0x100033040, 0x3fffffffffffffffULL },
    { 0x100033840, 0x3fffffffffffffffULL },
    { 0x100053040, 0x3fffffffffffffffULL },
    { 0x100053840, 0x3fffffffffffffffULL },
    { 0x10004a000, 0x3ff03ff }, { 0x10006a000, 0x3ff03ff },
    /* The request buffer's error mask has 21 bits. */
    { 0x120050500, 0x1fffff },
    /* A port's link and warm resets are pulses. */
    { 0x150000008, 0 }, { 0x150002008, 0 },
};

typedef struct ShubCellRule {
    uint64_t keep;
    bool clears;        /* a one clears its bit */
    bool alias;         /* the register 8 below reads this cell */
    bool starts;        /* a write starts something the model lacks */
} ShubCellRule;

static ShubCellRule shub_cell_rule[SGI_SHUB_BLIND_CELLS];

/* Offset to blind cell index plus one, built once beside the decode table. */
static GHashTable *shub_blind_table;

static int shub_blind_find(hwaddr offset)
{
    int64_t key = offset;

    return GPOINTER_TO_INT(g_hash_table_lookup(shub_blind_table, &key)) - 1;
}

static void shub_blind_table_build(void)
{
    shub_blind_table = g_hash_table_new_full(g_int64_hash, g_int64_equal,
                                             g_free, NULL);
    for (unsigned i = 0; i < ARRAY_SIZE(shub_blind_cells); i++) {
        int64_t *key = g_new(int64_t, 1);

        *key = shub_blind_cells[i];
        g_hash_table_insert(shub_blind_table, key, GINT_TO_POINTER(i + 1));
        shub_cell_rule[i].keep = UINT64_MAX;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(shub_named_cells); i++) {
        unsigned cell = ARRAY_SIZE(shub_blind_cells) + i;
        int64_t *key = g_new(int64_t, 1);

        *key = shub_named_cells[i].offset;
        g_hash_table_insert(shub_blind_table, key, GINT_TO_POINTER(cell + 1));
        shub_cell_rule[cell].keep = shub_named_cells[i].keep;
        shub_cell_rule[cell].starts = !shub_named_cells[i].keep;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(shub_alias_cells); i++) {
        shub_cell_rule[shub_blind_find(shub_alias_cells[i])].clears = true;
        shub_cell_rule[shub_blind_find(shub_alias_cells[i])].alias = true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(shub_clear_cells); i++) {
        shub_cell_rule[shub_blind_find(shub_clear_cells[i])].clears = true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(shub_masked_cells); i++) {
        shub_cell_rule[shub_blind_find(shub_masked_cells[i].offset)].keep =
            shub_masked_cells[i].keep;
    }
}

/* The cell an error register shares with its alias, or -1. */
static int shub_aliased_cell(hwaddr offset)
{
    int cell = shub_blind_find(offset + 8);

    return cell >= 0 && shub_cell_rule[cell].alias ? cell : -1;
}

/* Reset values from the 2.4 header: 0x1f counts, all-ones access words. */
static void shub_blind_reset(SGIShubState *s)
{
    memset(s->blind_cell, 0, sizeof(s->blind_cell));
    for (unsigned i = 0; i < ARRAY_SIZE(shub_named_cells); i++) {
        s->blind_cell[ARRAY_SIZE(shub_blind_cells) + i] =
            shub_named_cells[i].reset;
    }
    s->blind_cell[shub_blind_find(0x110040100)] = 0x1f;
    s->blind_cell[shub_blind_find(0x110040180)] = 0x1f;
    s->blind_cell[shub_blind_find(0x110060000)] = UINT64_MAX;
    s->blind_cell[shub_blind_find(0x110060180)] = UINT64_MAX;
    s->blind_cell[shub_blind_find(0x110060400)] = UINT64_MAX;
    /* The processor interface's error masks start with every valid bit set. */
    s->blind_cell[shub_blind_find(0x120050080)] = 0x7ffe00000ULL;
    s->blind_cell[shub_blind_find(0x120050500)] = 0x1fffffULL;
    s->blind_cell[shub_blind_find(0x120050a80)] = 0x7ffffffffULL;
    s->blind_cell[shub_blind_find(0x150000020)] = 0x7fc6ffd00;
    s->blind_cell[shub_blind_find(0x150002020)] = 0x7fc6ffd00;
    /* The PROM leaves these alone; hardware reads them so, up or down. */
    s->blind_cell[shub_blind_find(0x150000028)] = SHUB_NI_TEST_CTL_RESET;
    s->blind_cell[shub_blind_find(0x150002028)] = SHUB_NI_TEST_CTL_RESET;
    s->blind_cell[shub_blind_find(0x150000018)] = SHUB_NI_CHAN_MODE_RESET;
    s->blind_cell[shub_blind_find(0x150002018)] = SHUB_NI_CHAN_MODE_RESET;
}

static MemTxResult shub_blind(SGIShubState *s, hwaddr offset, unsigned size,
                              bool write, uint64_t value, uint64_t *data,
                              int cell)
{
    if (size != 8) {
        return shub_unmodelled(offset, size, write, value,
                               "register is 64 bits wide");
    }
    if (!write) {
        *data = s->blind_cell[cell];
    } else if (shub_cell_rule[cell].starts && value) {
        return shub_unmodelled(offset, size, true, value,
                               "what the write starts is not modelled");
    } else if (shub_cell_rule[cell].clears) {
        s->blind_cell[cell] &= ~value;
    } else {
        s->blind_cell[cell] = value & shub_cell_rule[cell].keep;
    }
    return MEMTX_OK;
}

/* Latch a PIO write error for @slice's bus; later ones only set "multiple". */
static void shub_pio_write_error(SGIShubState *s, unsigned slice,
                                 hwaddr offset)
{
    uint64_t *err = &s->slot[SHUB_SLOT_PIO_ERR + (slice >> 1)].value;

    if (*err & SHUB_PIO_ERR_WRITE) {
        *err |= SHUB_PIO_ERR_MULTI;
        return;
    }
    /* The first error latches its address and command (a write, 0xea). */
    *err = SHUB_PIO_ERR_WRITE | (offset & SHUB_PIO_ERR_ADDR_MASK);
    s->blind_cell[shub_blind_find(SHUB_LB_ERROR_DETAIL_1)] =
        SHUB_LB_ERROR_DETAIL_VALID | SHUB_LB_ERROR_CMD_WRITE;
    s->blind_cell[shub_blind_find(SHUB_LB_ERROR_DETAIL_2)] = offset >> 3;
    s->blind_cell[shub_blind_find(SHUB_PI_ERROR_DETAIL_1)] =
        offset & SHUB_PI_ERROR_ADDR_MASK;
}

/* PTC_1 completes the pair PTC_0 began: purge the page on the linked CPUs. */
static MemTxResult shub_ptc_store(SGIShubState *s, hwaddr offset, unsigned n,
                                  uint64_t value)
{
    SGIShubSlot *first = &s->slot[SHUB_SLOT_PTC_0];
    uint64_t ps, rid;
    bool purged = false;

    if (n == 0) {
        first->value = value;
        first->valid = true;
        return MEMTX_OK;
    }
    if (!first->valid) {
        return shub_unmodelled(offset, 8, true, value,
                               "purge address without its first word");
    }
    first->valid = false;
    ps = (first->value >> SHUB_PTC_0_PS_SHIFT) & SHUB_PTC_0_PS_MASK;
    rid = (first->value >> SHUB_PTC_0_RID_SHIFT) & SHUB_PTC_0_RID_MASK;
    for (unsigned i = 0; i < 4; i++) {
        if (s->slice_cpu[i]) {
            ia64_cpu_purge_tc(s->slice_cpu[i], value, ps, rid,
                              first->value & SHUB_PTC_0_ALAT);
            purged = true;
        }
    }
    if (!purged) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub: purge reaches no processor: none "
                      "is linked to this node\n");
    }
    return MEMTX_OK;
}

/* Whether network port @port has a peer across an up cable. */
static bool shub_ni_linked(SGIShubState *s, unsigned port)
{
    Object *peer;
    unsigned peer_index;

    return sgi_net_port_neighbor(OBJECT(s), port, &peer, &peer_index);
}

static MemTxResult shub_read(void *opaque, hwaddr offset, uint64_t *data,
                             unsigned size, MemTxAttrs attrs)
{
    SGIShubState *s = opaque;
    const ShubRegSpec *spec;
    CPUState *cs;
    unsigned n;

    *data = 0;
    spec = shub_decode(offset, &n);
    if (!spec && shub_blind_find(offset) >= 0) {
        return shub_blind(s, offset, size, false, 0, data,
                          shub_blind_find(offset));
    }
    if (!spec && shub_aliased_cell(offset) >= 0) {
        return shub_blind(s, offset, size, false, 0, data,
                          shub_aliased_cell(offset));
    }
    if (!spec) {
        return shub_refuse(offset, size, false, 0, "register not modelled",
                           MEMTX_DECODE_ERROR);
    }
    if (spec->kind == K_LED) {
        return shub_unmodelled(offset, size, false, 0,
                               "register is not readable");
    }
    if (size != 8) {
        return shub_unmodelled(offset, size, false, 0,
                               "register is 64 bits wide");
    }

    switch (spec->kind) {
    case K_STORE:
    case K_CRB_MSG:
    case K_RTC_CTL:
    case K_MBIST_CTL:
    case K_BTE_LEN:
    case K_BTE_CTL:
    case K_VEC_PARMS:
    case K_VEC_STATUS:
    case K_ELECT_SET:
    case K_ALIAS_READ: {
        SGIShubSlot *slot = &s->slot[spec->slot + n];

        if (!slot->valid) {
            return shub_unmodelled(offset, size, false, 0,
                                   "reset value unknown and not yet written");
        }
        *data = slot->value;
        if (spec->slot == SHUB_SLOT_FW_1540) {
            /* Whether this read, like the one before, still sees bit 6. */
            s->fw_retry = s->fw_prev_set && (*data & SHUB_FW_1540_LOCK);
            s->fw_prev_set = *data & SHUB_FW_1540_LOCK;
        }
        return MEMTX_OK;
    }
    case K_RTC_INT_CONFIG:
        *data = s->rtc_int_config[n];
        return MEMTX_OK;
    case K_RTC_INT_ENABLE:
        *data = s->rtc_int_enable[n];
        return MEMTX_OK;
    case K_INT_CMP:
        *data = s->int_cmp[n];
        return MEMTX_OK;
    case K_SHUB_ID:
        *data = s->shub_id | SHUB_ID_IDENTITY;
        return MEMTX_OK;
    case K_LLP_CSR:
        /* Bit 13 (llp_stat bit 1): the PROM reads an I/O brick attached. */
        qemu_log_mask(LOG_UNIMP, "sgi-shub: link status bit 13 follows the "
                      "XIO peer, an approximation\n");
        *data = s->slot[SHUB_SLOT_LLP_CSR].value & ~(1ULL << 13);
        if (s->xio_peer) {
            *data |= 1ULL << 13;
        }
        return MEMTX_OK;
    case K_NI_STAT:
        *data = shub_ni_linked(s, n) ? SHUB_NI_LLP_LINKED : SHUB_NI_LLP_DOWN;
        return MEMTX_OK;
    case K_NI_ERR:
        *data = shub_ni_linked(s, n) ? 0 : SHUB_NI_ERR_DOWN;
        return MEMTX_OK;
    case K_NI_FLOW:
        qemu_log_mask(LOG_UNIMP, "sgi-shub: the link credit words are "
                      "constant\n");
        *data = shub_ni_linked(s, spec->slot) ? SHUB_NI_FLOW_UP :
                                                SHUB_NI_FLOW_DOWN;
        return MEMTX_OK;
    case K_CLK_SEL:
        /* Bits 1:0 pick the bus clock; 0 is the simplest supported one. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-shub: the bus clock select is an approximation\n");
        *data = 0;
        return MEMTX_OK;
    case K_RTC:
        *data = shub_rtc_count(s);
        /* The PROM times its waits with this pair: sample what it sees. */
        if (!(++s->rtc_reads % 4096)) {
            qemu_log_mask(LOG_UNIMP, "sgi-shub: SH_RTC read %u: 0x%" PRIx64
                          ", period field %" PRIu64 ", fw_word_1540 retry "
                          "path: %s\n", s->rtc_reads, *data,
                          (uint64_t)SHUB_RTC_PERIOD_FIELD(
                              s->slot[SHUB_SLOT_RTC_CTL].value),
                          s->fw_retry ? "yes" : "no");
        }
        return MEMTX_OK;
    case K_PIO_WRITE_STATUS:
    case K_PIO_WRITE_STATUS_ALIAS:
        /* PIO writes complete synchronously, so the count is always idle. */
        if (!s->pio_status_logged) {
            s->pio_status_logged = true;
            qemu_log_mask(LOG_UNIMP,
                          "sgi-shub: PIO write status is always idle\n");
        }
        *data = SHUB_PIO_WRITE_STATUS_IDLE |
                s->slot[SHUB_SLOT_PIO_ERR + n].value;
        return MEMTX_OK;
    case K_CHIP_ID:
        *data = (SHUB_MD_REG_0000_0000_PART <<
                 SHUB_MD_REG_0000_0000_PART_NUMBER_SHIFT) |
                (((s->shub_id >> SHUB_SHUB_ID_REVISION_SHIFT) &
                  SHUB_SHUB_ID_REVISION_MASK) <<
                 SHUB_MD_REG_0000_0000_REVISION_SHIFT);
        return MEMTX_OK;
    case K_SLICE_REC:
        /* Any value satisfies the PROM; it only becomes a progress code. */
        if (!s->slice_rec_logged) {
            s->slice_rec_logged = true;
            qemu_log_mask(LOG_UNIMP,
                          "sgi-shub: the slice record is an approximation\n");
        }
        *data = 0;
        return MEMTX_OK;
    case K_PI_CREDITS:
        /* Eight credits: the PROM then skips its block-transfer top-up. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-shub: the credit count is an approximation\n");
        *data = 8;
        return MEMTX_OK;
    case K_PI_CAM_READ:
        /* An empty CAM: the PROM's scan ends after one pass. */
        *data = 0;
        return MEMTX_OK;
    case K_LB_ERROR_SUMMARY:
        /* No error is ever raised, so none is pending (inferred). */
        *data = 0;
        return MEMTX_OK;
    case K_DIR_RESULT:
        /* Op 80 would load a directory entry here; the PROM never tests it. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-shub: the directory result reads 0\n");
        *data = 0;
        return MEMTX_OK;
    case K_SLICE_PRESENT:
        /*
         * An active bit per front-side bus that has a processor, slice / 2,
         * and the ready bit. Hardware was only read with both buses in use,
         * so ready with one active bit is inferred.
         */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-shub: slice presence follows the CPU ids\n");
        *data = 0;
        if (shub_has_slice_cpus(s)) {
            for (unsigned i = 0; i < 4; i++) {
                *data |= s->slice_cpu[i] ? 1ULL << (i / 2) : 0;
            }
        } else {
            CPU_FOREACH(cs) {
                *data |= 1ULL << (shub_slice_of(cs) / 2);
            }
        }
        if (*data) {
            *data |= SHUB_FSB_CPUS_READY;
        }
        return MEMTX_OK;
    case K_LOCK_STATUS:
    case K_LOCK2_STATUS: {
        /* A read takes the lock: it returns the bit and sets it (inferred). */
        if (!s->lock_read_logged) {
            s->lock_read_logged = true;
            qemu_log_mask(LOG_UNIMP, "sgi-shub: a lock read takes the lock "
                          "(approximation)\n");
        }
        uint64_t *lock = &s->slot[SHUB_SLOT_LOCK +
                                  (spec->kind == K_LOCK2_STATUS)].value;

        *data = *lock;
        *lock = 1;
        return MEMTX_OK;
    }
    case K_EVENT:
    case K_EVENT_ALIAS:
        *data = s->event;
        return MEMTX_OK;
    case K_EVENT_OVERFLOW_ALIAS:
        *data = s->slot[SHUB_SLOT_EVENT_OVF].value;
        return MEMTX_OK;
    default:
        return shub_unmodelled(offset, size, false, 0,
                               "register is not readable");
    }
}

/* The cacheable address of a block-transfer address, in any node's memory. */
static MemTxResult shub_bte_phys(SGIShubState *s, hwaddr offset, uint64_t addr,
                                 uint64_t *phys)
{
    if ((addr >> 49) || (addr & (3ULL << 36))) {
        return shub_unmodelled(offset, 8, true, 0,
                               "copy address is not a memory address");
    }
    *phys = (addr & (SHUB_SHUB_ID_NASID_MASK << SGI_SHUB_NASID_SHIFT)) |
            SGI_SHUB_CACHEABLE_BASE | (addr & ((1ULL << 36) - 1));
    return MEMTX_OK;
}

/*
 * A plain copy or zero fill runs to completion inside the control write, in
 * 4 KiB chunks under the BQL; the length field bounds it to under 8 MiB.
 */
static MemTxResult shub_bte_run(SGIShubState *s, hwaddr offset, unsigned n,
                                bool fill)
{
    uint64_t len = (s->slot[SHUB_SLOT_BTE_LEN + n].value &
                    SHUB_II_BTE_LENGTH_STATUS_LENGTH_MASK) << 7;
    uint8_t buf[4096] = { 0 };
    uint64_t src = 0, dst;
    MemTxResult r;

    if (!s->slot[SHUB_SLOT_BTE_DST + n].valid ||
        (!fill && !s->slot[SHUB_SLOT_BTE_SRC + n].valid)) {
        return shub_unmodelled(offset, 8, true, 0,
                               "transfer before its addresses are written");
    }
    r = shub_bte_phys(s, offset, s->slot[SHUB_SLOT_BTE_DST + n].value, &dst);
    if (r == MEMTX_OK && !fill) {
        r = shub_bte_phys(s, offset, s->slot[SHUB_SLOT_BTE_SRC + n].value,
                          &src);
    }
    if (r != MEMTX_OK) {
        return r;
    }
    for (uint64_t done = 0; done < len; done += sizeof(buf)) {
        uint64_t chunk = MIN(len - done, sizeof(buf));

        if ((!fill && address_space_read(&s->dma_as, src + done,
                                         MEMTXATTRS_UNSPECIFIED, buf, chunk)) ||
            address_space_write(&s->dma_as, dst + done,
                                MEMTXATTRS_UNSPECIFIED, buf, chunk)) {
            return shub_unmodelled(offset, 8, true, 0,
                                   "transfer reached no memory");
        }
    }
    return MEMTX_OK;
}

/*
 * With the notify attribute the engine ends by writing the final status word
 * to the notification address: length 0, no busy, no error, so 0.
 */
static MemTxResult shub_bte_notify(SGIShubState *s, hwaddr offset, unsigned n)
{
    uint64_t phys, status = 0;
    MemTxResult r;

    if (!s->slot[SHUB_SLOT_BTE_NOTIFY + n].valid) {
        return shub_unmodelled(offset, 8, true, 0,
                               "notify before its address is written");
    }
    r = shub_bte_phys(s, offset, s->slot[SHUB_SLOT_BTE_NOTIFY + n].value,
                      &phys);
    if (r != MEMTX_OK) {
        return r;
    }
    if (address_space_write(&s->dma_as, phys, MEMTXATTRS_UNSPECIFIED, &status,
                            sizeof(status))) {
        return shub_unmodelled(offset, 8, true, 0,
                               "notification reached no memory");
    }
    return MEMTX_OK;
}

static MemTxResult shub_bte_copy(SGIShubState *s, hwaddr offset, unsigned n)
{
    MemTxResult r = shub_bte_run(s, offset, n, false);

    if (r == MEMTX_OK) {
        r = shub_bte_notify(s, offset, n);
    }
    if (r != MEMTX_OK) {
        return r;
    }
    s->slot[SHUB_SLOT_BTE_CTL + n].value = SHUB_II_BTE_CONTROL_NOTIFY_INPLACE;
    s->slot[SHUB_SLOT_BTE_CTL + n].valid = true;
    s->slot[SHUB_SLOT_BTE_LEN + n].value = 0;
    return MEMTX_OK;
}

/*
 * Send the request VEC_PARMS holds; it completes inside the start write. No
 * reply leaves VEC_STATUS clear, so the PROM's poll times out.
 */
static void shub_vec_start(SGIShubState *s)
{
    uint64_t parms = s->slot[SHUB_SLOT_VEC_PARMS].value;
    uint64_t route = s->slot[SHUB_SLOT_VEC_ROUTE].value;
    unsigned port = (parms >> 1) & 1;
    bool write = parms & 1;
    SGINetPacket packet = {
        .op = write ? SGI_NET_PACKET_WRITE : SGI_NET_PACKET_READ,
        .addr = parms & SHUB_VEC_ADDR_MASK,
        .data = s->slot[SHUB_SLOT_VEC_DATA].value,
    };
    SGINetPacketResult result;

    /* The port picked the first hop; a 0 or 0xf nibble ends the rest. */
    for (unsigned hop = 0; hop < SGI_NET_PORT_MAX_HOPS; hop++) {
        unsigned nibble = (route >> (4 * hop)) & 0xf;

        if (!nibble || nibble == SHUB_VEC_ROUTE_END) {
            break;
        }
        packet.vector |= (uint64_t)nibble << (4 * hop);
    }
    /* sgi_net_port_forward() consumes the low nibble: the exit port's own. */
    packet.vector = packet.vector << 4 | (port + 1);
    result = sgi_net_port_forward(OBJECT(s), port, port, &packet,
                                  &error_abort);
    if (result != SGI_NET_PACKET_OK) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub: vector request to 0x%" PRIx64
                      " got no reply (%s)\n", packet.addr,
                      result == SGI_NET_PACKET_ERROR ? "refused" :
                      "nothing answered");
        return;
    }
    s->slot[SHUB_SLOT_VEC_STATUS].value = SHUB_VEC_VALID |
        (parms & SHUB_VEC_PIO_ID_MASK) | packet.addr | write;
    if (!write) {
        s->slot[SHUB_SLOT_VEC_RDDATA].value = packet.value;
    }
}

/* Logs the per-slice progress words the die routine wrote before parking. */
static void shub_log_die_history(SGIShubState *s)
{
    for (int i = 0; i < SHUB_CPU_HIST_COUNT; i++) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-shub: nasid %u quiesce store: history[%d]=0x%016"
                      PRIx64 "\n", sgi_shub_nasid(s), i,
                      s->slot[SHUB_SLOT_HIST + i].value);
    }
}

static MemTxResult shub_write(void *opaque, hwaddr offset, uint64_t value,
                              unsigned size, MemTxAttrs attrs)
{
    SGIShubState *s = opaque;
    const ShubRegSpec *spec;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    unsigned n;

    spec = shub_decode(offset, &n);
    if (!spec && shub_blind_find(offset) >= 0) {
        return shub_blind(s, offset, size, true, value, NULL,
                          shub_blind_find(offset));
    }
    if (!spec && shub_aliased_cell(offset) >= 0) {
        return shub_unmodelled(offset, size, true, value,
                               "only a clear through the alias is known");
    }
    if (!spec) {
        return shub_refuse(offset, size, true, value, "register not modelled",
                           MEMTX_DECODE_ERROR);
    }
    if (size != (spec->kind == K_LED ? 2 : 8)) {
        return shub_unmodelled(offset, size, true, value,
                               "wrong access width");
    }

    switch (spec->kind) {
    case K_LLP_CSR:
        s->slot[SHUB_SLOT_LLP_CSR].value = value;
        return MEMTX_OK;
    case K_VEC_PARMS:
        s->slot[spec->slot].value = value & ~(SHUB_VEC_START | SHUB_VEC_BUSY);
        if (value & SHUB_VEC_START) {
            shub_vec_start(s);
        }
        return MEMTX_OK;
    case K_VEC_STATUS:
        if (value) {
            return shub_unmodelled(offset, size, true, value,
                                   "only a clear is known");
        }
        s->slot[spec->slot].value = 0;
        return MEMTX_OK;
    case K_NI_ERR:
        /*
         * The PROM writes the word back without POWER_NOT_OK and looks whether
         * the bit returns, as it does on an open port. No count is kept.
         */
        return MEMTX_OK;
    case K_CRB_MSG:
        /*
         * Only the local-window store is the PAL fault exit (approximation:
         * the global-window store, from the die routine, is merely kept).
         */
        if (value == SHUB_CRB_QUIESCE) {
            if (s->local_window_store) {
                shub_log_die_history(s);
                return shub_unmodelled(offset, size, true, value,
                                       "firmware fatal-error exit: PAL reported a fault");
            }
            shub_log_die_history(s);
        }
        s->slot[SHUB_SLOT_CRB_MSG].value = value;
        return MEMTX_OK;
    case K_II_INT: {
        CPUState *cs;

        /* Data is 0x100 | vector: the send bit and the vector. Inferred. */
        if (!(value & 0x100) || (value & ~0x1ffULL)) {
            return shub_unmodelled(offset, size, true, value,
                                   "interrupt packet layout not known");
        }
        cs = shub_cpu_for_pid(s, (s->slot[SHUB_SLOT_II_INT_CFG + n].value >>
                                  SHUB_II_INT_CONFIG_PID_SHIFT) &
                                 SHUB_II_INT_CONFIG_PID_MASK);
        if (!cs || ((value & 0xff) != 0 && (value & 0xff) != 2 &&
                    (value & 0xff) < 16)) {
            return shub_unmodelled(offset, size, true, value,
                                   "no processor or reserved vector");
        }
        ia64_sapic_set_irq(cs, value & 0xff);
        /* Event bit 29 or 30 for INT0 or INT1 (inferred). */
        s->event |= 1ULL << (SHUB_EVENT_OCCURRED_II_INT0_SHIFT + n);
        return MEMTX_OK;
    }
    case K_ELECT_SET:
        /* The alias takes a value only while SH_SCRATCH1 reads 0. */
        if (s->slot[spec->slot + n].value) {
            return MEMTX_OK;
        }
        /* fall through */
    case K_STORE:
        s->slot[spec->slot + n].value = spec->keep ? value & spec->keep : value;
        s->slot[spec->slot + n].valid = true;
        return MEMTX_OK;
    case K_MBIST_CTL: {
        uint64_t op = MBIST_OP(value);

        /* Only the operations the PROM issues; the rest have no contract. */
        if ((value & MBIST_GO) && op != 0 && op != 1 && op != 2 && op != 7 &&
            op != 16 && op != 48 && op != 64 && op != 80) {
            return shub_unmodelled(offset, size, true, value,
                                   "engine operation not in the PROM's list");
        }
        /*
         * Every run completes at once and passes: go and fail read clear.
         * No DRAM is modelled, so a compare cannot fail.
         */
        s->slot[spec->slot].value = value & ~(MBIST_GO | MBIST_FAIL);
        s->slot[spec->slot].valid = true;
        return MEMTX_OK;
    }
    case K_BTE_LEN:
        /* A write loads the length and sets busy; a zero length stays idle. */
        s->slot[spec->slot + n].value =
            value & SHUB_II_BTE_LENGTH_STATUS_LENGTH_MASK;
        if (s->slot[spec->slot + n].value) {
            s->slot[spec->slot + n].value |=
                SHUB_II_BTE_LENGTH_STATUS_BUSY_MASK <<
                SHUB_II_BTE_LENGTH_STATUS_BUSY_SHIFT;
        }
        s->slot[spec->slot + n].valid = true;
        return MEMTX_OK;
    case K_BTE_CTL: {
        const uint64_t zerofill = SHUB_II_BTE_CONTROL_ZEROFILL_INPLACE;
        const uint64_t notify = SHUB_II_BTE_CONTROL_NOTIFY_INPLACE;

        if (value == notify) {
            return shub_bte_copy(s, offset, n);
        }
        if ((value & ~(zerofill | notify)) || !(value & zerofill)) {
            return shub_unmodelled(offset, size, true, value,
                                   "block transfer mode not modelled");
        }
        /* The PROM may fill before it has set a destination: store only. */
        if (s->slot[SHUB_SLOT_BTE_DST + n].valid) {
            MemTxResult r = shub_bte_run(s, offset, n, true);

            if (r == MEMTX_OK && (value & notify)) {
                r = shub_bte_notify(s, offset, n);
            }
            if (r != MEMTX_OK) {
                return r;
            }
        }
        s->slot[spec->slot + n].value = value;
        s->slot[spec->slot + n].valid = true;
        /* The transfer finishes at once: a fill has written its zeros. */
        s->slot[SHUB_SLOT_BTE_LEN + n].value = 0;
        return MEMTX_OK;
    }
    case K_RTC_CTL: {
        SGIShubSlot *ctl = &s->slot[SHUB_SLOT_RTC_CTL];

        /* Keep the count continuous across a period or enable change. */
        s->rtc_base_count = shub_rtc_count(s);
        ctl->value = value;
        ctl->valid = true;
        s->rtc_base_ns = now;
        shub_comparator_rearm_all(s);
        return MEMTX_OK;
    }
    case K_RTC:
        if (value & ~SHUB_RTC_MASK) {
            return shub_unmodelled(offset, size, true, value,
                                   "bits above the 55-bit counter");
        }
        s->rtc_base_count = value;
        s->rtc_base_ns = now;
        shub_comparator_rearm_all(s);
        return MEMTX_OK;
    case K_SHUB_ID:
        /* The PROM rewrites only the NASID, size code and nodes-per-bit. */
        if ((value ^ s->shub_id) &
            ~(SHUB_ID_WRITABLE | SHUB_ID_IDENTITY_MASK)) {
            return shub_unmodelled(offset, size, true, value,
                                   "bits outside the NASID, size and node fields");
        }
        s->shub_id = value & ~SHUB_ID_IDENTITY_MASK;
        shub_global_remap(s);
        return MEMTX_OK;
    case K_RTC_INT_CONFIG:
        if (value & ~SHUB_RTC_CONFIG_MASK) {
            return shub_unmodelled(offset, size, true, value,
                                   "bits outside the defined fields");
        }
        s->rtc_int_config[n] = value;
        return MEMTX_OK;
    case K_RTC_INT_ENABLE:
        if (value & ~(uint64_t)SHUB_RTC_ENABLE_MASK) {
            return shub_unmodelled(offset, size, true, value,
                                   "bits outside the enable field");
        }
        s->rtc_int_enable[n] = value;
        shub_comparator_arm(s, n, true);
        return MEMTX_OK;
    case K_INT_CMP:
        if (value & ~SHUB_INT_CMP_COMPARE_MASK) {
            return shub_unmodelled(offset, size, true, value,
                                   "bits outside the compare field");
        }
        s->int_cmp[n] = value;
        shub_comparator_arm(s, n, true);
        return MEMTX_OK;
    case K_PI_CAM_CONTROL:
        /* Linux's value, or a lookup: bit 63 and an entry number (inferred). */
        if (value != SHUB_PI_CAM_WAR_VALUE &&
            (value >> 7) != (1ULL << 56)) {
            return shub_unmodelled(offset, size, true, value,
                                   "value not known");
        }
        qemu_log_mask(LOG_UNIMP, "sgi-shub: pi_cam_control write ignored: "
                      "CRB CAM not modelled\n");
        return MEMTX_OK;
    case K_PIO_WRITE_STATUS_ALIAS:
        /* Write-one-to-clear of the error bits and the address (inferred). */
        if (value != SHUB_PIO_WRITE_STATUS_ALIAS_CLEAR &&
            value != SHUB_PIO_ALIAS_CLEAR_ALL) {
            return shub_unmodelled(offset, size, true, value,
                                   "value not known");
        }
        s->slot[SHUB_SLOT_PIO_ERR + n].value &= ~value;
        return MEMTX_OK;
    case K_PIO_ERR_HOLE:
        /* No register here: the PROM's self-test expects the write to fail. */
        qemu_log_mask(LOG_UNIMP, "sgi-shub: store to the unnamed register at "
                      "0x%" HWADDR_PRIx " raises a PIO write error\n", offset);
        /* A store from the network fails at its issuer. */
        if (s->origin) {
            shub_pio_write_error(s->origin, s->origin_slice, offset);
        } else {
            shub_pio_write_error(s, shub_issuing_slice(), offset);
        }
        return MEMTX_OK;
    case K_LED:
        s->led[n] = value;
        return MEMTX_OK;
    case K_WRITE_ONLY:
        /* The PROM never reads these; the effect of the write is unknown. */
        qemu_log_mask(LOG_UNIMP, "sgi-shub: write at 0x%" HWADDR_PRIx
                      " ignored: effect unknown\n", offset);
        return MEMTX_OK;
    case K_LOCK:
    case K_LOCK2:
        /* Only the release is known: a write of 0 frees the lock. */
        if (value) {
            return shub_unmodelled(offset, size, true, value,
                                   "value not known");
        }
        s->slot[SHUB_SLOT_LOCK + (spec->kind == K_LOCK2)].value = 0;
        return MEMTX_OK;
    case K_IPI_INT:
        /* A message without the send bit has no documented effect. */
        if (!(value & SHUB_IPI_INT_SEND_INPLACE)) {
            return shub_unmodelled(offset, size, true, value,
                                   "send bit clear");
        }
        s->event |= SHUB_EVENT_OCCURRED_IPI_INT_INPLACE;
        return shub_deliver(s, offset, value);
    case K_PTC:
        return shub_ptc_store(s, offset, n, value);
    case K_EVENT:
        /* The PROM sets event bits by writing them; a one ORs in. */
        s->event |= value;
        return MEMTX_OK;
    case K_EVENT_ALIAS:
        /* A one clears a pending bit, bit 20 included while the line is up. */
        s->event &= ~value;
        return MEMTX_OK;
    case K_EVENT_OVERFLOW_ALIAS:
        /* The PROM writes 8 here beside the event alias; no source sets it. */
        s->slot[SHUB_SLOT_EVENT_OVF].value &= ~value;
        return MEMTX_OK;
    default:
        return shub_unmodelled(offset, size, true, value,
                               "register is not writable");
    }
}

/* A store through the local window is the one that takes the fatal exit. */
static MemTxResult shub_local_write(void *opaque, hwaddr offset,
                                    uint64_t value, unsigned size,
                                    MemTxAttrs attrs)
{
    SGIShubState *s = opaque;
    MemTxResult r;

    s->local_window_store = true;
    r = shub_write(opaque, offset, value, size, attrs);
    s->local_window_store = false;
    return r;
}

static const MemoryRegionOps shub_local_ops = {
    .read_with_attrs = shub_read,
    .write_with_attrs = shub_local_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static const MemoryRegionOps shub_ops = {
    .read_with_attrs = shub_read,
    .write_with_attrs = shub_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void shub_reset_hold(Object *obj, ResetType type)
{
    SGIShubState *s = SGI_SHUB(obj);

    s->shub_id = s->shub_id_reset;
    shub_global_remap(s);
    s->rtc_base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->rtc_base_count = 0;
    s->uart_line = false;
    s->pio_status_logged = false;
    s->slice_rec_logged = false;
    s->lock_read_logged = false;
    memset(s->slot, 0, sizeof(s->slot));
    shub_blind_reset(s);
    /* The board's node identity word, if it gave one. */
    s->slot[SHUB_SLOT_L1_STATE].value = s->scratch2_reset;
    s->slot[SHUB_SLOT_L1_STATE].valid = s->scratch2_reset != 0;
    /* The header's initial value: internal source, counter disabled. */
    s->slot[SHUB_SLOT_RTC_CTL].value = SHUB_RTC_CTL_RESET;
    s->slot[SHUB_SLOT_RTC_CTL].valid = true;
    /*
     * Registers the PROM reads before it writes and accepts any value from:
     * their real reset value is unknown, and zero is an approximation.
     */
    s->slot[SHUB_SLOT_CRB_MSG].value = SHUB_CRB_MESSAGE_CONTROL_RESET;
    for (int i = SHUB_SLOT_HIST; i < SHUB_SLOT_COUNT; i++) {
        s->slot[i].valid = true;
    }
    s->slot[SHUB_SLOT_PTC_0].valid = false;
    /* The 2.4 header's reset values. */
    s->slot[SHUB_SLOT_MD_REFRESH_0].value = 0x9cc300;
    s->slot[SHUB_SLOT_PRIV0].valid = true;
    s->slot[SHUB_SLOT_PRIV1].valid = true;
    s->slot[SHUB_SLOT_IPI_ACCESS].value = UINT64_MAX;
    s->slot[SHUB_SLOT_IPI_ACCESS].valid = true;
    /* A transfer needs its addresses written first, so the guards can refuse. */
    for (unsigned n = 0; n < 2; n++) {
        s->slot[SHUB_SLOT_BTE_SRC + n].valid = false;
        s->slot[SHUB_SLOT_BTE_DST + n].valid = false;
        s->slot[SHUB_SLOT_BTE_NOTIFY + n].valid = false;
    }
    /* The PROM reads these first: the 2.4 header's reset values (inferred). */
    s->slot[SHUB_SLOT_CRB_NACK].valid = true;
    s->slot[SHUB_SLOT_CRB_PRESCALE].valid = true;
    s->slot[SHUB_SLOT_CRB_SKID].valid = true;
    s->slot[SHUB_SLOT_CRB_SKID].value = 7;
    s->slot[SHUB_SLOT_PTC_PARMS].value = 0x7ffffffffULL;
    /* The five over-ride tables start with the header's values. */
    s->slot[SHUB_SLOT_TOPO + 292].value = 0x8000000000000000ULL;  /* NI0 */
    s->slot[SHUB_SLOT_TOPO + 293].value = 0x8000000000000000ULL;  /* NI1 */
    s->slot[SHUB_SLOT_TOPO + 726].value = 0x8000000000002000ULL;  /* MD */
    s->slot[SHUB_SLOT_TOPO + 727].value = 0x8000000000000000ULL;  /* IILB */
    s->slot[SHUB_SLOT_TOPO + 728].value = 0x8000000000002000ULL;  /* PI */
    s->slot[SHUB_SLOT_II].value = SHUB_II_WIDGET_ID_RESET;
    s->slot[SHUB_SLOT_LLP_RESET_EN].value = 1;
    s->slot[SHUB_SLOT_LLP_RESET_EN + 1].value = 1;
    /* The kernel header's reset value for these families is zero. */
    memset(s->rtc_int_config, 0, sizeof(s->rtc_int_config));
    memset(s->rtc_int_enable, 0, sizeof(s->rtc_int_enable));
    s->event = 0;
    shub_comparator_rearm_all(s);
    memset(s->int_cmp, 0, sizeof(s->int_cmp));
    memset(s->led, 0, sizeof(s->led));
}

static void shub_realize(DeviceState *dev, Error **errp)
{
    SGIShubState *s = SGI_SHUB(dev);

    if (!s->dma_mr) {
        error_setg(errp, "sgi-shub: the dma-memory link is not set");
        return;
    }
    if (s->no_cpus && (s->slice_cpu[0] || s->slice_cpu[1] ||
                       s->slice_cpu[2] || s->slice_cpu[3])) {
        error_setg(errp, "sgi-shub: no-cpus is set but a slice has a cpu");
        return;
    }
    address_space_init(&s->dma_as, s->dma_mr, "sgi-shub.dma");
    address_space_init(&s->global_as, &s->global_view, "sgi-shub.global");
    if (s->shub_id_reset & ~(SHUB_ID_WRITABLE |
        (SHUB_SHUB_ID_REVISION_MASK << SHUB_SHUB_ID_REVISION_SHIFT))) {
        error_setg(errp, "shub-id sets bits the model cannot qualify");
        return;
    }

    /* Mapping these in init would make the unrealized device own itself. */
    for (unsigned link = 0; link < 16; link++) {
        if (link == 1) {
            continue;
        }
        address_space_init(&s->widget_as[link], &s->widget_window[link],
                           "sgi-shub.widget");
        memory_region_add_subregion_overlap(&s->global_mmr,
                                            (uint64_t)link << 24,
                                            &s->widget_view[link], 1);
    }
    for (unsigned n = 1; n < 8; n++) {
        memory_region_add_subregion_overlap(&s->global_mmr,
                                            (uint64_t)n << 29,
                                            &s->big_window[n], 1);
    }
}

static const MemoryRegionOps shub_xio_ops;
static const MemoryRegionOps shub_widget_ops;
static const MemoryRegionOps shub_big_ops;
static const MemoryRegionOps shub_remote_ops;

static void shub_init(Object *obj)
{
    SGIShubState *s = SGI_SHUB(obj);

    notifier_list_init(&s->nasid_notifiers);
    memory_region_init_io(&s->local_mmr, obj, &shub_local_ops, s,
                          "sgi-shub.local-mmr", SGI_SHUB_MMR_SIZE);
    memory_region_init_io(&s->global_mmr, obj, &shub_ops, s,
                          "sgi-shub.global-mmr", SGI_SHUB_MMR_SIZE);
    memory_region_init_io(&s->remote_mmr, obj, &shub_remote_ops, s,
                          "sgi-shub.remote", SGI_SHUB_NASID_SPACE);
    /*
     * An alias at 0 of the root's size is collapsed to its target, which then
     * renders at its own address: the alias sits one window up instead.
     */
    memory_region_init(&s->global_view, obj, "sgi-shub.global-view",
                       2 * SGI_SHUB_MMR_SIZE);
    memory_region_init_alias(&s->global_alias, obj, "sgi-shub.global-alias",
                             &s->global_mmr, 0, SGI_SHUB_MMR_SIZE);
    memory_region_add_subregion(&s->global_view, SGI_SHUB_MMR_SIZE,
                                &s->global_alias);
    memory_region_init_io(&s->xio_packet, obj, &shub_xio_ops, s,
                          "sgi-shub.xio-packet", 1ULL << 48);
    for (unsigned link = 0; link < 16; link++) {
        if (link == 1) {
            continue;
        }
        memory_region_init(&s->widget_window[link], obj,
                           "sgi-shub.widget-window", SHUB_WIDGET_SPACE);
        s->widget_arg[link] = (struct SGIShubWidgetArg){ s, link };
        memory_region_init_io(&s->widget_view[link], obj, &shub_widget_ops,
                              &s->widget_arg[link], "sgi-shub.widget-view",
                              SHUB_WIDGET_WINDOW);
        /* A widget access re-enters memory through widget_as. */
        s->widget_view[link].disable_reentrancy_guard = true;
    }
    for (unsigned n = 1; n < 8; n++) {
        s->big_arg[n] = (struct SGIShubWidgetArg){ s, n };
        memory_region_init_io(&s->big_window[n], obj, &shub_big_ops,
                              &s->big_arg[n], "sgi-shub.big-window",
                              SHUB_BIG_WINDOW);
        s->big_window[n].disable_reentrancy_guard = true;
    }
    for (unsigned n = 0; n < 4; n++) {
        s->comparator_arg[n] = (struct SGIShubTimerArg){ s, n };
        s->comparator[n] = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                        shub_comparator_fire,
                                        &s->comparator_arg[n]);
    }
    qdev_init_gpio_in_named(DEVICE(obj), shub_uart_irq, "uart-irq", 1);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->local_mmr);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->global_mmr);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->remote_mmr);
}

static void shub_finalize(Object *obj)
{
    SGIShubState *s = SGI_SHUB(obj);

    for (unsigned n = 0; n < 4; n++) {
        timer_free(s->comparator[n]);
    }
    for (unsigned link = 0; link < 16; link++) {
        if (s->widget_as[link].root) {
            address_space_destroy(&s->widget_as[link]);
        }
    }
    if (s->prom_flash_as.root) {
        address_space_destroy(&s->prom_flash_as);
    }
    if (s->dma_as.root) {
        address_space_destroy(&s->dma_as);
    }
    if (s->global_as.root) {
        address_space_destroy(&s->global_as);
    }
    if (s->nasid_map) {
        g_hash_table_destroy(s->nasid_map);
    }
}

#define SHUB_SLICE_CPU(n) \
    DEFINE_PROP_LINK("slice" #n "-cpu", SGIShubState, slice_cpu[n], \
                     TYPE_CPU, CPUState *)

static const Property shub_properties[] = {
    SHUB_SLICE_CPU(0),
    SHUB_SLICE_CPU(1),
    SHUB_SLICE_CPU(2),
    SHUB_SLICE_CPU(3),
    DEFINE_PROP_BOOL("no-cpus", SGIShubState, no_cpus, false),
    DEFINE_PROP_UINT64("shub-id", SGIShubState, shub_id_reset,
                       SGI_SHUB_ID_DEFAULT),
    DEFINE_PROP_UINT64("scratch2-reset", SGIShubState, scratch2_reset, 0),
    DEFINE_PROP_LINK("dma-memory", SGIShubState, dma_mr, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_LINK("ni0-cable", SGIShubState, ni_cable[0],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
    DEFINE_PROP_LINK("ni1-cable", SGIShubState, ni_cable[1],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
};

static int shub_post_load(void *opaque, int version_id)
{
    shub_global_remap(opaque);
    shub_comparator_rearm_all(opaque);
    return 0;
}

static const VMStateDescription vmstate_shub_slot = {
    .name = "sgi-shub/slot",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(value, SGIShubSlot),
        VMSTATE_BOOL(valid, SGIShubSlot),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription shub_vmstate = {
    .name = "sgi-shub",
    .version_id = 2,
    .minimum_version_id = 2,
    .post_load = shub_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(shub_id, SGIShubState),
        VMSTATE_INT64(rtc_base_ns, SGIShubState),
        VMSTATE_UINT64(rtc_base_count, SGIShubState),
        VMSTATE_STRUCT_ARRAY(slot, SGIShubState, SHUB_SLOT_COUNT, 1,
                             vmstate_shub_slot, SGIShubSlot),
        VMSTATE_UINT64(event, SGIShubState),
        VMSTATE_BOOL(uart_line, SGIShubState),
        VMSTATE_UINT64_ARRAY(rtc_int_config, SGIShubState, 4),
        VMSTATE_UINT64_ARRAY(rtc_int_enable, SGIShubState, 4),
        VMSTATE_UINT64_ARRAY(int_cmp, SGIShubState, 4),
        VMSTATE_UINT16_ARRAY(led, SGIShubState, 4),
        VMSTATE_UINT64_ARRAY(blind_cell, SGIShubState, SGI_SHUB_BLIND_CELLS),
        VMSTATE_END_OF_LIST()
    },
};

typedef struct ShubReach {
    Object *target;             /* the first target found with the NASID */
    unsigned count;
} ShubReach;

static bool shub_map_collect(Object *port, unsigned index, void *opaque)
{
    SGISn2NasidTargetClass *tc;
    GHashTable *map = opaque;
    gpointer key;
    ShubReach *reach;

    if (!object_dynamic_cast(port, TYPE_SGI_SN2_NASID_TARGET)) {
        return false;
    }
    tc = SGI_SN2_NASID_TARGET_GET_CLASS(port);
    key = GUINT_TO_POINTER(tc->nasid(port));
    reach = g_hash_table_lookup(map, key);
    if (!reach) {
        reach = g_new0(ShubReach, 1);
        reach->target = port;
        g_hash_table_insert(map, key, reach);
    }
    reach->count++;
    return false;
}

/* The targets reachable over up cables by NASID; the map is cached. */
static GHashTable *shub_reach_map(SGIShubState *s)
{
    if (!s->nasid_map) {
        s->nasid_map = g_hash_table_new_full(g_direct_hash, g_direct_equal,
                                             NULL, g_free);
    }
    if (s->nasid_map_generation != sgi_sn2_nasid_generation()) {
        g_hash_table_remove_all(s->nasid_map);
        sgi_net_port_find(OBJECT(s), shub_map_collect, s->nasid_map, NULL,
                          NULL);
        s->nasid_map_generation = sgi_sn2_nasid_generation();
    }
    return s->nasid_map;
}

/* The targets reachable over up cables with @nasid. */
static const ShubReach *shub_reach(SGIShubState *s, unsigned nasid)
{
    return g_hash_table_lookup(shub_reach_map(s), GUINT_TO_POINTER(nasid));
}

/* The SHub a unique reachable entry names, or NULL. */
static SGIShubState *shub_reach_shub(const ShubReach *reach)
{
    return reach->count == 1 && object_dynamic_cast(reach->target,
                                                    TYPE_SGI_SHUB) ?
           SGI_SHUB(reach->target) : NULL;
}

/*
 * The SHub whose clock @s counts: @s, or as a slave the reachable own-clock
 * SHub of lowest NASID (approximation: its own writes are not kept).
 */
static SGIShubState *shub_rtc_clock(SGIShubState *s)
{
    SGIShubState *master = s;
    unsigned lowest = UINT_MAX;
    GHashTableIter it;
    gpointer nasid, reach;

    if (shub_rtc_source(s) == SHUB_RTC_SOURCE_OWN) {
        return s;
    }
    g_hash_table_iter_init(&it, shub_reach_map(s));
    while (g_hash_table_iter_next(&it, &nasid, &reach)) {
        SGIShubState *peer = shub_reach_shub(reach);

        if (peer && shub_rtc_source(peer) == SHUB_RTC_SOURCE_OWN &&
            GPOINTER_TO_UINT(nasid) < lowest) {
            master = peer;
            lowest = GPOINTER_TO_UINT(nasid);
        }
    }
    return master;
}

/* The master's count or running state moved: its slaves' comparators follow. */
static void shub_rtc_rearm_slaves(SGIShubState *master)
{
    GHashTableIter it;
    gpointer reach;

    g_hash_table_iter_init(&it, shub_reach_map(master));
    while (g_hash_table_iter_next(&it, NULL, &reach)) {
        SGIShubState *peer = shub_reach_shub(reach);

        if (peer && shub_rtc_clock(peer) == master) {
            for (unsigned n = 0; n < 4; n++) {
                shub_comparator_arm(peer, n, false);
            }
        }
    }
}

MemTxResult sgi_shub_global_rw(SGIShubState *s, SGIShubState *from,
                               unsigned slice, hwaddr offset, uint64_t *value,
                               unsigned size, bool write)
{
    SGIShubState *outer = s->origin;
    unsigned outer_slice = s->origin_slice;
    uint8_t buf[8];
    MemTxResult res;

    s->origin = from;
    s->origin_slice = slice;
    if (write) {
        stn_le_p(buf, size, *value);
        res = address_space_write(&s->global_as, SGI_SHUB_MMR_SIZE + offset,
                                  MEMTXATTRS_UNSPECIFIED, buf, size);
    } else {
        res = address_space_read(&s->global_as, SGI_SHUB_MMR_SIZE + offset,
                                 MEMTXATTRS_UNSPECIFIED, buf, size);
        *value = ldn_le_p(buf, size);
    }
    s->origin = outer;
    s->origin_slice = outer_slice;
    return res;
}

/*
 * Reach the target holding @nasid; with none or several, refuse and say so.
 * @offset is the node offset, bit 35 set for the global window.
 */
static MemTxResult shub_remote_global(SGIShubState *s, unsigned nasid,
                                      hwaddr offset, uint64_t *value,
                                      unsigned size, bool write,
                                      unsigned slice)
{
    hwaddr a = ((hwaddr)nasid << SGI_SHUB_NASID_SHIFT) + offset;
    const ShubReach *reach = shub_reach(s, nasid);
    bool even = !(nasid & 1);

    if (!reach) {
        return shub_refuse(a, size, write, *value,
                           "no reachable node has this NASID",
                           MEMTX_DECODE_ERROR);
    }
    if (reach->count > 1) {
        return shub_unmodelled(a, size, write, *value,
                               "several reachable nodes have this NASID");
    }
    /* An even NASID is a SHub, an odd one a TIO (software expectation). */
    if (even != !!object_dynamic_cast(reach->target, TYPE_SGI_SHUB)) {
        return shub_unmodelled(a, size, write, *value,
                               "an even NASID names a SHub, an odd one not");
    }
    return SGI_SN2_NASID_TARGET_GET_CLASS(reach->target)->access(
        reach->target, s, slice, offset, value, size, write);
}

/* A SHub as a target: its global window, and no widget space. */
static MemTxResult shub_target_access(Object *target, SGIShubState *from,
                                      unsigned slice, hwaddr offset,
                                      uint64_t *value, unsigned size,
                                      bool write)
{
    if (!(offset & SHUB_GLOBAL_WINDOW_BIT)) {
        return shub_unmodelled(offset, size, write, *value,
                               "only a global window or memory is modelled");
    }
    return sgi_shub_global_rw(SGI_SHUB(target), from, slice,
                              offset & (SHUB_GLOBAL_WINDOW_BIT - 1), value,
                              size, write);
}

static unsigned shub_target_nasid(Object *target)
{
    return sgi_shub_nasid(SGI_SHUB(target));
}

/* An address nothing nearer answers: another node's window, or memory. */
static MemTxResult shub_remote_rw(SGIShubState *s, hwaddr a, uint64_t *value,
                                  unsigned size, bool write)
{
    if (SHUB_ADDR_SPACE(a) == SHUB_SPACE_MEMORY) {
        /* The PROM's scrub stores land here; hardware's answer is unknown. */
        if (!write) {
            return shub_unmodelled(a, size, false, 0,
                                   "no memory claim answers");
        }
        qemu_log_mask(LOG_UNIMP, "sgi-shub: store to 0x%" HWADDR_PRIx
                      " dropped: no memory claim (approximation)\n", a);
        return MEMTX_OK;
    }
    /* Bit 35 clear is widget space, which only an odd NASID's target has. */
    if (SHUB_ADDR_SPACE(a) != SHUB_SPACE_LOCAL ||
        (!(a & SHUB_GLOBAL_WINDOW_BIT) && !(SHUB_ADDR_NASID(a) & 1))) {
        return shub_unmodelled(a, size, write, *value,
                               "only a global window or memory is modelled");
    }
    return shub_remote_global(s, SHUB_ADDR_NASID(a),
                              a & (BIT_ULL(SGI_SHUB_NASID_SHIFT) - 1), value,
                              size, write, shub_issuing_slice());
}

static MemTxResult shub_remote_read(void *opaque, hwaddr addr, uint64_t *data,
                                    unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return shub_remote_rw(opaque, addr, data, size, false);
}

static MemTxResult shub_remote_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    MemTxResult res = shub_remote_rw(opaque, addr, &value, size, true);

    /* A store that failed is a PIO write error at its issuer. */
    if (res != MEMTX_OK) {
        shub_pio_write_error(opaque, shub_issuing_slice(), addr);
    }
    return res;
}

static const MemoryRegionOps shub_remote_ops = {
    .read_with_attrs = shub_remote_read,
    .write_with_attrs = shub_remote_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * A widget's packet to the SHub: 48 bits, bit 47 set for a register write at
 * (node << 36) + offset. Only the PIC's interrupt targets are modelled.
 */
/* The inbound access word has one bit for widget 0 and one for 8 to 15. */
static bool shub_inbound_widget_ok(uint64_t access, unsigned widget)
{
    if (widget == 0) {
        return access & 1;
    }
    return widget >= 8 && (access >> widget) & 1;
}

/* A PIC master's request to node RAM; a refused widget's view is unknown. */
static MemTxResult shub_inbound(SGIShubState *s, hwaddr addr, uint8_t *buf,
                                unsigned size, bool write, MemTxAttrs attrs)
{
    SGIXioSource source;
    uint64_t access = s->slot[SHUB_SLOT_II + 6].value;
    /* The packet's node field sits two bits below the processor's. */
    hwaddr dest = (((addr >> 36) & SHUB_SHUB_ID_NASID_MASK) <<
                   SGI_SHUB_NASID_SHIFT) | SGI_SHUB_CACHEABLE_BASE |
                  (addr & ((1ULL << 36) - 1));
    MemTxResult res;

    if (sgi_xio_source_from_attrs(attrs, &source) &&
        !shub_inbound_widget_ok(access, source.widget)) {
        return shub_unmodelled(addr, size, write, 0,
                               "inbound widget access is clear for the requester");
    }
    res = write ? address_space_write(&s->dma_as, dest,
                                      MEMTXATTRS_UNSPECIFIED, buf, size) :
                  address_space_read(&s->dma_as, dest,
                                     MEMTXATTRS_UNSPECIFIED, buf, size);
    if (res) {
        return shub_unmodelled(addr, size, write, 0,
                               "no memory at the address");
    }
    return MEMTX_OK;
}

static MemTxResult shub_xio_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    SGIShubState *s = opaque;
    uint64_t nasid = (s->shub_id >> SHUB_SHUB_ID_NASID_SHIFT) &
                     SHUB_SHUB_ID_NASID_MASK;
    hwaddr offset = addr & ((1ULL << 36) - 1);

    if (!(addr & (1ULL << 47))) {
        uint8_t buf[8];

        stn_be_p(buf, size, value);
        return shub_inbound(s, addr, buf, size, true, attrs);
    }
    if (size != 8) {
        return shub_unmodelled(addr, size, true, value,
                               "packet is 64 bits wide");
    }
    if (offset != SHUB_II_INT && offset != SHUB_II_INT + SHUB_II_INT_STRIDE) {
        return shub_unmodelled(addr, size, true, value,
                               "packet is not an interrupt");
    }
    if (((addr >> 36) & 0x7ff) != nasid) {
        /* It leaves by the network, as a store to the node's window. */
        return shub_remote_global(s, (addr >> 36) & 0x7ff,
                                  SHUB_GLOBAL_WINDOW_BIT | offset, &value,
                                  size, true, 0);
    }
    return shub_write(s, offset, value, size, attrs);
}

/*
 * Widget registers mirror a narrow access at o ^ (8 - N). PCI config and memory
 * windows are byte addressed: o ^ (4 - N), and 8 bytes move as two LE dwords.
 */
static bool shub_widget_pci_space(hwaddr addr)
{
    hwaddr head_offset = addr & 0x7fffff;

    if (addr >= 0x40000000) {
        return true;
    }
    return head_offset >= 0x20000 && head_offset < 0x29000 ? true :
           (head_offset >= 0x200000 && addr >= 0x200000);
}

static hwaddr shub_widget_lane(hwaddr addr, unsigned size)
{
    if (size <= 4 && shub_widget_pci_space(addr)) {
        return addr ^ (4 - size);
    }
    return addr ^ (8 - size);
}

static MemTxResult shub_widget_read_at(SGIShubState *s, unsigned link,
                                       hwaddr addr, uint64_t *data,
                                       unsigned size, MemTxAttrs attrs)
{
    AddressSpace *as = &s->widget_as[link];
    hwaddr mirror = shub_widget_lane(addr, size);
    MemTxResult res = MEMTX_OK;

    *data = 0;
    if (size == 8 && shub_widget_pci_space(addr) && !(addr & 7)) {
        uint64_t lo = 0, hi = 0;

        res = shub_widget_read_at(s, link, addr, &lo, 4, attrs);
        if (res == MEMTX_OK) {
            res = shub_widget_read_at(s, link, addr + 4, &hi, 4, attrs);
        }
        *data = lo | hi << 32;
        return res;
    }
    if (!is_power_of_2(size) || (addr & (size - 1))) {
        return shub_unmodelled(addr, size, false, 0,
                               "unaligned widget access");
    }
    switch (size) {
    case 1:
        *data = address_space_ldub(as, mirror, attrs, &res);
        break;
    case 2:
        *data = address_space_lduw_be(as, mirror, attrs, &res);
        break;
    case 4:
        *data = address_space_ldl_be(as, mirror, attrs, &res);
        break;
    default:
        *data = address_space_ldq_be(as, addr, attrs, &res);
        break;
    }
    return res == MEMTX_OK ? MEMTX_OK :
        shub_unmodelled(addr, size, false, 0, "no widget answers here");
}

static MemTxResult shub_widget_write_at(SGIShubState *s, unsigned link,
                                        hwaddr addr, uint64_t value,
                                        unsigned size, MemTxAttrs attrs)
{
    AddressSpace *as = &s->widget_as[link];
    hwaddr mirror = shub_widget_lane(addr, size);
    MemTxResult res = MEMTX_OK;

    if (size == 8 && shub_widget_pci_space(addr) && !(addr & 7)) {
        res = shub_widget_write_at(s, link, addr, (uint32_t)value, 4, attrs);
        if (res == MEMTX_OK) {
            res = shub_widget_write_at(s, link, addr + 4, value >> 32, 4,
                                       attrs);
        }
        return res;
    }
    if (!is_power_of_2(size) || (addr & (size - 1))) {
        return shub_unmodelled(addr, size, true, value,
                               "unaligned widget access");
    }
    switch (size) {
    case 1:
        address_space_stb(as, mirror, value, attrs, &res);
        break;
    case 2:
        address_space_stw_be(as, mirror, value, attrs, &res);
        break;
    case 4:
        address_space_stl_be(as, mirror, value, attrs, &res);
        break;
    default:
        address_space_stq_be(as, addr, value, attrs, &res);
        break;
    }
    return res == MEMTX_OK ? MEMTX_OK :
        shub_unmodelled(addr, size, true, value, "no widget answers here");
}

static MemTxResult shub_widget_read(void *opaque, hwaddr addr, uint64_t *data,
                                    unsigned size, MemTxAttrs attrs)
{
    struct SGIShubWidgetArg *arg = opaque;

    return shub_widget_read_at(arg->shub, arg->link, addr, data, size, attrs);
}

static MemTxResult shub_widget_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    struct SGIShubWidgetArg *arg = opaque;

    return shub_widget_write_at(arg->shub, arg->link, addr, value, size,
                                attrs);
}

/* Big window n uses ITTE n: widget 11:8, I/O space 12, address 4:0. */
static MemTxResult shub_big_target(SGIShubState *s, unsigned n, hwaddr addr,
                                   bool write, unsigned size, unsigned *widget,
                                   hwaddr *xtalk)
{
    uint64_t itte = s->slot[SHUB_SLOT_ITTE + n - 1].value;

    *widget = (itte >> 8) & 0xf;
    *xtalk = ((itte & 0x1f) << 29) | addr;
    if (itte & SHUB_II_ITTE_IOSP_INPLACE) {
        return shub_unmodelled(addr, size, write, 0,
                               "big window to I/O space not modelled");
    }
    if (*widget == 1 || !s->widget_as[*widget].root) {
        return shub_unmodelled(addr, size, write, 0,
                               "big window reaches no widget");
    }
    return MEMTX_OK;
}

static MemTxResult shub_big_read(void *opaque, hwaddr addr, uint64_t *data,
                                 unsigned size, MemTxAttrs attrs)
{
    struct SGIShubWidgetArg *arg = opaque;
    unsigned widget;
    hwaddr xtalk;

    *data = 0;
    if (shub_big_target(arg->shub, arg->link, addr, false, size, &widget,
                        &xtalk) != MEMTX_OK) {
        return MEMTX_ERROR;
    }
    return shub_widget_read_at(arg->shub, widget, xtalk, data, size, attrs);
}

static MemTxResult shub_big_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    struct SGIShubWidgetArg *arg = opaque;
    unsigned widget;
    hwaddr xtalk;

    if (shub_big_target(arg->shub, arg->link, addr, true, size, &widget,
                        &xtalk) != MEMTX_OK) {
        return MEMTX_ERROR;
    }
    return shub_widget_write_at(arg->shub, widget, xtalk, value, size, attrs);
}

static const MemoryRegionOps shub_big_ops = {
    .read_with_attrs = shub_big_read,
    .write_with_attrs = shub_big_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static const MemoryRegionOps shub_widget_ops = {
    .read_with_attrs = shub_widget_read,
    .write_with_attrs = shub_widget_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static MemTxResult shub_xio_read(void *opaque, hwaddr addr, uint64_t *data,
                                 unsigned size, MemTxAttrs attrs)
{
    uint8_t buf[8] = { 0 };
    MemTxResult res;

    *data = 0;
    if (addr & (1ULL << 47)) {
        return shub_unmodelled(addr, size, false, 0,
                               "widget register reads not modelled");
    }
    res = shub_inbound(opaque, addr, buf, size, false, attrs);
    *data = ldn_be_p(buf, size);
    return res;
}

static const MemoryRegionOps shub_xio_ops = {
    .read_with_attrs = shub_xio_read,
    .write_with_attrs = shub_xio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

MemoryRegion *sgi_shub_xio_packet_face(SGIShubState *s)
{
    return &s->xio_packet;
}

MemoryRegion *sgi_shub_widget_window(SGIShubState *s, unsigned link)
{
    return link >= 16 || link == 1 ? NULL : &s->widget_window[link];
}

static const char *shub_xio_describe(Object *port, unsigned int index)
{
    return "the SHub's I/O interface";
}

static MemoryRegion *shub_xio_packet_face_get(Object *port, unsigned int index)
{
    return sgi_shub_xio_packet_face(SGI_SHUB(port));
}

/* The SHub has one I/O interface, so every link index is the same port. */
static bool shub_xio_connect(Object *port, unsigned int index,
                             const SGIXioPeer *peer, Error **errp)
{
    SGI_SHUB(port)->xio_peer = true;
    return true;
}

static MemTxResult shub_xio_packet_rw(Object *port, unsigned int index,
                                      hwaddr address, void *buffer,
                                      size_t size, bool write,
                                      const SGIXioSource *source,
                                      SGIXioPacketAttrs packet_attrs)
{
    SGIShubState *s = SGI_SHUB(port);
    MemTxAttrs attrs = sgi_xio_source_attrs(source->widget);
    uint64_t value = 0;

    if (!(address & (1ULL << 47))) {
        return shub_inbound(s, address, buffer, size, write, attrs);
    }
    if (!write) {
        return shub_xio_read(s, address, &value, size, attrs);
    }
    if (size != 8) {
        return shub_unmodelled(address, size, true, 0,
                               "packet is 64 bits wide");
    }
    memcpy(&value, buffer, 8);
    return shub_xio_write(s, address, be64_to_cpu(value), size, attrs);
}

/* The registers the PROM's neighbour contract lists for a claimed node. */
static bool shub_net_listed(hwaddr a)
{
    return a == SHUB_MD_REG_0000_0000 || a == SHUB_SCRATCH1 ||
           a == SHUB_SCRATCH2 || a == SHUB_SHUB_ID ||
           a == SHUB_FW_WORD_1540 || a == SHUB_CPU_BITS ||
           a == 0x150031580ULL || a == SHUB_CRB_MESSAGE_CONTROL ||
           /* Tree-barrier slots a peer's PROM writes: 13f0, 13d0, 1570. */
           a == 0x1500313f0ULL || a == 0x1500313d0ULL ||
           a == 0x150031570ULL ||
           /* The link blocks, the routing tables, the flow and age words. */
           (a >= SHUB_NI_BLOCK && a < SHUB_NI_BLOCK + 2 * SHUB_NI_STRIDE) ||
           (a >= 0x150020000ULL && a < 0x150025000ULL) ||
           (a >= 0x1500303a0ULL && a < 0x150030620ULL);
}

/* Answer a terminal request from the registers; false is a refusal. */
static bool shub_net_access(SGIShubState *s, unsigned port,
                            SGINetPacket *packet)
{
    bool write = packet->op == SGI_NET_PACKET_WRITE;
    hwaddr a = packet->addr;

    if ((!write && packet->op != SGI_NET_PACKET_READ) || !shub_net_listed(a)) {
        return false;
    }
    if (a == SHUB_MD_REG_0000_0000) {
        /* Bit 56 is the port the request came in on (inferred). */
        uint64_t revision = (s->shub_id >> SHUB_SHUB_ID_REVISION_SHIFT) &
                            SHUB_SHUB_ID_REVISION_MASK;

        packet->value = (SHUB_MD_REG_0000_0000_PART <<
                         SHUB_MD_REG_0000_0000_PART_NUMBER_SHIFT) |
            (revision << SHUB_MD_REG_0000_0000_REVISION_SHIFT) |
            ((uint64_t)sgi_shub_nasid(s) << SHUB_SHUB_ID_NASID_SHIFT) |
            ((uint64_t)port << 56);
        return !write;
    }
    if (write && a == SHUB_CRB_MESSAGE_CONTROL) {
        /* Locally this store is a fatal exit; a neighbour's is only kept. */
        s->slot[SHUB_SLOT_CRB_MSG].value = packet->data;
        return true;
    }
    return (write ? shub_write(s, a, packet->data, 8, MEMTXATTRS_UNSPECIFIED) :
            shub_read(s, a, &packet->value, 8, MEMTXATTRS_UNSPECIFIED)) ==
           MEMTX_OK;
}

static SGINetPacketResult shub_net_receive(Object *port, unsigned index,
                                           SGINetPacket *packet, Error **errp)
{
    SGIShubState *s = SGI_SHUB(port);
    unsigned exit = packet->vector & 0xf;

    if (packet->vector) {
        /* Nibble 1 leaves by NI0, 2 by NI1. */
        if (exit != 1 && exit != 2) {
            return SGI_NET_PACKET_NONE;
        }
        return sgi_net_port_forward(port, index, exit - 1, packet, errp);
    }
    packet->source = sgi_shub_nasid(s);
    return shub_net_access(s, index, packet) ? SGI_NET_PACKET_OK :
                                               SGI_NET_PACKET_ERROR;
}

static const char *shub_net_describe(Object *port, unsigned index)
{
    return index == 0 ? "the SHub's NI0 port" : "the SHub's NI1 port";
}

static bool shub_net_forwards(Object *port, unsigned index)
{
    return true;
}

static bool shub_net_neighbor(Object *port, unsigned index, Object **peer_port,
                              unsigned *peer_index)
{
    SGIShubState *s = SGI_SHUB(port);

    return index < 2 && s->ni_cable[index] &&
           sgi_net_cable_neighbor(s->ni_cable[index], port, index, peer_port,
                                  peer_index);
}

/* Nothing is cached here; pass the flood on, once, to the wired peers. */
static void shub_net_peer_changed(Object *port, unsigned index)
{
    SGIShubState *s = SGI_SHUB(port);

    sgi_sn2_nasid_changed();
    if (s->net_generation == sgi_net_port_flood_current()) {
        return;
    }
    s->net_generation = sgi_net_port_flood_current();
    for (unsigned p = 0; p < 2; p++) {
        Object *peer;
        unsigned peer_index;

        if (s->ni_cable[p] &&
            sgi_net_cable_other_end(s->ni_cable[p], port, p, &peer,
                                    &peer_index)) {
            sgi_net_port_peer_changed(peer, peer_index);
        }
    }
}

static void shub_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGIXioPortClass *pc = SGI_XIO_PORT_CLASS(oc);
    SGINetPortClass *npc = SGI_NET_PORT_CLASS(oc);
    SGISn2NasidTargetClass *ntc = SGI_SN2_NASID_TARGET_CLASS(oc);

    shub_decode_table_build();
    shub_blind_table_build();
    dc->desc = "SGI SHub 1 node controller (local and global MMR windows)";
    dc->realize = shub_realize;
    dc->vmsd = &shub_vmstate;
    device_class_set_props(dc, shub_properties);
    rc->phases.hold = shub_reset_hold;
    pc->describe = shub_xio_describe;
    pc->packet_face = shub_xio_packet_face_get;
    pc->packet_rw = shub_xio_packet_rw;
    pc->connect = shub_xio_connect;
    npc->describe = shub_net_describe;
    npc->forwards = shub_net_forwards;
    npc->neighbor = shub_net_neighbor;
    npc->peer_changed = shub_net_peer_changed;
    npc->receive = shub_net_receive;
    ntc->nasid = shub_target_nasid;
    ntc->access = shub_target_access;
}

static const TypeInfo shub_type = {
    .name = TYPE_SGI_SHUB,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIShubState),
    .instance_init = shub_init,
    .instance_finalize = shub_finalize,
    .class_init = shub_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_XIO_PORT },
        { TYPE_SGI_NET_PORT },
        { TYPE_SGI_SN2_NASID_TARGET },
        { }
    },
};

bool sgi_shub_map_junk_bus(SGIShubState *s, unsigned device, MemoryRegion *mr,
                           Error **errp)
{
    hwaddr offset = SHUB_JUNK_BUS_LED + device * SGI_SHUB_JUNK_BUS_DEVICE_SIZE;

    if (device < SGI_SHUB_JUNK_BUS_FIRST_FREE ||
        device >= SGI_SHUB_JUNK_BUS_DEVICES) {
        error_setg(errp, "junk bus slot %u is not free to map", device);
        return false;
    }
    if (s->junk_bus_mapped[device]) {
        error_setg(errp, "junk bus slot %u is already mapped", device);
        return false;
    }
    if (memory_region_size(mr) > SGI_SHUB_JUNK_BUS_DEVICE_SIZE) {
        error_setg(errp, "a junk bus device decodes at most 64 KiB");
        return false;
    }
    memory_region_add_subregion_overlap(&s->local_mmr, offset, mr, 1);
    memory_region_init_alias(&s->junk_bus_alias[device], OBJECT(s),
                             "sgi-shub.junk-bus", mr, 0,
                             memory_region_size(mr));
    memory_region_add_subregion_overlap(&s->global_mmr, offset,
                                        &s->junk_bus_alias[device], 1);
    s->junk_bus_mapped[device] = true;
    return true;
}

/* The flash takes 32-bit accesses at most: a wide read goes as 16-bit beats. */
static MemTxResult shub_prom_flash_read(void *opaque, hwaddr addr,
                                        uint64_t *data, unsigned size,
                                        MemTxAttrs attrs)
{
    SGIShubState *s = opaque;
    uint64_t value = 0;

    *data = 0;
    if ((size != 2 && size != 8) || (addr & (size - 1))) {
        return shub_unmodelled(SGI_SHUB_PROM_FLASH_OFFSET + addr, size, false,
                               0,
                               "PROM flash reads are aligned 16 or 64 bits");
    }
    for (unsigned i = 0; i < size / 2; i++) {
        MemTxResult res;
        uint16_t beat = address_space_lduw_le(&s->prom_flash_as, addr + 2 * i,
                                              attrs, &res);

        if (res != MEMTX_OK) {
            return shub_unmodelled(SGI_SHUB_PROM_FLASH_OFFSET + addr, size,
                                   false, 0, "the flash did not answer");
        }
        value |= (uint64_t)beat << (16 * i);
    }
    *data = value;
    return MEMTX_OK;
}

static MemTxResult shub_prom_flash_write(void *opaque, hwaddr addr,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    SGIShubState *s = opaque;
    MemTxResult res;

    if (size != 2 || (addr & 1)) {
        return shub_unmodelled(SGI_SHUB_PROM_FLASH_OFFSET + addr, size, true,
                               value, "PROM flash writes are aligned 16 bits");
    }
    address_space_stw_le(&s->prom_flash_as, addr, value, attrs, &res);
    if (res != MEMTX_OK) {
        return shub_unmodelled(SGI_SHUB_PROM_FLASH_OFFSET + addr, size, true,
                               value, "the flash did not answer");
    }
    return MEMTX_OK;
}

/* The alias answers reads like the flash; what a write does is unknown. */
static MemTxResult shub_prom_flash_alias_write(void *opaque, hwaddr addr,
                                               uint64_t value, unsigned size,
                                               MemTxAttrs attrs)
{
    return shub_unmodelled(SGI_SHUB_PROM_FLASH_ALIAS + addr, size, true, value,
                           "write to the flash alias, behaviour unknown");
}

static const MemoryRegionOps shub_prom_flash_alias_ops = {
    .read_with_attrs = shub_prom_flash_read,
    .write_with_attrs = shub_prom_flash_alias_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static const MemoryRegionOps shub_prom_flash_ops = {
    .read_with_attrs = shub_prom_flash_read,
    .write_with_attrs = shub_prom_flash_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

MemoryRegion *sgi_shub_prom_flash_array(SGIShubState *s)
{
    assert(s->prom_flash);
    return sysbus_mmio_get_region(SYS_BUS_DEVICE(s->prom_flash), 0);
}

bool sgi_shub_add_prom_flash(SGIShubState *s, BlockBackend *blk,
                             const void *image, size_t image_len,
                             Error **errp)
{
    g_autofree char *path = NULL;
    DeviceState *flash;
    MemoryRegion *array;

    if (s->prom_flash) {
        error_setg(errp, "the PROM flash is already added");
        return false;
    }
    if (image_len > SGI_SHUB_PROM_FLASH_SIZE - SGI_SHUB_PROM_FLASH_IMAGE) {
        error_setg(errp, "the firmware image does not fit the PROM flash");
        return false;
    }
    flash = qdev_new(TYPE_PFLASH_CFI02);
    if (blk && !qdev_prop_set_drive_err(flash, "drive", blk, errp)) {
        object_unref(OBJECT(flash));
        return false;
    }
    qdev_prop_set_uint32(flash, "num-blocks", SGI_SHUB_PROM_FLASH_SIZE /
                                              SGI_SHUB_PROM_FLASH_SECTOR);
    qdev_prop_set_uint32(flash, "sector-length", SGI_SHUB_PROM_FLASH_SECTOR);
    qdev_prop_set_uint8(flash, "width", 2);
    /* AMD-compatible unlock cycles, as 16-bit word addresses. */
    qdev_prop_set_uint16(flash, "unlock-addr0", 0x555);
    qdev_prop_set_uint16(flash, "unlock-addr1", 0x2aa);
    /* Inferred AMD ID words: the PROM keeps but never compares them. */
    qdev_prop_set_uint16(flash, "id0", 0x0001);
    qdev_prop_set_uint16(flash, "id1", 0x227e);
    object_property_add_child(OBJECT(s), "prom-flash", OBJECT(flash));
    /* The name becomes the RAM block id: one per SHub, not one per process. */
    path = object_get_canonical_path(OBJECT(flash));
    qdev_prop_set_string(flash, "name", path);
    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(flash), errp)) {
        return false;
    }
    array = sysbus_mmio_get_region(SYS_BUS_DEVICE(flash), 0);
    if (!blk) {
        uint8_t *ram = memory_region_get_ram_ptr(array);

        memset(ram, 0xff, SGI_SHUB_PROM_FLASH_SIZE);
        if (image_len) {
            memcpy(ram + SGI_SHUB_PROM_FLASH_IMAGE, image, image_len);
        }
        memory_region_flush_rom_device(array, 0, SGI_SHUB_PROM_FLASH_SIZE);
    }
    s->prom_flash = flash;
    address_space_init(&s->prom_flash_as, array, "sgi-shub.prom-flash");
    memory_region_init_io(&s->prom_flash_view, OBJECT(s), &shub_prom_flash_ops,
                          s, "sgi-shub.prom-flash-view",
                          SGI_SHUB_PROM_FLASH_SIZE);
    s->prom_flash_view.disable_reentrancy_guard = true;
    memory_region_add_subregion_overlap(&s->local_mmr,
                                        SGI_SHUB_PROM_FLASH_OFFSET,
                                        &s->prom_flash_view, 1);
    memory_region_init_alias(&s->prom_flash_alias, OBJECT(s),
                             "sgi-shub.prom-flash-alias", &s->prom_flash_view,
                             0, SGI_SHUB_PROM_FLASH_SIZE);
    memory_region_add_subregion_overlap(&s->global_mmr,
                                        SGI_SHUB_PROM_FLASH_OFFSET,
                                        &s->prom_flash_alias, 1);
    /* The firmware table pointer a 2.6.5 kernel reads sits at its top. */
    memory_region_init_io(&s->prom_flash_fit_alias, OBJECT(s),
                          &shub_prom_flash_alias_ops, s,
                          "sgi-shub.prom-flash-fit-alias",
                          SGI_SHUB_PROM_FLASH_SIZE);
    s->prom_flash_fit_alias.disable_reentrancy_guard = true;
    memory_region_add_subregion_overlap(&s->local_mmr,
                                        SGI_SHUB_PROM_FLASH_ALIAS,
                                        &s->prom_flash_fit_alias, 1);
    memory_region_init_alias(&s->prom_flash_fit_alias_global, OBJECT(s),
                             "sgi-shub.prom-flash-fit-alias-global",
                             &s->prom_flash_fit_alias, 0,
                             SGI_SHUB_PROM_FLASH_SIZE);
    memory_region_add_subregion_overlap(&s->global_mmr,
                                        SGI_SHUB_PROM_FLASH_ALIAS,
                                        &s->prom_flash_fit_alias_global, 1);
    return true;
}

static void shub_register_types(void)
{
    type_register_static(&shub_type);
}

type_init(shub_register_types)
