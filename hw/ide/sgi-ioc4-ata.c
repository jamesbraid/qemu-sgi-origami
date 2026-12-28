/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The IDE core's register interface for the SGI IOC4's ATA channel.
 */

#include "qemu/osdep.h"
#include "hw/ide/sgi-ioc4-ata.h"
#include "ide-internal.h"
#include "qemu/log.h"
#include "system/dma.h"

void sgi_ioc4_ata_init(IDEBus *bus, DeviceState *owner, qemu_irq irq)
{
    ide_bus_init(bus, sizeof(*bus), owner, 0, 2);
    ide_bus_init_output_irq(bus, irq);
}

void sgi_ioc4_ata_reset(IDEBus *bus)
{
    ide_bus_reset(bus, IDE_RESET_HARDWARE);
}

uint32_t sgi_ioc4_ata_read(IDEBus *bus, unsigned reg)
{
    switch (reg) {
    case 0:
        return ide_data_readw(bus, 0);
    case 8:
        return ide_status_read(bus, 0);
    default:
        return ide_ioport_read(bus, reg);
    }
}

void sgi_ioc4_ata_write(IDEBus *bus, unsigned reg, uint32_t val)
{
    switch (reg) {
    case 0:
        ide_data_writew(bus, 0, val);
        break;
    case 8:
        ide_ctrl_write(bus, 0, val);
        break;
    default:
        ide_ioport_write(bus, reg, val);
    }
}

/*
 * Version 3: VMSTATE_IDE_DRIVES skips older descriptions. The bus entry is the
 * IDEBus itself, so its offset is zero.
 */
const VMStateDescription vmstate_sgi_ioc4_ata = {
    .name = "sgi-ioc4/ata-bus",
    .version_id = 3,
    .minimum_version_id = 3,
    .fields = (const VMStateField[]) {
        {
            .name = "bus",
            .version_id = 1,
            .size = sizeof(IDEBus),
            .vmsd = &vmstate_ide_bus,
            .flags = VMS_STRUCT,
            .offset = 0,
        },
        VMSTATE_IDE_DRIVES(ifs, IDEBus),
        VMSTATE_END_OF_LIST()
    }
};

/* The DMA engine, by word as the public Linux sgiioc4 driver lays it out. */
#define DMA_TIMING 0
#define DMA_PTR_LO 1
#define DMA_PTR_HI 2
#define DMA_ADDR_LO 3
#define DMA_ADDR_HI 4
#define DMA_BC_DEV 5
#define DMA_BC_MEM 6
#define DMA_CTRL 7
#define DMA_END_ADDR 8

#define CTRL_START 0x01
#define CTRL_STOP 0x02
#define CTRL_DIR 0x04
#define CTRL_ACTIVE 0x08
#define CTRL_ERROR 0x10

#define DESC_BYTES 16
#define DESC_EOL 0x80000000u
/* A model cap: the public driver's table is 256 entries on 16 KiB pages. */
#define DESC_MAX 256
#define END_BLOCK_BYTES 128

static IDEState *dma_active_if(SGIIOC4ATADMA *d)
{
    assert(d->bus->retry_unit != (uint8_t)-1);
    return d->bus->ifs + d->bus->retry_unit;
}

static void dma_set_mem_error(SGIIOC4ATADMA *d, const char *what)
{
    qemu_log_mask(LOG_GUEST_ERROR, "sgi-ioc4: ATA DMA %s fault\n", what);
    d->error = true;
    d->mem_error = true;
    d->changed(d->opaque);
}

/* Fetch the next descriptor; false at the end of the table or on a fault. */
static bool dma_fetch(SGIIOC4ATADMA *d)
{
    AddressSpace *as = pci_get_address_space(d->pci);
    uint32_t w[4];

    if (d->cur_last) {
        return false;
    }
    if (d->tables >= DESC_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-ioc4: ATA DMA table has no end "
                      "flag in %d entries\n", DESC_MAX);
        return false;
    }
    if (dma_memory_read(as, d->cur_table, w, sizeof(w),
                        MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
        dma_set_mem_error(d, "descriptor fetch");
        return false;
    }
    d->cur_table += DESC_BYTES;
    d->tables++;
    d->cur_addr = (uint64_t)be32_to_cpu(w[0]) << 32 | be32_to_cpu(w[1]);
    d->cur_len = be32_to_cpu(w[3]) & 0xffff;
    if (!d->cur_len) {
        d->cur_len = 0x10000;
    }
    d->cur_last = be32_to_cpu(w[3]) & DESC_EOL;
    return true;
}

static void dma_rewind(SGIIOC4ATADMA *d)
{
    d->cur_table = d->ptr;
    d->cur_addr = 0;
    d->cur_len = 0;
    d->cur_last = false;
    d->tables = 0;
}

static void dma_start_dma(const IDEDMA *dma, IDEState *s,
                          BlockCompletionFunc *dma_cb)
{
    SGIIOC4ATADMA *d = container_of(dma, SGIIOC4ATADMA, dma);

    d->dma_cb = dma_cb;
    dma_rewind(d);
    if (d->active) {
        d->dma_cb(dma_active_if(d), 0);
    }
}

static int32_t dma_prepare_buf(const IDEDMA *dma, int32_t limit)
{
    SGIIOC4ATADMA *d = container_of(dma, SGIIOC4ATADMA, dma);
    IDEState *s = dma_active_if(d);

    qemu_sglist_init(&s->sg, DEVICE(d->pci), 8, pci_get_address_space(d->pci));
    s->io_buffer_size = 0;
    for (;;) {
        uint64_t sg_len;

        if (!d->cur_len && !dma_fetch(d)) {
            break;
        }
        sg_len = MIN(limit - s->sg.size, d->cur_len);
        if (sg_len) {
            qemu_sglist_add(&s->sg, d->cur_addr, sg_len);
            d->bytes += sg_len;
        }
        d->cur_addr += d->cur_len;
        s->io_buffer_size += d->cur_len;
        d->cur_len = 0;
    }
    return s->sg.size;
}

static int dma_rw_buf(const IDEDMA *dma, bool is_write)
{
    SGIIOC4ATADMA *d = container_of(dma, SGIIOC4ATADMA, dma);
    IDEState *s = dma_active_if(d);
    AddressSpace *as = pci_get_address_space(d->pci);

    for (;;) {
        int l = s->io_buffer_size - s->io_buffer_index;

        if (l <= 0) {
            break;
        }
        if (!d->cur_len && !dma_fetch(d)) {
            return 0;
        }
        l = MIN(l, d->cur_len);
        if (dma_memory_rw(as, d->cur_addr, s->io_buffer + s->io_buffer_index,
                          l, is_write ? DMA_DIRECTION_FROM_DEVICE :
                                        DMA_DIRECTION_TO_DEVICE,
                          MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
            dma_set_mem_error(d, "data");
            return 0;
        }
        d->cur_addr += l;
        d->cur_len -= l;
        d->bytes += l;
        s->io_buffer_index += l;
    }
    return 1;
}

/* The driver polls the end block for a non-zero word; the content is ours. */
static void dma_finish(SGIIOC4ATADMA *d)
{
    uint8_t block[END_BLOCK_BYTES] = {};
    uint32_t marker = cpu_to_be32(0x80000000u | (d->bytes & 0xffffff));

    memcpy(block, &marker, sizeof(marker));
    if (d->end_addr &&
        dma_memory_write(pci_get_address_space(d->pci), d->end_addr, block,
                         sizeof(block), MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
        dma_set_mem_error(d, "end block");
    }
    d->active = false;
}

static void dma_set_inactive(const IDEDMA *dma, bool more)
{
    SGIIOC4ATADMA *d = container_of(dma, SGIIOC4ATADMA, dma);

    d->dma_cb = NULL;
    if (!more && d->active) {
        dma_finish(d);
    }
}

static void dma_restart_dma(const IDEDMA *dma)
{
    dma_rewind(container_of(dma, SGIIOC4ATADMA, dma));
}

static void dma_ops_reset(const IDEDMA *dma)
{
    sgi_ioc4_ata_dma_reset(container_of(dma, SGIIOC4ATADMA, dma));
}

static const IDEDMAOps ioc4_dma_ops = {
    .start_dma = dma_start_dma,
    .prepare_buf = dma_prepare_buf,
    .rw_buf = dma_rw_buf,
    .restart_dma = dma_restart_dma,
    .set_inactive = dma_set_inactive,
    .reset = dma_ops_reset,
};

void sgi_ioc4_ata_dma_init(SGIIOC4ATADMA *d, IDEBus *bus, PCIDevice *pci,
                           void (*changed)(void *), void *opaque)
{
    d->dma.ops = &ioc4_dma_ops;
    d->bus = bus;
    d->pci = pci;
    d->changed = changed;
    d->opaque = opaque;
    bus->dma = &d->dma;
}

void sgi_ioc4_ata_dma_reset(SGIIOC4ATADMA *d)
{
    d->dma_cb = NULL;
    d->timing = 0;
    d->ptr = 0;
    d->end_addr = 0;
    d->dir = false;
    d->active = false;
    d->error = false;
    d->mem_error = false;
    d->bytes = 0;
    dma_rewind(d);
}

uint32_t sgi_ioc4_ata_dma_read(SGIIOC4ATADMA *d, unsigned reg)
{
    switch (reg) {
    case DMA_TIMING:
        return d->timing;
    case DMA_PTR_LO:
        return d->ptr;
    case DMA_PTR_HI:
        return d->ptr >> 32;
    case DMA_ADDR_LO:
        return d->cur_addr;
    case DMA_ADDR_HI:
        return d->cur_addr >> 32;
    case DMA_BC_DEV:
    case DMA_BC_MEM:
        return d->bytes;
    case DMA_CTRL:
        return (d->dir ? CTRL_DIR : 0) | (d->active ? CTRL_ACTIVE : 0) |
               (d->error ? CTRL_ERROR : 0);
    case DMA_END_ADDR:
        return d->end_addr;
    default:
        g_assert_not_reached();
    }
}

void sgi_ioc4_ata_dma_write(SGIIOC4ATADMA *d, unsigned reg, uint32_t val)
{
    switch (reg) {
    case DMA_TIMING:
        qemu_log_mask(LOG_UNIMP, "sgi-ioc4: ATA DMA timing is only stored\n");
        d->timing = val;
        break;
    case DMA_PTR_LO:
        d->ptr = (d->ptr & ~0xffffffffULL) | val;
        break;
    case DMA_PTR_HI:
        d->ptr = (d->ptr & 0xffffffffULL) | (uint64_t)val << 32;
        break;
    case DMA_END_ADDR:
        d->end_addr = val;
        break;
    case DMA_CTRL:
        if (val & ~(CTRL_START | CTRL_STOP | CTRL_DIR)) {
            qemu_log_mask(LOG_UNIMP, "sgi-ioc4: ATA DMA control bits 0x%x "
                          "are not modelled\n",
                          val & ~(CTRL_START | CTRL_STOP | CTRL_DIR));
        }
        d->dir = val & CTRL_DIR;
        if (val & CTRL_STOP) {
            ide_cancel_dma_sync(ide_bus_active_if(d->bus));
            if (d->active) {
                dma_finish(d);
            }
            d->error = false;
        } else if ((val & CTRL_START) && !d->active) {
            d->active = true;
            d->bytes = 0;
            dma_rewind(d);
            if (d->dma_cb) {
                d->dma_cb(dma_active_if(d), 0);
            }
        }
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-ioc4: write to read-only ATA DMA "
                      "word %u\n", reg);
        break;
    }
}

const VMStateDescription vmstate_sgi_ioc4_ata_dma = {
    .name = "sgi-ioc4/ata-dma",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(timing, SGIIOC4ATADMA),
        VMSTATE_UINT64(ptr, SGIIOC4ATADMA),
        VMSTATE_UINT32(end_addr, SGIIOC4ATADMA),
        VMSTATE_BOOL(dir, SGIIOC4ATADMA),
        VMSTATE_BOOL(active, SGIIOC4ATADMA),
        VMSTATE_BOOL(error, SGIIOC4ATADMA),
        VMSTATE_BOOL(mem_error, SGIIOC4ATADMA),
        VMSTATE_UINT32(bytes, SGIIOC4ATADMA),
        VMSTATE_UINT64(cur_table, SGIIOC4ATADMA),
        VMSTATE_UINT64(cur_addr, SGIIOC4ATADMA),
        VMSTATE_UINT32(cur_len, SGIIOC4ATADMA),
        VMSTATE_BOOL(cur_last, SGIIOC4ATADMA),
        VMSTATE_UINT32(tables, SGIIOC4ATADMA),
        VMSTATE_END_OF_LIST()
    }
};
