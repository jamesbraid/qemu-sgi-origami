/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The IO9's time-of-day chip behind the IOC4's byte bus: 32 KiB of RAM with
 * the clock in the top eight bytes, read as host UTC.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "migration/vmstate.h"
#include "system/rtc.h"
#include "hw/mips/sgi/sgi-board-tod.h"

#define SGI_BOARD_TOD_SIZE 0x8000

typedef struct SGIBoardTod {
    MemoryRegion region;
    uint8_t ram[SGI_BOARD_TOD_SIZE];
} SGIBoardTod;

static const VMStateDescription vmstate_sgi_board_tod = {
    .name = "sgi-board-tod",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER(ram, SGIBoardTod),
        VMSTATE_END_OF_LIST()
    }
};

static unsigned sgi_board_tod_bcd(unsigned value)
{
    return ((value / 10) % 10) << 4 | value % 10;
}

static uint64_t sgi_board_tod_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIBoardTod *s = opaque;
    unsigned reg = addr;
    struct tm tm;

    if (reg < 0x7ff9 || reg == 0x7ffc) {
        return s->ram[reg];
    }
    qemu_get_timedate(&tm, 0);
    switch (reg) {
    case 0x7ff9:
        return sgi_board_tod_bcd(tm.tm_sec);
    case 0x7ffa:
        return sgi_board_tod_bcd(tm.tm_min);
    case 0x7ffb:
        return sgi_board_tod_bcd(tm.tm_hour);
    case 0x7ffd:
        return sgi_board_tod_bcd(tm.tm_mday);
    case 0x7ffe:
        return sgi_board_tod_bcd(tm.tm_mon + 1);
    default:
        /* Years since 1970, the PROM's base; tm_year counts from 1900. */
        return sgi_board_tod_bcd(tm.tm_year - 70);
    }
}

static void sgi_board_tod_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    SGIBoardTod *s = opaque;
    unsigned reg = addr;

    if (reg < 0x7ff9 || reg == 0x7ffc) {
        s->ram[reg] = value;
    } else {
        qemu_log_mask(LOG_UNIMP, "sgi-board-tod: write to the clock "
                      "register 0x%x ignored\n", reg);
    }
}

static const MemoryRegionOps sgi_board_tod_ops = {
    .read = sgi_board_tod_read,
    .write = sgi_board_tod_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 1 },
};

MemoryRegion *sgi_board_tod_new(Object *owner, const char *name,
                                int instance_id)
{
    SGIBoardTod *s = g_new0(SGIBoardTod, 1);

    memory_region_init_io(&s->region, owner, &sgi_board_tod_ops, s, name,
                          SGI_BOARD_TOD_SIZE);
    vmstate_register(NULL, instance_id, &vmstate_sgi_board_tod, s);
    return &s->region;
}
