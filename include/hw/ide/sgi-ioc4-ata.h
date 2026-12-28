/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The IDE core's register interface for the SGI IOC4's ATA channel.
 *
 * The IDE core's register functions are private to hw/ide, so the IOC4
 * reaches them through these.
 */

#ifndef HW_IDE_SGI_IOC4_ATA_H
#define HW_IDE_SGI_IOC4_ATA_H

#include "hw/core/irq.h"
#include "hw/ide/ide-bus.h"
#include "hw/ide/ide-dma.h"
#include "hw/pci/pci_device.h"
#include "migration/vmstate.h"

/* Initialise BUS as a child of OWNER with two units, interrupting IRQ. */
void sgi_ioc4_ata_init(IDEBus *bus, DeviceState *owner, qemu_irq irq);
void sgi_ioc4_ata_reset(IDEBus *bus);

/*
 * Task-file register REG: 0 is the 16-bit data register, 1 to 7 the command
 * block registers (7 is status and command), 8 the control block (alternate
 * status and device control).
 */
uint32_t sgi_ioc4_ata_read(IDEBus *bus, unsigned reg);
void sgi_ioc4_ata_write(IDEBus *bus, unsigned reg, uint32_t val);

/* The ATA DMA engine at BAR 0x140: nine 32-bit registers, indexed by word. */
#define SGI_IOC4_ATA_DMA_REGS 9

typedef struct SGIIOC4ATADMA {
    IDEDMA dma;
    IDEBus *bus;
    PCIDevice *pci;
    /* Called when the memory-error bit changes. */
    void (*changed)(void *opaque);
    void *opaque;
    /* Not migrated: only machines whose CPU cannot migrate carry the engine. */
    BlockCompletionFunc *dma_cb;
    uint32_t timing;
    uint64_t ptr;
    uint32_t end_addr;
    bool dir;
    bool active;
    bool error;
    bool mem_error;
    uint32_t bytes;
    /* The descriptor being consumed and the table position. */
    uint64_t cur_table;
    uint64_t cur_addr;
    uint32_t cur_len;
    bool cur_last;
    uint32_t tables;
} SGIIOC4ATADMA;

void sgi_ioc4_ata_dma_init(SGIIOC4ATADMA *d, IDEBus *bus, PCIDevice *pci,
                           void (*changed)(void *), void *opaque);
void sgi_ioc4_ata_dma_reset(SGIIOC4ATADMA *d);
uint32_t sgi_ioc4_ata_dma_read(SGIIOC4ATADMA *d, unsigned reg);
void sgi_ioc4_ata_dma_write(SGIIOC4ATADMA *d, unsigned reg, uint32_t val);
extern const VMStateDescription vmstate_sgi_ioc4_ata_dma;

/* The bus and its two drives, for VMSTATE_STRUCT of an IDEBus field. */
extern const VMStateDescription vmstate_sgi_ioc4_ata;

#endif
