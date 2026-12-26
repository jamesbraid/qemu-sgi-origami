/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * VICE bitstream processor.  Source: VICE Design Specification 099-0123-003
 * appendix C, with lookup, parse and table behaviour from crime b0f27665,
 * devices/vice/microcode.md.
 */
#include "qemu/osdep.h"
#include "hw/misc/sgi-vice-bsp.h"
#include "qemu/bitops.h"
#include "qemu/log.h"

#define CODE_BASE     0x4000
#define CODE_SIZE     0x0800

#define CTL_PIPE_EMPTY  0x0001
#define CTL_ALTERNATE   0x0002
#define CTL_BUFFER      0x0004
#define CTL_IN_RESET    0x0010
#define CTL_OUT_RESET   0x0020
#define CTL_WBUF_EMPTY  0x0100
#define CTL_EXT2        0x0200
#define FLAG_V          0x1000
#define FLAG_C          0x2000
#define FLAG_Z          0x4000
#define FLAG_N          0x8000
#define FLAGS           (FLAG_N | FLAG_Z | FLAG_C | FLAG_V)

#define HALT_RESET      0x0001
#define HALT_HALT       0x0002
#define HALT_ACK        0x0004

#define CAUSE_LOAD      BIT(0)
#define CAUSE_STORE     BIT(1)
#define CAUSE_BREAK     BIT(2)
#define CAUSE_RESERVED  BIT(4)
#define CAUSE_PC        BIT(5)
#define CAUSE_STREAM    BIT(6)

#define VECTOR_ERROR    0x000c
#define VECTOR_ESCAPE   0x0010

/* Table entry bits. */
#define LEAF            0x8000
#define LEAF_EXCEPTION  0x4000
#define LEAF_STOP       0x2000
#define ENTRY_VALID     BIT(21)

enum {
    ALT_RPAGE,
    ALT_ALPHA_H,
    ALT_BETA_L = 4,
    ALT_CMP_H = 5,
    ALT_CMP_L = 6,
    ALT_MASK_H = 7,
    ALT_MASK_L = 8,
    ALT_ROOT = 9,
    ALT_RESULT = 10,
    ALT_BLOCK_PTR = 13,
    ALT_ACC_RUN = 14,
    ALT_STATUS = 15,
};

/* A bitstream instruction finishes, waits for a FIFO or has more to do. */
enum { OP_DONE, OP_WAIT, OP_AGAIN };

/* Raster index of each scan position, zigzag and alternate (ISO 13818-2). */
/* Column-major: horizontal frequency u, vertical v is index 8u + v. */
static const uint8_t scan_order[2][64] = { {
     0,  8,  1,  2,  9, 16, 24, 17, 10,  3,  4, 11, 18, 25, 32, 40,
    33, 26, 19, 12,  5,  6, 13, 20, 27, 34, 41, 48, 56, 49, 42, 35,
    28, 21, 14,  7, 15, 22, 29, 36, 43, 50, 57, 58, 51, 44, 37, 30,
    23, 31, 38, 45, 52, 59, 60, 53, 46, 39, 47, 54, 61, 62, 55, 63,
}, {
     0,  1,  2,  3,  8,  9, 16, 17, 10, 11,  4,  5,  6,  7, 15, 14,
    13, 12, 19, 18, 24, 25, 32, 33, 26, 27, 20, 21, 22, 23, 28, 29,
    30, 31, 34, 35, 40, 41, 48, 49, 42, 43, 36, 37, 38, 39, 44, 45,
    46, 47, 50, 51, 56, 57, 58, 59, 52, 53, 54, 55, 60, 61, 62, 63,
} };

void sgi_vice_fifo_push(SGIViceFifo *f, uint8_t byte)
{
    f->data[(f->head + f->count++) % VICE_BSP_FIFO] = byte;
}

uint8_t sgi_vice_fifo_pop(SGIViceFifo *f)
{
    uint8_t byte = f->data[f->head];

    f->head = (f->head + 1) % VICE_BSP_FIFO;
    f->count--;
    return byte;
}

void sgi_vice_bsp_init(SGIViceBsp *b, const SGIViceBspOps *ops, void *opaque)
{
    b->ops = ops;
    b->opaque = opaque;
}

bool sgi_vice_bsp_running(const SGIViceBsp *b)
{
    return !(b->reg[VICE_BSP_HALT] & (HALT_RESET | HALT_HALT)) &&
           !b->blocked && !b->waiting;
}

/* Bring the status registers up to the pipeline's state. */
void sgi_vice_bsp_sync(SGIViceBsp *b)
{
    b->reg[VICE_BSP_FIFO_CTL] = (b->reg[VICE_BSP_FIFO_CTL] & ~3) |
                                (!b->in.count) |
                                (b->in.count == VICE_BSP_FIFO) << 1;
    b->reg[VICE_BSP_AVALID] = MIN(b->valid, 63);
    b->reg[VICE_BSP_FVALID] = b->pending_bits;
    b->reg[VICE_BSP_CTL_STAT] &= ~(CTL_PIPE_EMPTY | CTL_WBUF_EMPTY);
    if (!b->pending_bits && !b->blocked) {
        b->reg[VICE_BSP_CTL_STAT] |= CTL_PIPE_EMPTY;
    }
    if (!b->wcount && !b->blocked) {
        b->reg[VICE_BSP_CTL_STAT] |= CTL_WBUF_EMPTY;
    }
}

static void pipeline_reset(SGIViceBsp *b)
{
    b->window = 0;
    b->valid = 0;
    b->pending = 0;
    b->pending_bits = 0;
    b->last_byte = 0;
    b->branching = false;
    b->waiting = false;
    b->swallow = false;
    b->suspended = false;
    b->unfilled = false;
    b->wcount = 0;
    b->scount = 0;
}

/*
 * Dropping CTL_STAT bit 2 empties the uncounted stage; counted halfwords
 * stay in the write buffer.  Inferred.
 */
static void buffer_reset(SGIViceBsp *b)
{
    unsigned counted = b->wcount;

    pipeline_reset(b);
    b->wcount = counted;
    b->unfilled = true;
}

/* A flush pushes out what the write buffer and the stage hold, uncounted. */
bool sgi_vice_bsp_drain(SGIViceBsp *b)
{
    if (!b->wcount && !b->scount) {
        return false;
    }
    for (unsigned i = 0; i < b->wcount; i++) {
        sgi_vice_fifo_push(&b->out, b->wbuf[i]);
    }
    for (unsigned i = 0; i < b->scount; i++) {
        sgi_vice_fifo_push(&b->out, b->stage[i]);
    }
    b->wcount = 0;
    b->scount = 0;
    sgi_vice_bsp_sync(b);
    return true;
}

void sgi_vice_bsp_written(SGIViceBsp *b, unsigned index, uint16_t old)
{
    uint16_t value = b->reg[index];
    uint16_t fell = old & ~value;

    b->waiting = false;
    switch (index) {
    case VICE_BSP_PC:
        b->branching = false;
        break;
    case VICE_BSP_HALT:
        value &= HALT_RESET | HALT_HALT;
        b->reg[index] = value | (value & HALT_HALT ? HALT_ACK : 0);
        if (value & HALT_RESET) {
            pipeline_reset(b);
            b->unfilled = true;
            b->blocked = false;
            b->reg[VICE_BSP_PC] = 0;
            b->reg[VICE_BSP_CAUSE] = 0;
        }
        break;
    case VICE_BSP_CTL_STAT:
        if (fell & CTL_BUFFER) {
            buffer_reset(b);
        }
        if (fell & CTL_IN_RESET) {
            b->in_count = 0;
        }
        if (fell & CTL_OUT_RESET) {
            b->out_count = 0;
        }
        break;
    case VICE_BSP_FIFO_CTL:
        if (value & BIT(2)) {
            b->in.head = b->in.count = 0;
        }
        break;
    }
    sgi_vice_bsp_sync(b);
}

static void halt(SGIViceBsp *b)
{
    b->reg[VICE_BSP_HALT] |= HALT_HALT | HALT_ACK;
}

static void exception(SGIViceBsp *b, uint16_t cause, uint16_t pc)
{
    b->reg[VICE_BSP_CAUSE] |= cause;
    b->reg[VICE_BSP_EPC] = pc;
    halt(b);
    b->ops->interrupt(b->opaque);
}

/* The machine runs on; the processor stays busy until it is reset. */
static void refuse(SGIViceBsp *b, const char *what, uint16_t pc)
{
    qemu_log_mask(LOG_UNIMP, "sgi-vice: BSP %s at 0x%04x is not modelled\n",
                  what, pc);
    b->blocked = true;
}

static void load_byte(SGIViceBsp *b, bool swallow)
{
    uint8_t byte = sgi_vice_fifo_pop(&b->in);

    if (++b->in_bytes % 4 == 0) {
        b->in_count = (b->in_count + 1) & 0xffffff;
    }
    if ((swallow || b->swallow) && !byte && b->last_byte == 0xff) {
        b->last_byte = 0;
        return;
    }
    b->last_byte = byte;
    b->window |= (uint64_t)byte << (56 - b->valid);
    b->valid += 8;
}

/* The 64-bit window takes a word whenever half of it is free. */
static void refill(SGIViceBsp *b, bool swallow)
{
    while (b->valid <= 32 && b->in.count >= 4) {
        for (unsigned i = 0; i < 4; i++) {
            load_byte(b, swallow);
        }
    }
}

/* Make @want bits, at most 56, visible; false while the FIFO is short. */
static bool need(SGIViceBsp *b, unsigned want, bool swallow)
{
    /* djpeg and DV drop 32 bits before their stream; taken as zeros. */
    if (b->unfilled) {
        b->unfilled = false;
        b->window = 0;
        b->valid = 32;
    }
    refill(b, swallow);
    while (b->valid < want) {
        if (!b->in.count) {
            return false;
        }
        load_byte(b, swallow);
    }
    return true;
}

static uint32_t peek(SGIViceBsp *b, unsigned at, unsigned count)
{
    return count ? (b->window << at) >> (64 - count) : 0;
}

static void shift(SGIViceBsp *b, unsigned count)
{
    b->window <<= count;
    b->valid -= count;
}

static void emit(SGIViceBsp *b, uint8_t byte)
{
    /* A halfword is counted when a fifth one pushes it out of the stage. */
    b->stage[b->scount++] = byte;
    if (b->scount < VICE_BSP_STAGE + 2) {
        return;
    }
    b->wbuf[b->wcount++] = b->stage[0];
    b->wbuf[b->wcount++] = b->stage[1];
    b->scount -= 2;
    memmove(b->stage, b->stage + 2, b->scount);
    b->out_count = (b->out_count + 1) & 0xffffff;
    if (b->wcount == VICE_BSP_WBUF) {
        for (unsigned i = 0; i < VICE_BSP_WBUF; i++) {
            sgi_vice_fifo_push(&b->out, b->wbuf[i]);
        }
        b->wcount = 0;
    }
}

/* Whether the output FIFO can take what @bytes more may push into it. */
static bool room(SGIViceBsp *b, unsigned bytes)
{
    unsigned drained = (b->wcount + bytes) / VICE_BSP_WBUF * VICE_BSP_WBUF;

    return b->out.count + drained <= VICE_BSP_FIFO;
}

/* Append the low @length bits, inserting a zero after 0xff if @insert. */
static void pack(SGIViceBsp *b, uint32_t bits, unsigned length, bool insert)
{
    if (!length) {
        return;
    }
    b->pending = b->pending << length | (bits & MAKE_64BIT_MASK(0, length));
    b->pending_bits += length;
    while (b->pending_bits >= 8) {
        uint8_t byte = b->pending >> (b->pending_bits - 8);

        b->pending_bits -= 8;
        emit(b, byte);
        if (insert && byte == 0xff) {
            emit(b, 0);
        }
    }
    /* Not MAKE_64BIT_MASK: it shifts by 64 for an empty field. */
    b->pending &= (1u << b->pending_bits) - 1;
}

/* Append the code of an encode table entry. */
static void pack_entry(SGIViceBsp *b, unsigned index, bool insert)
{
    uint32_t entry = b->ops->table(b->opaque, index);

    if (entry & ENTRY_VALID) {
        unsigned length = MIN(extract32(entry, 16, 5), 16);

        pack(b, entry & 0xffff, length, insert);
    }
}

static void flags(SGIViceBsp *b, uint16_t result, bool carry, bool overflow)
{
    uint16_t *ctl = &b->reg[VICE_BSP_CTL_STAT];

    *ctl = (*ctl & ~FLAGS) | (result & 0x8000 ? FLAG_N : 0) |
           (result ? 0 : FLAG_Z) | (carry ? FLAG_C : 0) |
           (overflow ? FLAG_V : 0);
}

static uint16_t add(SGIViceBsp *b, uint16_t x, uint16_t y, bool carry_in)
{
    uint32_t sum = x + y + carry_in;

    flags(b, sum, sum > UINT16_MAX, ~(x ^ y) & (x ^ sum) & 0x8000);
    return sum;
}

static uint16_t subtract(SGIViceBsp *b, uint16_t x, uint16_t y)
{
    uint16_t difference = x - y;

    flags(b, difference, x < y, (x ^ y) & (x ^ difference) & 0x8000);
    return difference;
}

static bool condition(SGIViceBsp *b, unsigned code)
{
    uint16_t ctl = b->reg[VICE_BSP_CTL_STAT];
    bool less = !(ctl & FLAG_N) != !(ctl & FLAG_V);

    switch (code) {
    case 0:
        return ctl & FLAG_Z;
    case 1:
        return !(ctl & FLAG_Z);
    case 2:
        return !less;
    case 3:
        return less;
    case 7:
        return true;
    default:
        return ctl & (CTL_EXT2 << (6 - code));  /* EXT0 is bit 11 */
    }
}

static uint16_t alternate(SGIViceBsp *b, unsigned n)
{
    if (n == ALT_RPAGE) {
        return b->reg[VICE_BSP_RPAGE];
    }
    if (n >= ALT_ALPHA_H && n <= ALT_BETA_L) {
        return b->window >> (48 - 16 * (n - ALT_ALPHA_H));
    }
    return n == ALT_STATUS ? b->reg[VICE_BSP_CTL_STAT] : b->alt[n];
}

static void set_alternate(SGIViceBsp *b, unsigned n, uint16_t value)
{
    if (n == ALT_RPAGE) {
        b->reg[VICE_BSP_RPAGE] = value;
    } else if (n >= ALT_ALPHA_H && n <= ALT_BETA_L) {
        unsigned at = 48 - 16 * (n - ALT_ALPHA_H);

        b->window = deposit64(b->window, at, 16, value);
    } else if (n == ALT_STATUS) {
        uint16_t old = b->reg[VICE_BSP_CTL_STAT];

        b->reg[VICE_BSP_CTL_STAT] = value;
        sgi_vice_bsp_written(b, VICE_BSP_CTL_STAT, old);
    } else {
        b->alt[n] = value;
    }
}

/* False after a fault, which has halted the processor. */
static bool transfer(SGIViceBsp *b, uint32_t address, uint32_t *value,
                     unsigned size, bool write, uint16_t pc)
{
    if (b->ops->access(b->opaque, address, value, size, write)) {
        return true;
    }
    exception(b, write ? CAUSE_STORE : CAUSE_LOAD, pc);
    return false;
}

static unsigned scan(SGIViceBsp *b, unsigned position)
{
    bool alternate_scan = b->reg[VICE_BSP_CTL_STAT] & CTL_ALTERNATE;

    return scan_order[alternate_scan][position & 63];
}

static void store_coefficient(SGIViceBsp *b, unsigned position, int value,
                              uint16_t pc)
{
    uint32_t half = (uint16_t)value;

    transfer(b, (uint16_t)(b->alt[ALT_BLOCK_PTR] + 2 * scan(b, position)),
             &half, 2, true, pc);
}

/*
 * Walk the table from root_tbl_ptr, four bits a node, consuming nothing.
 * A walk deeper than the window holds counts as an invalid code.
 */
static int walk(SGIViceBsp *b, bool swallow, uint16_t *leaf, unsigned *used)
{
    unsigned node = b->alt[ALT_ROOT], at;

    for (at = 0; at < 32; at += 4) {
        uint32_t entry;

        if (!need(b, at + 4, swallow)) {
            return OP_WAIT;
        }
        entry = b->ops->table(b->opaque, node * 16 + peek(b, at, 4));
        if (entry & LEAF) {
            *leaf = entry;
            *used = at + extract32(entry, 11, 2) + 1;
            return OP_DONE;
        }
        node = entry & 0x7ff;
    }
    *leaf = LEAF | LEAF_EXCEPTION;
    *used = at;
    return OP_DONE;
}

/* Take the escape or bitstream error entry an exception leaf names. */
static int leaf_exception(SGIViceBsp *b, uint16_t leaf, uint16_t resume,
                          uint16_t *next)
{
    if (leaf & LEAF_STOP) {
        b->suspended = true;
        b->resume_pc = resume;
        *next = VECTOR_ESCAPE;
    } else {
        b->reg[VICE_BSP_CAUSE] |= CAUSE_STREAM;
        *next = VECTOR_ERROR;
    }
    b->branching = false;
    return OP_DONE;
}

/* One symbol of generic_leaf_parse or a run-level or run-size parse. */
static int parse(SGIViceBsp *b, unsigned op, bool q, uint16_t pc,
                 uint16_t *next)
{
    bool jpeg = op == 9;
    unsigned used, run, size;
    int position, value;
    uint16_t leaf;

    b->swallow |= jpeg;
    if (walk(b, false, &leaf, &used) == OP_WAIT) {
        return OP_WAIT;
    }
    if (leaf & LEAF_EXCEPTION) {
        shift(b, used);
        /* The block form goes on after RESUME. */
        return leaf_exception(b, leaf, op == 6 || (jpeg && !q) ? pc : pc + 2,
                              next);
    }
    if (op == 8) {
        shift(b, used);
        b->alt[ALT_RESULT] = sextract32(leaf, 0, 11);
        return OP_DONE;
    }
    /* A stop leaf ends the block; only JPEG's DC call stores one. */
    if ((leaf & LEAF_STOP) && !(jpeg && q)) {
        shift(b, used);
        return OP_DONE;
    }
    if (!jpeg) {
        if (!need(b, used + 1, false)) {
            return OP_WAIT;
        }
        value = extract32(leaf, 5, 6);
        value = q ? 2 * value + 1 : value;
        value = peek(b, used, 1) ? -value : value;
        shift(b, used + 1);
        run = leaf & 31;
    } else {
        size = (leaf >> 5) & 31;
        run = leaf & 15;
        if (size > 16) {
            shift(b, used);
            return leaf_exception(b, LEAF_EXCEPTION, pc, next);
        }
        if (!need(b, used + size, false)) {
            return OP_WAIT;
        }
        value = peek(b, used, size);
        if (size && value < 1 << (size - 1)) {
            value -= (1 << size) - 1;
        }
        shift(b, used + size);
        if (q) {
            b->alt[ALT_ACC_RUN] = 0;
            store_coefficient(b, 0, value, pc);
            return OP_DONE;
        }
        if (!size && run != 15) {
            return OP_DONE;
        }
    }
    position = (int16_t)b->alt[ALT_ACC_RUN] + run + 1;
    /* What a run past the block does is unknown: end the parse. */
    if (position < 0 || position > 63) {
        qemu_log_mask(LOG_UNIMP, "sgi-vice: BSP run past the block\n");
        return OP_DONE;
    }
    b->alt[ALT_ACC_RUN] = position;
    if (!jpeg || size) {
        store_coefficient(b, position, value, pc);
    }
    if (op == 5 || (jpeg && position == 63)) {
        return OP_DONE;
    }
    return OP_AGAIN;
}

static int code_search(SGIViceBsp *b, bool aligned, bool swallow)
{
    uint32_t code = (uint32_t)b->alt[ALT_CMP_H] << 16 | b->alt[ALT_CMP_L];
    uint32_t mask = (uint32_t)b->alt[ALT_MASK_H] << 16 | b->alt[ALT_MASK_L];

    b->swallow = swallow;
    if (aligned) {
        shift(b, b->valid % 8);
    }
    for (unsigned i = 0; i < 8; i++) {
        if (!need(b, 32, false)) {
            return OP_WAIT;
        }
        if (!((peek(b, 0, 32) ^ code) & mask)) {
            return OP_DONE;
        }
        shift(b, aligned ? 8 : 1);
    }
    return OP_AGAIN;
}

/* load_code_pack: the JPEG code of one coefficient at rPage + @offset. */
static int code_coefficient(SGIViceBsp *b, unsigned offset, bool ac,
                            bool insert, uint16_t pc)
{
    unsigned base = 16 * b->alt[ALT_ROOT], run, size;
    uint32_t read;
    int value;

    /* Three ZRLs and a code, stuffed, are under 32 bytes. */
    if (!room(b, 32)) {
        return OP_WAIT;
    }
    if (!transfer(b, (uint16_t)(b->reg[VICE_BSP_RPAGE] + offset), &read, 2,
                  false, pc)) {
        return OP_DONE;
    }
    value = (int16_t)read;
    size = value ? 32 - clz32(abs(value)) : 0;
    if (!ac) {
        pack_entry(b, base - 1 - size, insert);
    } else if (!value) {
        b->alt[ALT_ACC_RUN] = MIN(b->alt[ALT_ACC_RUN] + 1, 63);
        return OP_DONE;
    } else {
        for (run = MIN(b->alt[ALT_ACC_RUN], 63); run > 15; run -= 16) {
            unsigned length = MIN(b->alt[ALT_MASK_L], 16);

            pack(b, (uint32_t)b->alt[ALT_MASK_H] >> (16 - length), length,
                 insert);
        }
        pack_entry(b, base + 16 * run + size, insert);
        b->alt[ALT_ACC_RUN] = 0;
    }
    pack(b, value < 0 ? value - 1 : value, size, insert);
    return OP_DONE;
}

static int bitstream(SGIViceBsp *b, uint16_t w, uint16_t pc, uint16_t *next)
{
    unsigned op = (w >> 10) & 15, rd = (w >> 6) & 7, count;
    bool q = w & BIT(9), p = w & BIT(8);
    uint32_t entry;

    switch (op) {
    case 0:     /* getBits */
    case 1:     /* probeBits */
    case 3:     /* getBits with the count in a register */
        count = ((op == 3 ? b->r[w & 7] : w) & 15) + 1;
        if (!need(b, count, q)) {
            return OP_WAIT;
        }
        b->r[rd] = peek(b, 0, count);
        if (op != 1) {
            shift(b, count);
        }
        return OP_DONE;
    case 2:     /* ShiftStream */
        count = (w & 15) + 1;
        if (!need(b, count, q)) {
            return OP_WAIT;
        }
        shift(b, count);
        return OP_DONE;
    case 4:     /* generic_lookup_pack: the code is left justified */
        if (!room(b, 4)) {
            return OP_WAIT;
        }
        /* How rT indexes is unknown; cjpeg wants end of block with rT 1. */
        if (b->r[w & 7] > 1) {
            qemu_log_mask(LOG_UNIMP, "sgi-vice: BSP lookup pack of %u taken"
                          " as end of block\n", b->r[w & 7]);
        }
        entry = b->ops->table(b->opaque, 16 * b->alt[ALT_ROOT]);
        if (entry & ENTRY_VALID) {
            count = MIN(extract32(entry, 16, 5), 16);
            pack(b, (entry & 0xffff) >> (16 - count), count, q);
        }
        return OP_DONE;
    case 5:     /* leaf_run_level_parse */
    case 6:     /* block_run_level_parse */
    case 8:     /* generic_leaf_parse */
    case 9:     /* block_run_size_parse */
        return parse(b, op, q, pc, next);
    case 10:
        return code_search(b, q, p);
    case 12:    /* pack_bitstream: the top bits of rT */
        count = ((w >> 4) & 15) + 1;
        if (!room(b, 4)) {
            return OP_WAIT;
        }
        pack(b, b->r[w & 7] >> (16 - count), count, q);
        return OP_DONE;
    case 13:    /* load_code_pack */
        return code_coefficient(b, w & 0xff, p, q, pc);
    case 14:    /* byte_align: pad output from cmp_h, else skip input */
        if (!b->pending_bits) {
            shift(b, b->valid % 8);
            return OP_DONE;
        }
        if (!room(b, 2)) {
            return OP_WAIT;
        }
        count = 8 - b->pending_bits;
        pack(b, b->alt[ALT_CMP_H] >> (16 - count), count, q);
        return OP_DONE;
    default:
        refuse(b, op == 7 ? "load_code_pack_H261" : "bitstream code", pc);
        return OP_WAIT;
    }
}

void sgi_vice_bsp_step(SGIViceBsp *b)
{
    uint16_t pc = b->reg[VICE_BSP_PC], next = pc + 2, target = 0;
    unsigned rd, rs, rt, op;
    uint16_t address, x, y;
    bool branch = false;
    uint32_t value;
    uint16_t w;

    if (!sgi_vice_bsp_running(b)) {
        return;
    }
    if ((pc & 1) || pc >= CODE_SIZE ||
        !b->ops->fetch(b->opaque, CODE_BASE + pc, &value)) {
        exception(b, CAUSE_PC, pc);
        sgi_vice_bsp_sync(b);
        return;
    }
    w = value;
    if (b->branching) {
        next = b->target;
    }
    switch (w >> 14) {
    case 2:     /* loads, stores and immediates against rPage */
        op = (w >> 11) & 7;
        rd = (w >> 8) & 7;
        address = b->reg[VICE_BSP_RPAGE] +
                  (w & 0xff) * (op == 0 || op == 3 ? 2 : 1);
        if (op >= 6) {
            b->r[rd] = deposit32(b->r[rd], op == 6 ? 0 : 8, 8, w);
        } else if (op >= 3) {
            value = op == 5 ? b->r[rd] >> 8 : b->r[rd];
            transfer(b, address, &value, op == 3 ? 2 : 1, true, pc);
        } else if (transfer(b, address, &value, op ? 1 : 2, false, pc)) {
            b->r[rd] = !op ? value :
                       deposit32(b->r[rd], op == 1 ? 0 : 8, 8, value);
        }
        break;
    case 0:     /* compare and branch */
        op = (w >> 11) & 7;
        rd = (w >> 8) & 7;
        switch (op) {
        case 1:     /* CMPI zero-extends: MPEG slice codes are below 0xb0 */
            x = (uint8_t)b->r[rd];
            y = (uint8_t)w;
            flags(b, x - y, x < y, false);
            break;
        case 2:     /* ANDI only sets flags: MPEG tests its MB count's parity */
            flags(b, b->r[rd] & w & 0xff, false, false);
            break;
        case 3:     /* B, counted from the delay slot */
            branch = condition(b, rd);
            target = pc + 2 + 2 * (int8_t)w;
            break;
        case 4:     /* BREAK */
            exception(b, CAUSE_BREAK, pc);
            break;
        case 5:     /* ADDI: DV steps its block pointer by 0x80 */
            b->r[rd] = add(b, b->r[rd], (uint8_t)w, false);
            break;
        case 6:     /* JR */
            branch = condition(b, rd);
            target = b->r[w & 7];
            break;
        case 7:     /* RESUME, taken to have no delay slot */
            if (b->suspended) {
                next = b->resume_pc;
                b->suspended = false;
                b->branching = false;
            }
            break;
        default:    /* NOP */
            break;
        }
        break;
    case 1:     /* arithmetic and copies */
        op = (w >> 10) & 15;
        rd = (w >> 6) & 7;
        rs = (w >> 3) & 7;
        rt = w & 7;
        x = b->r[rs];
        y = b->r[rt];
        switch (op) {
        case 0:
            b->r[rd] = add(b, x, y, (w & BIT(9)) &&
                           (b->reg[VICE_BSP_CTL_STAT] & FLAG_C));
            break;
        case 1:
            b->r[rd] = subtract(b, x, y);
            break;
        case 2:
            subtract(b, x, y);
            break;
        case 3:
        case 4:
        case 9:
            b->r[rd] = op == 3 ? x & y : op == 4 ? x | y : x ^ y;
            flags(b, b->r[rd], false, false);
            break;
        case 5:     /* LSHIFT */
            b->r[rd] = x << (y & 15);
            flags(b, b->r[rd], false, false);
            break;
        case 6:     /* ARSHIFT, one place */
            b->r[rd] = (int16_t)x >> 1;
            flags(b, b->r[rd], x & 1, false);
            break;
        case 7:     /* MULT: taken as signed */
            value = (int16_t)x * (int16_t)y;
            b->r[rd] = value;
            b->alt[ALT_CMP_H] = value >> 16;
            break;
        case 10:    /* ABS takes NEG's operand, inferred: no program uses it */
            if ((int16_t)y < 0) {
                b->r[rd] = subtract(b, 0, y);
            } else {
                flags(b, y, false, false);
                b->r[rd] = y;
            }
            break;
        case 11:    /* NEG reads rT, or rD: no program tells them apart */
            b->r[rd] = subtract(b, 0, y);
            break;
        case 12:    /* COPYTO */
            set_alternate(b, (w >> 6) & 15, x);
            break;
        case 13:    /* COPYFROM */
            b->r[rd] = alternate(b, extract32(w, 9, 1) << 3 | rs);
            break;
        case 14:    /* LLOADH */
            if (transfer(b, y, &value, 2, false, pc)) {
                b->r[rd] = value;
            }
            break;
        case 15:    /* LSTOREH */
            value = x;
            transfer(b, y, &value, 2, true, pc);
            break;
        case 8:     /* XLATE: scan index to raster index */
            b->r[rd] = scan(b, x);
            break;
        }
        break;
    case 3:
        op = bitstream(b, w, pc, &next);
        if (op != OP_DONE) {
            b->waiting = op == OP_WAIT && !b->blocked;
            sgi_vice_bsp_sync(b);
            return;
        }
        break;
    }
    if (!b->blocked && sgi_vice_bsp_running(b)) {
        b->reg[VICE_BSP_PC] = next;
        b->branching = branch;
        b->target = target;
    }
    sgi_vice_bsp_sync(b);
}

static const VMStateDescription vmstate_vice_fifo = {
    .name = "sgi-vice-bsp/fifo",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(data, SGIViceFifo, VICE_BSP_FIFO),
        VMSTATE_UINT8(head, SGIViceFifo),
        VMSTATE_UINT8(count, SGIViceFifo),
        VMSTATE_END_OF_LIST()
    },
};

static int bsp_post_load(void *opaque, int version_id)
{
    SGIViceBsp *b = opaque;

    return b->in.head < VICE_BSP_FIFO && b->in.count <= VICE_BSP_FIFO &&
           b->out.head < VICE_BSP_FIFO && b->out.count <= VICE_BSP_FIFO &&
           b->valid <= 64 && b->pending_bits < 8 &&
           b->wcount < VICE_BSP_WBUF && !(b->wcount & 1) &&
           b->scount < VICE_BSP_STAGE + 2 ? 0 : -EINVAL;
}

const VMStateDescription vmstate_sgi_vice_bsp = {
    .name = "sgi-vice-bsp",
    .version_id = 3,
    .minimum_version_id = 3,
    .post_load = bsp_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16_ARRAY(reg, SGIViceBsp, VICE_BSP_REGS),
        VMSTATE_UINT16_ARRAY(r, SGIViceBsp, 8),
        VMSTATE_UINT16_ARRAY(alt, SGIViceBsp, 16),
        VMSTATE_STRUCT(in, SGIViceBsp, 0, vmstate_vice_fifo, SGIViceFifo),
        VMSTATE_STRUCT(out, SGIViceBsp, 0, vmstate_vice_fifo, SGIViceFifo),
        VMSTATE_UINT64(window, SGIViceBsp),
        VMSTATE_UINT8(valid, SGIViceBsp),
        VMSTATE_UINT32(pending, SGIViceBsp),
        VMSTATE_UINT8(pending_bits, SGIViceBsp),
        VMSTATE_UINT16(target, SGIViceBsp),
        VMSTATE_BOOL(branching, SGIViceBsp),
        VMSTATE_BOOL(blocked, SGIViceBsp),
        VMSTATE_BOOL(waiting, SGIViceBsp),
        VMSTATE_BOOL(swallow, SGIViceBsp),
        VMSTATE_BOOL(suspended, SGIViceBsp),
        VMSTATE_BOOL(unfilled, SGIViceBsp),
        VMSTATE_UINT16(resume_pc, SGIViceBsp),
        VMSTATE_UINT8_ARRAY(wbuf, SGIViceBsp, VICE_BSP_WBUF),
        VMSTATE_UINT8(wcount, SGIViceBsp),
        VMSTATE_UINT8_ARRAY(stage, SGIViceBsp, VICE_BSP_STAGE + 2),
        VMSTATE_UINT8(scount, SGIViceBsp),
        VMSTATE_UINT8(last_byte, SGIViceBsp),
        VMSTATE_UINT32(in_bytes, SGIViceBsp),
        VMSTATE_UINT32(in_count, SGIViceBsp),
        VMSTATE_UINT32(out_count, SGIViceBsp),
        VMSTATE_END_OF_LIST()
    },
};
