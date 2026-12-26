/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_MACE_PARALLEL_H
#define HW_MIPS_SGI_MACE_PARALLEL_H

#include "chardev/char-fe.h"
#include "migration/vmstate.h"
#include "qemu/timer.h"
#include "system/memory.h"
#include "system/runstate.h"

/* The Super I/O's slices at 0x380000, one 8-bit register in each 256 bytes. */
#define MACE_PARALLEL_PORT_SIZE 0x8300
/* The two DMA contexts, control and diagnostic, at 0x314000. */
#define MACE_PARALLEL_DMA_SIZE  0x20
#define MACE_PARALLEL_FIFO      16

/* Interrupt status bits the generated header does not name. */
#define MACE_PARALLEL_STATUS_IRQ    (1u << 16)
#define MACE_PARALLEL_STATUS_DONE_A (1u << 17)
#define MACE_PARALLEL_STATUS_DONE_B (1u << 18)
#define MACE_PARALLEL_STATUS_ERROR  (1u << 19)
#define MACE_PARALLEL_STATUS_BITS   (0xfu << 16)

typedef struct MACEParallel {
    CharFrontend chr;
    AddressSpace *dma;
    const uint32_t *ring_base;  /* bit 0 holds the Super I/O in reset */
    const uint8_t *low_alias;   /* the serial rings' legacy-address policy */
    void (*update_status)(void *opaque, uint32_t status);
    void *opaque;

    uint8_t data;
    uint8_t control;
    uint8_t ecr;
    bool epp_timeout;
    bool request;               /* the Super I/O's interrupt, latched */
    uint8_t fifo[MACE_PARALLEL_FIFO];
    uint8_t head;
    uint8_t num;
    uint8_t out[MACE_PARALLEL_FIFO];  /* programmed output not yet taken */
    uint8_t out_num;
    bool ack_due;               /* a strobe's acknowledge waits for it */

    uint64_t context[2];
    uint8_t dma_control;
    uint8_t valid;              /* bit 0 context A, bit 1 context B */
    uint8_t done;               /* bits 2, 3: a status read saw it */
    uint8_t current;
    bool active;
    bool error;
    uint16_t offset;            /* bytes moved in the current context */

    int64_t due;                /* the context's virtual end time, or 0 */
    QEMUTimer *timer;
    guint watch;
    VMChangeStateEntry *vm_handler;
    bool lost_logged;
} MACEParallel;

extern const MemoryRegionOps mace_parallel_port_ops;
extern const MemoryRegionOps mace_parallel_dma_ops;
extern const VMStateDescription vmstate_mace_parallel;

void mace_parallel_realize(MACEParallel *p);
void mace_parallel_unrealize(MACEParallel *p);
void mace_parallel_reset(MACEParallel *p);
/* The external reset line reaches the Super I/O but not the DMA channel. */
void mace_parallel_isa_reset(MACEParallel *p);
/* The guest read the interrupt status. */
void mace_parallel_status_read(MACEParallel *p);
/* The guest stored this interrupt mask. */
void mace_parallel_mask_write(MACEParallel *p, uint32_t mask);
/* A write to the interrupt status register clears the request with a 0. */
void mace_parallel_ack(MACEParallel *p, uint32_t value);

#endif
