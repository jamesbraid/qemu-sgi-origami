/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * DS1685/DS1687 real-time clock: the industry-standard PC clock's fourteen
 * registers plus a second, software-selected bank carrying everything the
 * older part did not have.
 */

#ifndef HW_RTC_DS1685_H
#define HW_RTC_DS1685_H

#include "hw/core/sysbus.h"
#include "system/runstate.h"
#include "qemu/notify.h"
#include "qom/object.h"
#include "hw/mips/sgi/regs/ds1685.h"

/*
 * The die is a DS1685; the DS1687 is that die sealed with its crystal and
 * cell, and the only programming difference is one inert bit. QEMU names
 * clocks by the die, as its neighbours in this directory do.
 */
#define TYPE_DS1685 "ds1685"
OBJECT_DECLARE_SIMPLE_TYPE(DS1685State, DS1685)

/*
 * Each port is one byte wide but answers on every lane of a word. The chip
 * select is what picks the port; the low address bits are not part of the
 * decode, and the path a guest arrives over moves them.
 */
#define DS1685_PORT_SIZE        4

/*
 * 00h-3Fh is the same storage in both banks; only 40h-7Fh changes meaning
 * with the bank bit. A model that switches the whole file answers every
 * driver wrongly at the four control registers.
 */
#define DS1685_COMMON_SIZE      DS1685_COMMON_BYTES
#define DS1685_UPPER_SIZE       DS1685_BANK_WINDOW_BYTES
#define DS1685_EXTRAM_SIZE      DS1685_EXT_RAM_BYTES
#define DS1685_PAYLOAD_SIZE     0x140
#define DS1685_IMAGE_SIZE       0x200
#define DS1685_CLOCK_REF_BYTES  24
#define DS1685_CLOCK_REF_MAGIC  "DS168RF1"

/*
 * The established names stay as aliases of the generated ones. The chip's
 * DAY is the weekday and its DATE the day of month, so they cross here.
 */

/* Common to both banks. */
#define DS1685_SECONDS          A_DS1685_SECONDS
#define DS1685_SECONDS_ALARM    A_DS1685_SECONDS_ALARM
#define DS1685_MINUTES          A_DS1685_MINUTES
#define DS1685_MINUTES_ALARM    A_DS1685_MINUTES_ALARM
#define DS1685_HOURS            A_DS1685_HOURS
#define DS1685_HOURS_ALARM      A_DS1685_HOURS_ALARM
#define DS1685_WEEKDAY          A_DS1685_DAY
#define DS1685_DAY              A_DS1685_DATE
#define DS1685_MONTH            A_DS1685_MONTH
#define DS1685_YEAR             A_DS1685_YEAR
#define DS1685_REG_A            A_DS1685_CONTROL_A
#define DS1685_REG_B            A_DS1685_CONTROL_B
#define DS1685_REG_C            A_DS1685_CONTROL_C
#define DS1685_REG_D            A_DS1685_CONTROL_D
#define DS1685_RAM_LOW_FIRST    A_DS1685_USER_RAM_COMMON

/* The bank-1 half. Bank 0 has sixty-four more bytes of user RAM here. */
#define DS1685_UPPER_FIRST      A_DS1685_USER_RAM_BANK0
#define DS1685_MODEL            A_DS1685_MODEL_NUMBER
#define DS1685_SERIAL_FIRST     A_DS1685_SERIAL_NUMBER
#define DS1685_SERIAL_LAST      0x46    /* no generated name */
#define DS1685_SERIAL_CRC       A_DS1685_CRC_BYTE
#define DS1685_CENTURY          A_DS1685_CENTURY
#define DS1685_DATE_ALARM       A_DS1685_DATE_ALARM
#define DS1685_EXT_CTRL_4A      A_DS1685_EXT_CTRL_4A
#define DS1685_EXT_CTRL_4B      A_DS1685_EXT_CTRL_4B
#define DS1685_SMI_STACK_FIRST  A_DS1685_SMI_STACK
#define DS1685_SMI_STACK_LAST   0x4f    /* no generated name */
#define DS1685_EXTRAM_ADDR      A_DS1685_EXTENDED_RAM_ADDRESS
#define DS1685_EXTRAM_DATA      A_DS1685_EXTENDED_RAM_DATA_PORT

/* Register A: update status, the oscillator pair, the bank bit, the rate. */
#define DS1685_A_UIP            R_DS1685_CONTROL_A_UIP_MASK     /* read-only */
#define DS1685_A_DV2            R_DS1685_CONTROL_A_DV2_MASK
#define DS1685_A_DV1            R_DS1685_CONTROL_A_DV1_MASK
#define DS1685_A_DV0            R_DS1685_CONTROL_A_DV0_MASK     /* bank */
#define DS1685_A_RS             R_DS1685_CONTROL_A_RS_MASK

/* Register B: the freeze, three enables, and the format bits. */
#define DS1685_B_SET            R_DS1685_CONTROL_B_SET_MASK
#define DS1685_B_PIE            R_DS1685_CONTROL_B_PIE_MASK
#define DS1685_B_AIE            R_DS1685_CONTROL_B_AIE_MASK
#define DS1685_B_UIE            R_DS1685_CONTROL_B_UIE_MASK
#define DS1685_B_SQWE           R_DS1685_CONTROL_B_SQWE_MASK
#define DS1685_B_DM             R_DS1685_CONTROL_B_DM_MASK  /* 1 binary */
#define DS1685_B_24_12          R_DS1685_CONTROL_B_MODE_24_12_MASK
#define DS1685_B_DSE            R_DS1685_CONTROL_B_DSE_MASK

/* Register C: read-only, and reading it clears the three flags. */
#define DS1685_C_IRQF           R_DS1685_CONTROL_C_IRQF_MASK    /* derived */
#define DS1685_C_PF             R_DS1685_CONTROL_C_PF_MASK
#define DS1685_C_AF             R_DS1685_CONTROL_C_AF_MASK
#define DS1685_C_UF             R_DS1685_CONTROL_C_UF_MASK
#define DS1685_C_FLAGS          (DS1685_C_PF | DS1685_C_AF | DS1685_C_UF)

/* Register D: read-only. */
#define DS1685_D_VRT            R_DS1685_CONTROL_D_VRT_MASK

/* Extended control 4A: the flags here clear only by writing a zero. */
#define DS1685_4A_VRT2          R_DS1685_EXT_CTRL_4A_VRT2_MASK  /* read-only */
#define DS1685_4A_INCR          R_DS1685_EXT_CTRL_4A_INCR_MASK  /* read-only */
#define DS1685_4A_RESERVED      R_DS1685_EXT_CTRL_4A_RESERVED_MASK
#define DS1685_4A_PAB           R_DS1685_EXT_CTRL_4A_PAB_MASK
#define DS1685_4A_RF            R_DS1685_EXT_CTRL_4A_RF_MASK
#define DS1685_4A_WF            R_DS1685_EXT_CTRL_4A_WF_MASK
#define DS1685_4A_KF            R_DS1685_EXT_CTRL_4A_KF_MASK
#define DS1685_4A_FLAGS         (DS1685_4A_RF | DS1685_4A_WF | DS1685_4A_KF)

/* Extended control 4B: the three extended enables and the pin controls. */
#define DS1685_4B_ABE           R_DS1685_EXT_CTRL_4B_ABE_MASK
#define DS1685_4B_E32K          R_DS1685_EXT_CTRL_4B_E32K_MASK
#define DS1685_4B_CS            R_DS1685_EXT_CTRL_4B_CS_MASK
#define DS1685_4B_RCE           R_DS1685_EXT_CTRL_4B_RCE_MASK
#define DS1685_4B_PRS           R_DS1685_EXT_CTRL_4B_PRS_MASK
#define DS1685_4B_RIE           R_DS1685_EXT_CTRL_4B_RIE_MASK
#define DS1685_4B_WIE           R_DS1685_EXT_CTRL_4B_WIE_MASK
#define DS1685_4B_KSE           R_DS1685_EXT_CTRL_4B_KSE_MASK

/*
 * Read at bank-1 40h. Linux prints "Unknown" for anything else. The
 * generated register of this name is the address, so this stays a value.
 */
#define DS1685_MODEL_NUMBER     0x71

/* Any alarm byte at or above this matches every value of its field. */
#define DS1685_ALARM_DONT_CARE  DS1685_ALARM_DONT_CARE_MIN

struct DS1685State {
    SysBusDevice parent_obj;

    /*
     * Two byte-wide ports, not one window: a parallel host cannot drive the
     * part's multiplexed bus, so it writes a register number to the first
     * and reads or writes the register through the second.
     */
    MemoryRegion index_port;
    MemoryRegion data_port;
    MemoryRegion direct_port;

    /* Open-drain and active-low on the part; asserted here means driven. */
    qemu_irq irq;

    /* The latched register number. Seven bits are meaningful. */
    uint8_t index;

    uint8_t common[DS1685_COMMON_SIZE];   /* 00h-3Fh, both banks */
    uint8_t nvram[DS1685_UPPER_SIZE];     /* 40h-7Fh with the bank bit clear */
    uint8_t ext[DS1685_UPPER_SIZE];       /* 40h-7Fh with the bank bit set */
    uint8_t extram[DS1685_EXTRAM_SIZE];   /* reached through 50h and 53h */

    /* Guest-set time as an offset from the host clock, in seconds. */
    int64_t time_offset;
    int64_t held_seconds;
    bool counter_held;
    /* SET rose and no time, date or century byte was written since. */
    bool set_untouched;

    BlockBackend *blk;
    BlockBackend *clock_blk;

    /* Silicon serial in bank 1, 41h-46h with a CRC at 47h; zero is unset. */
    uint64_t serial;
    bool bcd_calendar;
    VMChangeStateEntry *vmstate_change;
    QEMUBH *save_bh;
    bool incoming;
    bool load_pending;
    bool load_active;
    bool load_accepted;
    bool incoming_success;
    bool storage_deferred;
    bool storage_failed;

    /*
     * The once-a-second transfer into the visible bytes, and the deadline it
     * is next due at, which is also what the update-in-progress bit is
     * computed from rather than stored.
     */
    QEMUTimer *update_timer;
    int64_t next_update_ns;

    QEMUTimer *periodic_timer;
    int64_t periodic_period_ns;
    int64_t next_periodic_ns;
};

#endif /* HW_RTC_DS1685_H */
