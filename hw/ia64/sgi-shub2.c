/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI SHub 2: the identity words, the local registers the firmware uses
 * before its first console message and the L1 word link. Any other offset is
 * refused and logged, never answered.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/bitops.h"
#include "qemu/timer.h"
#include "chardev/char-fe.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "hw/ia64/sgi-shub2.h"

/* Local-window offsets of the rows. */
#define SHUB2_CHIP_WORD                 0x0ULL
#define SHUB2_SLICE_WORD                0x20020010ULL
#define SHUB2_ADDRESS_MODE_WORD         0x20110000ULL
#define SHUB2_PROCESSOR_TYPE_WORD       0x20110010ULL
#define SHUB2_NODE_WORD                 0x10060f00ULL

#define SHUB2_CHIP_PART                 0x254
#define SHUB2_CHIP_PART_SHIFT           12
#define SHUB2_NODE_WORD_NASID_SHIFT     32
#define SHUB2_NODE_WORD_NASID_BITS      14
/* Bits 55:32: NASID, sharing fields, sharing-domain size, range check. */
#define SHUB2_NODE_WORD_WRITABLE    MAKE_64BIT_MASK(32, 24)
/* The NASID sits at bit 40 - address-mode of the global window address. */
#define SHUB2_NASID_SHIFT_BASE          40

/* 256 local and 256 global entries and the override word of one unit. */
#define SHUB2_ROUTE_WORDS               513

#define SHUB2_RTC_CTL                   0x10060700ULL
#define SHUB2_RTC_CTL_ENABLE            BIT_ULL(0)
/* The count field of the clock control gives the tick period in 10 ns. */
#define SHUB2_RTC_PERIOD_NS(ctl)        (10 * (extract64(ctl, 4, 10) + 1))

typedef enum {
    K_CHIP,
    K_SLICE,
    K_ADDRESS_MODE,
    K_PROCESSOR_TYPE,
    K_NODE,
    K_STORE,            /* plain 64-bit storage, reset 0 */
    K_UNTIL_WRITTEN,    /* storage that is refused until it is written */
    K_RTC_CTL,
    K_RTC,
    K_ELECT,            /* the election word */
    K_ELECT_ALIAS,      /* its write alias: first writer wins */
    K_LOCK_RELEASE,
    K_LOCK_TAKE,
    K_PROGRESS_PORT,    /* 16-bit stores, traced */
    K_PROGRESS_COPY,
    K_EVENT,            /* read 0, read-only: UART events, FSB config */
    K_EVENT_CLEAR,      /* write-only, traced */
    K_L1_TX_DATA,       /* write-only: eight bytes to the L1 link */
    K_L1_TX_STATUS,
    K_L1_RX_DATA,
    K_L1_RX_STATUS,
    K_RACK_SLOT,
} Shub2Kind;

/* @count instances (0 is one) at @offset + n * @stride. */
typedef struct Shub2Row {
    hwaddr offset;
    Shub2Kind kind;
    unsigned count;
    hwaddr stride;
} Shub2Row;

#define ROW(o, k)           { o, k }
#define ROWS(o, k, n, st)   { o, k, n, st }

static const Shub2Row shub2_rows[] = {
    ROW(SHUB2_CHIP_WORD, K_CHIP),
    ROW(SHUB2_SLICE_WORD, K_SLICE),
    ROW(SHUB2_ADDRESS_MODE_WORD, K_ADDRESS_MODE),
    ROW(SHUB2_PROCESSOR_TYPE_WORD, K_PROCESSOR_TYPE),
    ROW(SHUB2_NODE_WORD, K_NODE),

    ROW(SHUB2_RTC_CTL, K_RTC_CTL),
    ROW(0x101c0000, K_RTC),
    ROW(0x101d0080, K_ELECT),
    ROW(0x101d0088, K_ELECT_ALIAS),
    ROWS(0x101d0180, K_LOCK_RELEASE, 2, 0x80),
    ROWS(0x101d0188, K_LOCK_TAKE, 2, 0x80),
    ROW(0x101d0100, K_STORE),
    ROWS(0x101d0280, K_STORE, 3, 0x80),
    ROW(0x101d0c00, K_STORE),
    ROWS(0x101d0400, K_STORE, 2, 0x80),
    ROWS(0xf0000000, K_PROGRESS_PORT, 4, 0x10000),
    ROWS(0x10030000, K_PROGRESS_COPY, 4, 0x80),
    /* No UART event is ever raised: the words read 0. */
    ROWS(0x10010000, K_EVENT, 2, 0x80),
    ROWS(0x10010008, K_EVENT_CLEAR, 2, 0x80),
    /* SH2_FSB_POWER_ON_CONFIG: bits 63:60 of 0 give the 200 MHz clock. */
    ROW(0x20010008, K_EVENT),

    /* The L1 link: transmit word and status, receive word and status. */
    ROW(0x10038000, K_L1_TX_DATA),
    ROW(0x10038080, K_L1_TX_STATUS),
    ROW(0x10038100, K_L1_RX_DATA),
    ROW(0x10038180, K_L1_RX_STATUS),
    ROW(0x10038200, K_RACK_SLOT),

    ROW(0x10020000, K_UNTIL_WRITTEN),
    ROW(0x000100d8, K_UNTIL_WRITTEN),
    ROWS(0x10060c00, K_UNTIL_WRITTEN, 4, 0x80),
    /* SH2_FIRMWARE_REMAP: stored, the remap itself is not modelled. */
    ROW(0x20110008, K_UNTIL_WRITTEN),
    /* The directory access word of each of the two directory ports. */
    ROWS(0x31000, K_UNTIL_WRITTEN, 2, 0x20000),
    /* Written 1 at the second stage and in the PMI set-up; no name known. */
    ROW(0x10000400, K_UNTIL_WRITTEN),
    /* OB_LA_START_ADDRESS and OB_LA_END_ADDRESS, written by node set-up. */
    ROWS(0x10064380, K_UNTIL_WRITTEN, 2, 0x80),

    /* The 27 interrupt configuration words, then their enables. */
    ROWS(0x10000480, K_STORE, 10, 0x100),
    ROWS(0x10001780, K_STORE, 4, 0x100),
    ROWS(0x10000080, K_STORE, 2, 0x100),
    ROWS(0x10000f80, K_STORE, 2, 0x100),
    ROWS(0x10001b80, K_STORE, 4, 0x100),
    ROWS(0x10001280, K_STORE, 5, 0x100),
    ROWS(0x10000500, K_STORE, 10, 0x100),
    ROWS(0x10001800, K_STORE, 4, 0x100),
    ROWS(0x10000200, K_STORE, 2, 0x80),
    ROWS(0x10001100, K_STORE, 2, 0x80),
    ROWS(0x10001c00, K_STORE, 4, 0x100),
    ROWS(0x10001300, K_STORE, 5, 0x100),

    /* Per-slice words, words the firmware zeroes, and per-port words. */
    ROWS(0x500315e0, K_STORE, 2, 0x10),
    ROW(0x50031590, K_STORE),
    ROW(0x500315b0, K_STORE),
    ROW(0x50031570, K_STORE),
    ROWS(0x50000020, K_STORE, 2, 0x2000),
    /* SH2_XNNI0_VCSWITCH_FLOW and the port-1 word: read, then written back. */
    ROWS(0x50030490, K_STORE, 2, 0x200),
    ROWS(0x500304b0, K_STORE, 4, 0x10),
    ROWS(0x500306b0, K_STORE, 4, 0x10),
    ROWS(0x50030500, K_STORE, 2, 0x200),
    ROWS(0x50001040, K_STORE, 4, 0x10),

    /* Registers the firmware only writes: the offsets of its init tables. */
    ROWS(0x88, K_UNTIL_WRITTEN, 6, 8),
    ROW(0xc0, K_UNTIL_WRITTEN),
    ROWS(0xd0, K_UNTIL_WRITTEN, 5, 8),
    ROW(0x100, K_UNTIL_WRITTEN),
    ROWS(0x33000, K_UNTIL_WRITTEN, 3, 0x20),
    ROWS(0x33800, K_UNTIL_WRITTEN, 3, 0x20),
    ROWS(0x53000, K_UNTIL_WRITTEN, 3, 0x20),
    ROWS(0x53800, K_UNTIL_WRITTEN, 3, 0x20),
    ROW(0x4a000, K_UNTIL_WRITTEN),
    ROW(0x6a000, K_UNTIL_WRITTEN),
    ROWS(0x10050280, K_UNTIL_WRITTEN, 7, 0x80),
    ROWS(0x10050608, K_UNTIL_WRITTEN, 2, 0x80),
    ROW(0x10050700, K_UNTIL_WRITTEN),
    ROWS(0x10071000, K_UNTIL_WRITTEN, 9, 0x80),
    ROWS(0x10071880, K_UNTIL_WRITTEN, 3, 0x80),
    ROW(0x20050080, K_UNTIL_WRITTEN),
    ROW(0x20050500, K_UNTIL_WRITTEN),
    ROW(0x20050a80, K_UNTIL_WRITTEN),
    ROWS(0x20052060, K_UNTIL_WRITTEN, 3, 8),
    ROW(0x20060080, K_UNTIL_WRITTEN),
    ROW(0x20060480, K_UNTIL_WRITTEN),
    ROWS(0x20060608, K_UNTIL_WRITTEN, 2, 0x80),
    ROW(0x20060788, K_UNTIL_WRITTEN),
    ROWS(0x30000080, K_UNTIL_WRITTEN, 2, 0x100),
    ROWS(0x30000200, K_UNTIL_WRITTEN, 2, 0x80),
    ROWS(0x50000048, K_UNTIL_WRITTEN, 3, 8),
    ROWS(0x50002048, K_UNTIL_WRITTEN, 3, 8),
    ROWS(0x50031110, K_UNTIL_WRITTEN, 7, 0x10),
    ROWS(0x50031280, K_UNTIL_WRITTEN, 2, 0x10),
    ROWS(0x500312c0, K_UNTIL_WRITTEN, 2, 0x10),
    ROWS(0x50031300, K_UNTIL_WRITTEN, 6, 0x10),
    ROWS(0x50031360, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x500315c0, K_UNTIL_WRITTEN, 2, 0x10),
    ROWS(0x50031700, K_UNTIL_WRITTEN, 2, 0x10),
    ROWS(0x500317d0, K_UNTIL_WRITTEN, 3, 0x10),
    ROWS(0x50031800, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50031900, K_UNTIL_WRITTEN, 8, 0x10),
    ROWS(0x500319c0, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50031a00, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50031b40, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50031bc0, K_UNTIL_WRITTEN, 4, 0x10),
    ROW(0x50040008, K_UNTIL_WRITTEN),
    ROW(0x50040028, K_UNTIL_WRITTEN),
    ROW(0x50040040, K_UNTIL_WRITTEN),
    ROWS(0x50040060, K_UNTIL_WRITTEN, 3, 0x10),
    ROWS(0x500400a0, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x500400f0, K_UNTIL_WRITTEN, 9, 0x10),
    ROWS(0x50040208, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50040240, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50040308, K_UNTIL_WRITTEN, 2, 0x20),
    ROWS(0x50040340, K_UNTIL_WRITTEN, 2, 0x20),
    ROWS(0x50040408, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50040440, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50040508, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50040540, K_UNTIL_WRITTEN, 6, 0x10),
    ROWS(0x50040608, K_UNTIL_WRITTEN, 4, 0x10),
    ROWS(0x50040640, K_UNTIL_WRITTEN, 6, 0x10),

    /*
     * The five routing units' local and global tables and override word,
     * and the words the table writer read-modify-writes after them.
     */
    ROWS(0x50020000, K_STORE, SHUB2_ROUTE_WORDS, 8),
    ROWS(0x50022000, K_STORE, SHUB2_ROUTE_WORDS, 8),
    ROWS(0x50024000, K_STORE, SHUB2_ROUTE_WORDS, 8),
    ROWS(0x50026000, K_STORE, SHUB2_ROUTE_WORDS, 8),
    ROWS(0x50028000, K_STORE, SHUB2_ROUTE_WORDS, 8),
    ROWS(0x50030520, K_STORE, 2, 0x200),
    ROW(0x10068300, K_STORE),
    ROW(0x10068200, K_UNTIL_WRITTEN),
};

/* First storage slot of each row that has storage. */
static unsigned shub2_slot_base[ARRAY_SIZE(shub2_rows)];

static unsigned shub2_row_count(const Shub2Row *row)
{
    return row->count ? row->count : 1;
}

static bool shub2_has_slots(const Shub2Row *row)
{
    return row->kind == K_STORE || row->kind == K_UNTIL_WRITTEN;
}

static void shub2_assign_slots(void)
{
    unsigned next = 0;

    for (unsigned i = 0; i < ARRAY_SIZE(shub2_rows); i++) {
        shub2_slot_base[i] = next;
        if (shub2_has_slots(&shub2_rows[i])) {
            next += shub2_row_count(&shub2_rows[i]);
        }
    }
    g_assert(next == SGI_SHUB2_STORE_SLOTS);
}

/*
 * An access the model does not implement: log it and fail the transaction.
 * The line has the form sgi-shub's refusals use.
 */
static MemTxResult shub2_refuse(hwaddr offset, unsigned size, bool write,
                                uint64_t value, const char *why,
                                MemTxResult r)
{
    qemu_log_mask(LOG_UNIMP, "sgi-shub2: unsupported %s at 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 ": %s\n",
                  write ? "write" : "read", offset, size, value, why);
    return r;
}

/* An accepted write the log shows: a progress code or an event clear. */
static void shub2_note(const char *what, hwaddr offset, uint64_t value)
{
    qemu_log_mask(LOG_UNIMP, "sgi-shub2: %s at 0x%" HWADDR_PRIx
                  " value 0x%" PRIx64 "\n", what, offset, value);
}

/* No row at @offset is a decode error; a width or direction it lacks is not. */
static MemTxResult shub2_decode(hwaddr offset, unsigned size, bool write,
                                uint64_t value, const Shub2Row **row,
                                unsigned *slot, unsigned *n)
{
    *row = NULL;
    for (unsigned i = 0; i < ARRAY_SIZE(shub2_rows) && !*row; i++) {
        const Shub2Row *r = &shub2_rows[i];
        hwaddr d = offset - r->offset;

        if (offset < r->offset) {
            continue;
        }
        if (shub2_row_count(r) == 1 ? d == 0 :
            (d % r->stride == 0 && d / r->stride < r->count)) {
            *row = r;
            *n = shub2_row_count(r) == 1 ? 0 : d / r->stride;
            *slot = shub2_slot_base[i] + *n;
        }
    }
    if (!*row) {
        return shub2_refuse(offset, size, write, value,
                            "register not modelled", MEMTX_DECODE_ERROR);
    }
    if ((*row)->kind == K_PROGRESS_PORT) {
        if (!write) {
            return shub2_refuse(offset, size, write, value,
                                "register is not readable", MEMTX_ERROR);
        }
        return size == 2 ? MEMTX_OK :
            shub2_refuse(offset, size, write, value,
                         "progress stores are 16 bits wide", MEMTX_ERROR);
    }
    if (!write && ((*row)->kind == K_ELECT_ALIAS ||
                   (*row)->kind == K_LOCK_RELEASE ||
                   (*row)->kind == K_EVENT_CLEAR ||
                   (*row)->kind == K_L1_TX_DATA)) {
        return shub2_refuse(offset, size, write, value,
                            "register is not readable", MEMTX_ERROR);
    }
    if (size != 8) {
        return shub2_refuse(offset, size, write, value,
                            "register is 64 bits wide", MEMTX_ERROR);
    }
    /* The identity kinds before K_NODE are read-only. */
    if (write && ((*row)->kind <= K_PROCESSOR_TYPE ||
                  (*row)->kind == K_PROGRESS_COPY ||
                  (*row)->kind == K_EVENT ||
                  (*row)->kind == K_LOCK_TAKE ||
                  (*row)->kind == K_L1_TX_STATUS ||
                  (*row)->kind == K_L1_RX_DATA ||
                  (*row)->kind == K_RACK_SLOT)) {
        return shub2_refuse(offset, size, write, value,
                            "register is read-only", MEMTX_ERROR);
    }
    return MEMTX_OK;
}

/* The counter, from the clock control's period while its enable bit is set. */
static uint64_t shub2_rtc_count(SGIShub2State *s)
{
    int64_t ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->rtc_base_ns;

    if (!(s->rtc_ctl & SHUB2_RTC_CTL_ENABLE)) {
        return s->rtc_base_count;
    }
    return s->rtc_base_count + ns / SHUB2_RTC_PERIOD_NS(s->rtc_ctl);
}

/* Present the next eight reply bytes, padded with the frame flag. */
static void shub2_l1_refill(SGIShub2State *s)
{
    unsigned n = MIN(8, s->l1_rx_len);

    if (s->l1_rx_full || !n) {
        return;
    }
    s->l1_rx_word = 0x7e7e7e7e7e7e7e7eULL;
    for (unsigned i = 0; i < n; i++) {
        s->l1_rx_word = deposit64(s->l1_rx_word, 8 * i, 8, s->l1_rx[i]);
    }
    s->l1_rx_len -= n;
    memmove(s->l1_rx, s->l1_rx + n, s->l1_rx_len);
    s->l1_rx_full = true;
}

static int shub2_l1_can_read(void *opaque)
{
    SGIShub2State *s = opaque;

    return sizeof(s->l1_rx) - s->l1_rx_len;
}

static void shub2_l1_receive(void *opaque, const uint8_t *buf, int size)
{
    SGIShub2State *s = opaque;

    memcpy(s->l1_rx + s->l1_rx_len, buf, size);
    s->l1_rx_len += size;
    shub2_l1_refill(s);
}

/* The firmware sends a frame as 64-bit words, first byte in bits 7:0. */
static void shub2_l1_send(SGIShub2State *s, uint64_t word)
{
    uint8_t bytes[8];

    if (!qemu_chr_fe_backend_connected(&s->l1_chr)) {
        if (!s->l1_tx_noted) {
            s->l1_tx_noted = true;
            qemu_log_mask(LOG_UNIMP, "sgi-shub2: L1 transmit word dropped, "
                          "no L1 is attached\n");
        }
        return;
    }
    stq_le_p(bytes, word);
    qemu_chr_fe_write_all(&s->l1_chr, bytes, sizeof(bytes));
}

/* Drop the word held and take the next one, if its bytes have arrived. */
static void shub2_l1_release(SGIShub2State *s)
{
    s->l1_rx_full = false;
    shub2_l1_refill(s);
    if (qemu_chr_fe_backend_connected(&s->l1_chr)) {
        qemu_chr_fe_accept_input(&s->l1_chr);
    }
}

unsigned sgi_shub2_nasid(SGIShub2State *s)
{
    return extract64(s->node_word, SHUB2_NODE_WORD_NASID_SHIFT,
                     SHUB2_NODE_WORD_NASID_BITS);
}

void sgi_shub2_add_nasid_notifier(SGIShub2State *s, Notifier *notifier)
{
    notifier_list_add(&s->nasid_notifiers, notifier);
}

/* The NASID was written, reset or loaded: move the window, tell the board. */
static void shub2_global_remap(SGIShub2State *s)
{
    unsigned shift = SHUB2_NASID_SHIFT_BASE - s->address_mode;

    memory_region_set_address(&s->global_mmr, SGI_SHUB2_GLOBAL_MMR_BASE |
                              (uint64_t)sgi_shub2_nasid(s) << shift);
    notifier_list_notify(&s->nasid_notifiers, s);
}

static MemTxResult shub2_read(void *opaque, hwaddr offset, uint64_t *data,
                              unsigned size, MemTxAttrs attrs)
{
    SGIShub2State *s = opaque;
    const Shub2Row *row = NULL;
    unsigned slot = 0, n = 0;
    MemTxResult r = shub2_decode(offset, size, false, 0, &row, &slot, &n);

    *data = 0;
    if (r != MEMTX_OK) {
        return r;
    }
    switch (row->kind) {
    case K_CHIP:
        *data = (uint64_t)SHUB2_CHIP_PART << SHUB2_CHIP_PART_SHIFT;
        break;
    case K_SLICE:
        *data = (s->slice_cpu[0] ? 1 : 0) | (s->slice_cpu[1] ? 2 : 0);
        break;
    case K_ADDRESS_MODE:
        *data = s->address_mode;
        break;
    case K_NODE:
        *data = s->node_word;
        break;
    case K_UNTIL_WRITTEN:
        if (!s->store_valid[slot]) {
            return shub2_refuse(offset, size, false, 0,
                                "register not written yet", MEMTX_ERROR);
        }
        /* fall through */
    case K_STORE:
        *data = s->store[slot];
        break;
    case K_RTC_CTL:
        *data = s->rtc_ctl;
        break;
    case K_RTC:
        *data = shub2_rtc_count(s);
        break;
    case K_ELECT:
        *data = s->election;
        break;
    case K_LOCK_TAKE:
        /* A read takes the lock: it returns the old value and sets it. */
        *data = s->lock[n];
        s->lock[n] = 1;
        break;
    case K_L1_TX_STATUS:    /* never busy: a word goes out at once */
    case K_RACK_SLOT:
    case K_PROCESSOR_TYPE:
    case K_PROGRESS_COPY:
    case K_EVENT:
        break;
    case K_L1_RX_STATUS:
        *data = s->l1_rx_full;
        break;
    case K_L1_RX_DATA:
        if (!s->l1_rx_full) {
            return shub2_refuse(offset, size, false, 0,
                                "no L1 reply word is waiting", MEMTX_ERROR);
        }
        *data = s->l1_rx_word;
        break;
    default:
        g_assert_not_reached();
    }
    return MEMTX_OK;
}

static MemTxResult shub2_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    SGIShub2State *s = opaque;
    const Shub2Row *row = NULL;
    unsigned slot = 0, n = 0;
    MemTxResult r = shub2_decode(offset, size, true, value, &row, &slot, &n);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (r != MEMTX_OK) {
        return r;
    }
    switch (row->kind) {
    case K_NODE:
        if ((value ^ s->node_word) & ~SHUB2_NODE_WORD_WRITABLE) {
            return shub2_refuse(offset, size, true, value,
                                "bits outside the NASID, sharing and range "
                                "fields", MEMTX_ERROR);
        }
        s->node_word = value;
        shub2_global_remap(s);
        break;
    case K_STORE:
    case K_UNTIL_WRITTEN:
        s->store[slot] = value;
        s->store_valid[slot] = true;
        break;
    case K_RTC_CTL:
        /* Keep the count continuous across a period or enable change. */
        s->rtc_base_count = shub2_rtc_count(s);
        s->rtc_ctl = value;
        s->rtc_base_ns = now;
        break;
    case K_RTC:
        s->rtc_base_count = value;
        s->rtc_base_ns = now;
        break;
    case K_ELECT:
        s->election = value;
        break;
    case K_ELECT_ALIAS:
        /* The alias takes a value only while the word reads 0. */
        if (!s->election) {
            s->election = value;
        }
        break;
    case K_LOCK_RELEASE:
        /* Only the release is known: a write of 0 frees the lock. */
        if (value) {
            return shub2_refuse(offset, size, true, value, "value not known",
                                MEMTX_ERROR);
        }
        s->lock[n] = 0;
        break;
    case K_PROGRESS_PORT:
        shub2_note("progress", offset, value);
        break;
    case K_EVENT_CLEAR:
        shub2_note("event clear", offset, value);
        break;
    case K_L1_TX_DATA:
        shub2_l1_send(s, value);
        break;
    case K_L1_RX_STATUS:
        /* Only the release is known: a write of 0 takes the word. */
        if (value) {
            return shub2_refuse(offset, size, true, value, "value not known",
                                MEMTX_ERROR);
        }
        shub2_l1_release(s);
        break;
    default:
        g_assert_not_reached();
    }
    return MEMTX_OK;
}

static const MemoryRegionOps shub2_ops = {
    .read_with_attrs = shub2_read,
    .write_with_attrs = shub2_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static void shub2_reset_hold(Object *obj, ResetType type)
{
    SGIShub2State *s = SGI_SHUB2(obj);

    s->node_word = 0;
    shub2_global_remap(s);
    memset(s->store, 0, sizeof(s->store));
    memset(s->store_valid, 0, sizeof(s->store_valid));
    s->election = 0;
    memset(s->lock, 0, sizeof(s->lock));
    s->rtc_ctl = 0;
    s->rtc_base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->rtc_base_count = 0;
    s->l1_rx_len = 0;
    s->l1_rx_word = 0;
    s->l1_rx_full = false;
    if (qemu_chr_fe_backend_connected(&s->l1_chr)) {
        qemu_chr_fe_accept_input(&s->l1_chr);
    }
}

static void shub2_realize(DeviceState *dev, Error **errp)
{
    SGIShub2State *s = SGI_SHUB2(dev);

    if (s->address_mode > 4) {
        error_setg(errp, "sgi-shub2: address-mode %u is above 4",
                   s->address_mode);
        return;
    }
    qemu_chr_fe_set_handlers(&s->l1_chr, shub2_l1_can_read, shub2_l1_receive,
                             NULL, NULL, s, NULL, true);
}

static void shub2_init(Object *obj)
{
    SGIShub2State *s = SGI_SHUB2(obj);

    notifier_list_init(&s->nasid_notifiers);
    memory_region_init_io(&s->local_mmr, obj, &shub2_ops, s,
                          "sgi-shub2.local-mmr", SGI_SHUB2_MMR_SIZE);
    memory_region_init_io(&s->global_mmr, obj, &shub2_ops, s,
                          "sgi-shub2.global-mmr", SGI_SHUB2_MMR_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->local_mmr);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->global_mmr);
}

#define SHUB2_SLICE_CPU(n) \
    DEFINE_PROP_LINK("slice" #n "-cpu", SGIShub2State, slice_cpu[n], \
                     TYPE_CPU, CPUState *)

static const Property shub2_properties[] = {
    DEFINE_PROP_UINT8("address-mode", SGIShub2State, address_mode, 0),
    DEFINE_PROP_CHR("chardev", SGIShub2State, l1_chr),
    SHUB2_SLICE_CPU(0),
    SHUB2_SLICE_CPU(1),
};

static int shub2_post_load(void *opaque, int version_id)
{
    SGIShub2State *s = opaque;

    if (s->l1_rx_len > sizeof(s->l1_rx)) {
        return -EINVAL;
    }
    shub2_global_remap(s);
    return 0;
}

static const VMStateDescription shub2_vmstate = {
    .name = "sgi-shub2",
    .version_id = 3,
    .minimum_version_id = 1,
    .post_load = shub2_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(node_word, SGIShub2State),
        VMSTATE_UINT64_ARRAY_V(store, SGIShub2State, SGI_SHUB2_STORE_SLOTS, 2),
        VMSTATE_BOOL_ARRAY_V(store_valid, SGIShub2State,
                             SGI_SHUB2_STORE_SLOTS, 2),
        VMSTATE_UINT64_V(election, SGIShub2State, 2),
        VMSTATE_UINT64_ARRAY_V(lock, SGIShub2State, 2, 2),
        VMSTATE_UINT64_V(rtc_ctl, SGIShub2State, 2),
        VMSTATE_INT64_V(rtc_base_ns, SGIShub2State, 2),
        VMSTATE_UINT64_V(rtc_base_count, SGIShub2State, 2),
        VMSTATE_UINT8_ARRAY_V(l1_rx, SGIShub2State, SGI_SHUB2_L1_RX_SIZE, 3),
        VMSTATE_UINT32_V(l1_rx_len, SGIShub2State, 3),
        VMSTATE_UINT64_V(l1_rx_word, SGIShub2State, 3),
        VMSTATE_BOOL_V(l1_rx_full, SGIShub2State, 3),
        VMSTATE_END_OF_LIST()
    },
};

static void shub2_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    shub2_assign_slots();
    dc->desc = "SGI SHub 2 node controller (local and global MMR windows)";
    dc->realize = shub2_realize;
    dc->vmsd = &shub2_vmstate;
    device_class_set_props(dc, shub2_properties);
    rc->phases.hold = shub2_reset_hold;
}

static const TypeInfo shub2_type = {
    .name = TYPE_SGI_SHUB2,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIShub2State),
    .instance_init = shub2_init,
    .class_init = shub2_class_init,
};

static void shub2_register_types(void)
{
    type_register_static(&shub2_type);
}

type_init(shub2_register_types)
