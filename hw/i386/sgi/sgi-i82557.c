/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * One register fix for the stock i82557b: the software interrupt bit of the
 * System Control Block reads back as 0. See the Ethernet part of the board
 * page, visual-workstation.rst in docs/system/i386/sgi.
 */

#include "qemu/osdep.h"
#include "sgi-i82557.h"

#define SCB_SI_BYTE 3
#define SCB_SI_BIT 1

/* BAR 0 is memory and BAR 1 is I/O; both decode the register file. */
static const MemoryRegionOps *stock_ops;
static MemoryRegionOps sgi_ops;

/*
 * The stock model keeps the bit, and Windows' interrupt routine drops an
 * interrupt whose mask byte reads nonzero.
 */
static uint64_t sgi_i82557_read(void *opaque, hwaddr addr, unsigned size)
{
    uint64_t val = stock_ops->read(opaque, addr, size);

    if (addr <= SCB_SI_BYTE && addr + size > SCB_SI_BYTE) {
        val &= ~(1ULL << (8 * (SCB_SI_BYTE - addr) + SCB_SI_BIT));
    }
    return val;
}

void sgi_i82557_fix_scb(PCIDevice *nic)
{
    for (int bar = 0; bar < 2; bar++) {
        MemoryRegion *mr = nic->io_regions[bar].memory;

        if (!stock_ops) {
            stock_ops = mr->ops;
            sgi_ops = *stock_ops;
            sgi_ops.read = sgi_i82557_read;
        }
        mr->ops = &sgi_ops;
    }
}
