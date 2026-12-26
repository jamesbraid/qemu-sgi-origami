/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_MISC_SGI_VICE_BSP_H
#define HW_MISC_SGI_VICE_BSP_H

#include "migration/vmstate.h"

/* Host registers, in the order of the device's register table. */
enum {
    VICE_BSP_RPAGE,
    VICE_BSP_CTL_STAT,
    VICE_BSP_WATCH,
    VICE_BSP_IN_COUNT,
    VICE_BSP_OUT_COUNT,
    VICE_BSP_PC,
    VICE_BSP_EPC,
    VICE_BSP_HALT,
    VICE_BSP_CAUSE,
    VICE_BSP_FIFO_CTL,
    VICE_BSP_AVALID,
    VICE_BSP_FVALID,
    VICE_BSP_REGS,
};

/* The input FIFO has 16 words; the output FIFO is taken to match it. */
#define VICE_BSP_FIFO 64
#define VICE_BSP_WBUF 8    /* drains only when full */
#define VICE_BSP_STAGE 8   /* packed bytes not yet counted */
#define VICE_BSP_TABLE 1280

typedef struct SGIViceFifo {
    uint8_t data[VICE_BSP_FIFO];
    uint8_t head;
    uint8_t count;
} SGIViceFifo;

typedef struct SGIViceBspOps {
    uint32_t (*table)(void *opaque, unsigned index);
    bool (*fetch)(void *opaque, uint32_t address, uint32_t *value);
    bool (*access)(void *opaque, uint32_t address, uint32_t *value,
                   unsigned size, bool write);
    void (*interrupt)(void *opaque);
} SGIViceBspOps;

typedef struct SGIViceBsp {
    const SGIViceBspOps *ops;
    void *opaque;
    uint16_t reg[VICE_BSP_REGS];
    uint16_t r[8];
    uint16_t alt[16];
    SGIViceFifo in;
    SGIViceFifo out;
    uint64_t window;       /* next bit of the input stream at bit 63 */
    uint8_t valid;         /* bits of it that came from the FIFO */
    uint32_t pending;      /* output bits short of a byte */
    uint8_t pending_bits;
    uint16_t target;
    bool branching;
    bool blocked;          /* reached something the model cannot run */
    bool waiting;          /* for FIFO data or space */
    bool swallow;          /* drop the zero stuffed after 0xff */
    bool suspended;        /* a parse left for the escape handler */
    bool unfilled;         /* 32 stale bits precede the next fill */
    uint16_t resume_pc;
    uint8_t wbuf[VICE_BSP_WBUF];
    uint8_t wcount;
    uint8_t stage[VICE_BSP_STAGE + 2];
    uint8_t scount;
    uint8_t last_byte;
    uint32_t in_bytes;
    uint32_t in_count;
    uint32_t out_count;
} SGIViceBsp;

void sgi_vice_bsp_init(SGIViceBsp *b, const SGIViceBspOps *ops, void *opaque);
bool sgi_vice_bsp_running(const SGIViceBsp *b);
/* Execute one instruction, or none while it waits for a FIFO. */
void sgi_vice_bsp_step(SGIViceBsp *b);
/* The host changed a register from @old to the value now in reg[@index]. */
void sgi_vice_bsp_written(SGIViceBsp *b, unsigned index, uint16_t old);
void sgi_vice_fifo_push(SGIViceFifo *f, uint8_t byte);
uint8_t sgi_vice_fifo_pop(SGIViceFifo *f);
bool sgi_vice_bsp_drain(SGIViceBsp *b);
void sgi_vice_bsp_sync(SGIViceBsp *b);
extern const VMStateDescription vmstate_sgi_vice_bsp;

#endif
