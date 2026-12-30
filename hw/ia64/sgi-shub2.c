/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * SGI SHub 2: the identity words, the L1 word link, the board's flash, the
 * block transfer engines, the processor interrupts and the NUMAlink ports, with
 * the vector requests and the remote accesses they carry. The chip's other
 * registers are storage; an offset with no register is refused and logged.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/bitops.h"
#include "qemu/timer.h"
#include "chardev/char-fe.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"
#include "system/runstate.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "hw/ia64/sapic.h"
#include "hw/ia64/sgi-shub2.h"
#include "hw/ia64/sgi-sn2-nasid-target.h"
#include "hw/mips/sgi-net-port.h"

/* Local-window offsets of the rows. */
#define SHUB2_CHIP_WORD                 0x0ULL
#define SHUB2_SLICE_WORD                0x20020010ULL
#define SHUB2_SLICE_WORD_CPUS_READY     BIT_ULL(2)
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

/* SH2_MMRBIST_CTL: the fields SHub 1's engine has, at the same bits. */
#define SHUB2_MMRBIST_CTL               0x20088ULL
#define SHUB2_MMRBIST_RESET             BIT_ULL(44)
#define SHUB2_MMRBIST_IDLE              BIT_ULL(42)
#define SHUB2_MMRBIST_FAIL              BIT_ULL(41)
#define SHUB2_MMRBIST_GO                BIT_ULL(40)

/* SH2_HARD_RESET: bit 0 is HARD_RESET, bits 63:1 are reserved. */
#define SHUB2_HARD_RESET                0x10060780ULL
#define SHUB2_HARD_RESET_BIT            BIT_ULL(0)

/* SH2_IPI_INT: SHub 1's fields, less the vector area. */
#define SHUB2_IPI_INT                   0x10000380ULL
#define SHUB2_IPI_INT_SEND              BIT_ULL(63)
#define SHUB2_IPI_TYPE_INIT             5
#define SHUB2_EVENT_IPI_INT             BIT_ULL(28)
#define SHUB2_EVENT_L1_TO_ASIC          BIT_ULL(32)
#define SHUB2_EVENT_ASIC_TO_L1          BIT_ULL(31)

/* SH2_LOCAL_INT0_CONFIG to 9 and their enables, one every 0x100. */
#define SHUB2_LOCAL_INTS                10
#define SHUB2_LOCAL_INT_CONFIG(n)       (0x10000480ULL + 0x100 * (n))
#define SHUB2_LOCAL_INT_ENABLE(n)       (0x10000500ULL + 0x100 * (n))
#define SHUB2_LOCAL_INT_L1_TO_ASIC      BIT_ULL(17)
#define SHUB2_LOCAL_INT_ASIC_TO_L1      BIT_ULL(16)

/* No write is ever pending or failed. */
#define SHUB2_PIO_WRITES_OK             BIT_ULL(63)

#define SHUB2_BTE_STRIDE                0x10000ULL
#define SHUB2_BTE_LENGTH_MASK           0xffffULL
#define SHUB2_BTE_LINE_SHIFT            7
#define SHUB2_BTE_ERROR                 BIT_ULL(16)
#define SHUB2_BTE_BUSY                  BIT_ULL(20)
#define SHUB2_BTE_ZEROFILL              BIT_ULL(24)
#define SHUB2_BTE_NOTIFY                BIT_ULL(28)
#define SHUB2_BTE_PIO_MODES             (BIT_ULL(32) | BIT_ULL(33))
#define SHUB2_BTE_ADDR_MASK             MAKE_64BIT_MASK(7, 47)

/* The flash's byte registers, named LBI after the PROM's flash class. */
#define SHUB2_LBI_CTL                   0xf0040000ULL
#define SHUB2_LBI_CTL_WRITE_ENABLE      BIT(0)
#define SHUB2_LBI_STATUS                0xf0040008ULL

#define SHUB2_RTC_CTL                   0x10060700ULL
#define SHUB2_RTC_CTL_ENABLE            BIT_ULL(0)
/* SOURCE_SEL: 0 external, 1 internal, 2 "SHub2". */
#define SHUB2_RTC_SOURCE(ctl)           extract64(ctl, 32, 2)
#define SHUB2_RTC_SOURCE_OWN            1
/* The count field of the clock control gives the tick period in 10 ns. */
#define SHUB2_RTC_PERIOD_NS(ctl)        (10 * (extract64(ctl, 4, 10) + 1))

/* Vector requests: SHub 1's fields, at this chip's offsets. */
#define SHUB2_VEC_DATA                  0x10067000ULL
#define SHUB2_VEC_ROUTE                 0x10067100ULL
#define SHUB2_VEC_RDDATA                0x10074000ULL
#define SHUB2_VEC_STATUS                0x10074100ULL
#define SHUB2_VEC_START                 BIT_ULL(62)
#define SHUB2_VEC_BUSY                  BIT_ULL(63)
#define SHUB2_VEC_VALID                 BIT_ULL(63)
#define SHUB2_VEC_PIO_ID_MASK           MAKE_64BIT_MASK(35, 11)
#define SHUB2_VEC_ADDR_MASK             MAKE_64BIT_MASK(3, 32)
#define SHUB2_VEC_ROUTE_END             0xf

/*
 * The PROM takes link state 14 alone as up; SHub 1's is 9. The down value and
 * the credit words are SHub 1's: the PROM wants a non-zero bits 22:16.
 */
#define SHUB2_NI_LINK_UP                14
#define SHUB2_NI_LINK_DOWN              3
#define SHUB2_NI_FLOW_UP                0x18171800ULL
#define SHUB2_NI_FLOW_DOWN              0x1800ULL

/* A node's address spaces, two bits below its NASID. */
#define SHUB2_AS_IO                     0
#define SHUB2_AS_TIO                    1
#define SHUB2_AS_CACHEABLE              3
/* The identity every SN2 chip gives a vector read, over the offset space. */
#define SHUB2_NET_IDENTITY              0x100000000ULL
/* What the NASID target interface calls the global window. */
#define SHUB2_TARGET_GLOBAL_BIT         BIT_ULL(35)

typedef enum {
    K_CHIP,
    K_SLICE,
    K_ADDRESS_MODE,
    K_PROCESSOR_TYPE,
    K_NODE,
    K_STORE,            /* plain 64-bit storage, reset 0 */
    K_NAMED,            /* storage whose reset value is not known: reads 0 */
    K_ALIAS,            /* 8 above a stored register: a written 1 clears */
    K_ALIAS_80,         /* the same, 0x80 below its register */
    K_SCRATCH_ALIAS,    /* 8 above a scratch register; only reads are known */
    K_RTC_CTL,
    K_RTC,
    K_ELECT,            /* the election word */
    K_ELECT_ALIAS,      /* its write alias: first writer wins */
    K_LOCK_RELEASE,
    K_LOCK_TAKE,
    K_PROGRESS_PORT,    /* 16-bit stores, traced */
    K_PROGRESS_COPY,
    K_EVENT,            /* read 0, read-only: event overflow, FSB config */
    K_EVENT_OCCURRED,
    K_EVENT_CLEAR,      /* the alias of either event word; writes are traced */
    K_L1_TX_DATA,       /* write-only: eight bytes to the L1 link */
    K_L1_TX_STATUS,
    K_L1_RX_DATA,
    K_L1_RX_STATUS,
    K_RACK_SLOT,
    K_MMRBIST_CTL,
    K_IPI_INT,
    K_PIO_WRITE_STATUS,
    K_PIO_WRITE_STATUS_ALIAS,
    K_BTE_CSR,
    K_BTE_ADDR,
    K_BTE_STAT,
    K_LBI_CTL,          /* a byte: the flash write enable */
    K_VEC_PARMS,        /* storage; the start bit sends the request */
    K_NI_STAT,          /* a port's link state */
    K_NI_FLOW,          /* a port's link credit words */
    K_LBI_STATUS,       /* a read-only byte: the flash type and its errors */
    K_HARD_RESET,       /* write-only: bit 0 resets the machine */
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
    ROW(0x10010000, K_EVENT_OCCURRED),
    ROW(0x10010080, K_EVENT),
    ROWS(0x10010008, K_EVENT_CLEAR, 2, 0x80),
    /* SH2_FSB_POWER_ON_CONFIG: bits 63:60 of 0 give the 200 MHz clock. */
    ROW(0x20010008, K_EVENT),

    /* The L1 link: transmit word and status, receive word and status. */
    ROW(0x10038000, K_L1_TX_DATA),
    ROW(0x10038080, K_L1_TX_STATUS),
    ROW(0x10038100, K_L1_RX_DATA),
    ROW(0x10038180, K_L1_RX_STATUS),
    ROW(0x10038200, K_RACK_SLOT),

    ROW(SHUB2_LBI_CTL, K_LBI_CTL),
    ROW(SHUB2_LBI_STATUS, K_LBI_STATUS),
    ROW(SHUB2_MMRBIST_CTL, K_MMRBIST_CTL),
    ROW(SHUB2_HARD_RESET, K_HARD_RESET),

    ROW(SHUB2_IPI_INT, K_IPI_INT),
    /* One presence bit per node: 128 words, of which SGI names the first. */
    ROWS(0x10061400, K_STORE, 128, 8),
    ROWS(0x20070200, K_PIO_WRITE_STATUS, 4, 0x80),
    ROWS(0x20070208, K_PIO_WRITE_STATUS_ALIAS, 4, 0x80),
    ROWS(0x20070600, K_PIO_WRITE_STATUS, 4, 0x80),
    ROWS(0x20070608, K_PIO_WRITE_STATUS_ALIAS, 4, 0x80),

    /* The four block transfer engines, and the word that sums them up. */
    ROWS(0x30040000, K_BTE_CSR, SGI_SHUB2_BTES, SHUB2_BTE_STRIDE),
    ROWS(0x30040080, K_BTE_ADDR, SGI_SHUB2_BTES, SHUB2_BTE_STRIDE),
    ROWS(0x30040100, K_BTE_ADDR, SGI_SHUB2_BTES, SHUB2_BTE_STRIDE),
    ROWS(0x30040180, K_BTE_ADDR, SGI_SHUB2_BTES, SHUB2_BTE_STRIDE),
    ROW(0x30020100, K_BTE_STAT),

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
    ROWS(0x50001040, K_NI_FLOW, 4, 0x10),
    ROWS(0x50003040, K_NI_FLOW, 4, 0x10),
    ROWS(0x50000000, K_NI_STAT, 2, 0x2000),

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

#include "sgi-shub2-regs.c.inc"
};

/*
 * SH2_PTC as Linux addresses it: the region id is in offset bits 27:4, and the
 * word has START in bit 63, the page in 60:12, its log2 size in 7:2 and A in 0.
 */
#define SHUB2_PTC               0x70000000ULL
#define SHUB2_PTC_SIZE          0x10000000ULL
#define SHUB2_PTC_START         (1ULL << 63)
#define SHUB2_PTC_VPN           0x1ffffffffffff000ULL

/* First storage slot of each row that has storage. */
static unsigned shub2_slot_base[ARRAY_SIZE(shub2_rows)];

static unsigned shub2_row_count(const Shub2Row *row)
{
    return row->count ? row->count : 1;
}

static bool shub2_has_slots(const Shub2Row *row)
{
    return row->kind == K_STORE || row->kind == K_NAMED ||
           row->kind == K_VEC_PARMS;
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

static const Shub2Row *shub2_find(hwaddr offset, unsigned *slot, unsigned *n)
{
    for (unsigned i = 0; i < ARRAY_SIZE(shub2_rows); i++) {
        const Shub2Row *r = &shub2_rows[i];
        hwaddr d = offset - r->offset;

        if (offset < r->offset) {
            continue;
        }
        if (shub2_row_count(r) == 1 ? d == 0 :
            (d % r->stride == 0 && d / r->stride < r->count)) {
            *n = shub2_row_count(r) == 1 ? 0 : d / r->stride;
            *slot = shub2_slot_base[i] + *n;
            return r;
        }
    }
    return NULL;
}

/* The storage slot of the register the alias row @row at @offset names. */
static unsigned shub2_alias_slot(const Shub2Row *row, hwaddr offset)
{
    unsigned slot = 0, n;
    const Shub2Row *base = shub2_find(row->kind == K_ALIAS_80 ? offset + 0x80 :
                                                                offset - 8,
                                      &slot, &n);

    g_assert(base && shub2_has_slots(base));
    return slot;
}

/* The storage behind the plain register at @offset. */
static uint64_t *shub2_word(SGIShub2State *s, hwaddr offset)
{
    unsigned slot = 0, n;
    const Shub2Row *row = shub2_find(offset, &slot, &n);

    g_assert(row && shub2_has_slots(row));
    s->store_valid[slot] = true;
    return &s->store[slot];
}

/* No row at @offset is a decode error; a width or direction it lacks is not. */
static MemTxResult shub2_decode(hwaddr offset, unsigned size, bool write,
                                uint64_t value, const Shub2Row **row,
                                unsigned *slot, unsigned *n)
{
    *row = shub2_find(offset, slot, n);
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
    if ((*row)->kind == K_LBI_CTL || (*row)->kind == K_LBI_STATUS) {
        if (size != 1) {
            return shub2_refuse(offset, size, write, value,
                                "register is 8 bits wide", MEMTX_ERROR);
        }
        return !write || (*row)->kind == K_LBI_CTL ? MEMTX_OK :
            shub2_refuse(offset, size, write, value,
                         "register is read-only", MEMTX_ERROR);
    }
    if (!write && ((*row)->kind == K_ELECT_ALIAS ||
                   (*row)->kind == K_LOCK_RELEASE ||
                   (*row)->kind == K_HARD_RESET ||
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
                  (*row)->kind == K_SCRATCH_ALIAS ||
                  (*row)->kind == K_BTE_STAT ||
                  (*row)->kind == K_LOCK_TAKE ||
                  (*row)->kind == K_L1_TX_STATUS ||
                  (*row)->kind == K_L1_RX_DATA ||
                  (*row)->kind == K_NI_STAT ||
                  (*row)->kind == K_RACK_SLOT)) {
        return shub2_refuse(offset, size, write, value,
                            "register is read-only", MEMTX_ERROR);
    }
    return MEMTX_OK;
}

static bool shub2_peer_collect(Object *port, unsigned index, void *opaque)
{
    if (object_dynamic_cast(port, TYPE_SGI_SHUB2)) {
        g_ptr_array_add(opaque, port);
    }
    return false;
}

/*
 * The SHub whose clock @s counts: @s, or as a slave the reachable own-clock
 * SHub 2 of lowest NASID, as on SHub 1.
 */
static SGIShub2State *shub2_rtc_clock(SGIShub2State *s)
{
    SGIShub2State *master = NULL;

    if (SHUB2_RTC_SOURCE(s->rtc_ctl) == SHUB2_RTC_SOURCE_OWN) {
        return s;
    }
    if (s->peers_generation != sgi_sn2_nasid_generation()) {
        g_ptr_array_set_size(s->peers, 0);
        sgi_net_port_find(OBJECT(s), shub2_peer_collect, s->peers, NULL, NULL);
        s->peers_generation = sgi_sn2_nasid_generation();
    }
    for (unsigned i = 0; i < s->peers->len; i++) {
        SGIShub2State *peer = g_ptr_array_index(s->peers, i);

        if (SHUB2_RTC_SOURCE(peer->rtc_ctl) == SHUB2_RTC_SOURCE_OWN &&
            (!master || sgi_shub2_nasid(peer) < sgi_shub2_nasid(master))) {
            master = peer;
        }
    }
    return master ? master : s;
}

/*
 * The counter, from the clock control's period while its enable bit is set;
 * a slave reads its master's.
 */
static uint64_t shub2_rtc_count(SGIShub2State *s)
{
    int64_t ns;

    s = shub2_rtc_clock(s);
    ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->rtc_base_ns;
    if (!(s->rtc_ctl & SHUB2_RTC_CTL_ENABLE)) {
        return s->rtc_base_count;
    }
    return s->rtc_base_count + ns / SHUB2_RTC_PERIOD_NS(s->rtc_ctl);
}

uint64_t sgi_shub2_rtc_count(SGIShub2State *s)
{
    return shub2_rtc_count(s);
}

static void shub2_l1_event(SGIShub2State *s);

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
    shub2_l1_event(s);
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

static CPUState *shub2_cpu_for_pid(SGIShub2State *s, unsigned pid)
{
    CPUState *cs = NULL;

    for (unsigned i = 0; i < ARRAY_SIZE(s->slice_cpu); i++) {
        if (s->slice_cpu[i] && ia64_cpu_sapic_id(s->slice_cpu[i]) == pid) {
            cs = s->slice_cpu[i];
        }
    }
    return cs;
}

static bool shub2_vector_valid(unsigned vector)
{
    return vector == 0 || vector == 2 || vector > 15;
}

bool sgi_shub2_deliver_vector(SGIShub2State *s, unsigned pid, uint8_t vector)
{
    CPUState *cs = shub2_cpu_for_pid(s, pid);

    if (!cs || !shub2_vector_valid(vector)) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub2: vector 0x%x for pid 0x%x not "
                      "delivered: no processor or reserved vector\n",
                      vector, pid);
        return false;
    }
    ia64_sapic_set_irq(cs, vector);
    return true;
}

/*
 * Raise a vector, or an INIT, on this node's processor whose id the message
 * names. A message for another node arrives in that node's own window.
 */
static MemTxResult shub2_message(SGIShub2State *s, hwaddr offset, uint64_t msg)
{
    unsigned type = extract64(msg, 0, 3);
    unsigned pid = extract64(msg, 4, 16);
    unsigned vector = extract64(msg, 52, 8);
    CPUState *cs = shub2_cpu_for_pid(s, pid);

    if (!cs) {
        return shub2_refuse(offset, 8, true, msg, "no processor with that id",
                            MEMTX_ERROR);
    }
    if (type == SHUB2_IPI_TYPE_INIT) {
        ia64_sapic_set_init(cs, 0);
    } else if (type == 0 && shub2_vector_valid(vector)) {
        ia64_sapic_set_irq(cs, vector);
    } else {
        return shub2_refuse(offset, 8, true, msg, "interrupt type or vector",
                            MEMTX_ERROR);
    }
    return MEMTX_OK;
}

static MemTxResult shub2_ipi(SGIShub2State *s, hwaddr offset, uint64_t msg)
{
    MemTxResult r = shub2_message(s, offset, msg);

    if (r == MEMTX_OK) {
        s->event |= SHUB2_EVENT_IPI_INT;
    }
    return r;
}

/* Send the message of each local interrupt whose enable has @bit. */
static void shub2_local_int_send(SGIShub2State *s, uint64_t bit)
{
    for (unsigned n = 0; n < SHUB2_LOCAL_INTS; n++) {
        if (*shub2_word(s, SHUB2_LOCAL_INT_ENABLE(n)) & bit) {
            shub2_message(s, SHUB2_LOCAL_INT_CONFIG(n),
                          *shub2_word(s, SHUB2_LOCAL_INT_CONFIG(n)));
        }
    }
}

/*
 * A word from the L1 is ready: latch its event and send the message of each
 * local interrupt it is mapped to. As on the SHub 1, an event still pending
 * sends nothing more.
 */
static void shub2_l1_event(SGIShub2State *s)
{
    if (s->event & SHUB2_EVENT_L1_TO_ASIC) {
        return;
    }
    s->event |= SHUB2_EVENT_L1_TO_ASIC;
    shub2_local_int_send(s, SHUB2_LOCAL_INT_L1_TO_ASIC);
}

/* A word sent is gone at once: latch the event, sending when it was clear. */
static void shub2_l1_idle(SGIShub2State *s)
{
    if (s->event & SHUB2_EVENT_ASIC_TO_L1) {
        return;
    }
    s->event |= SHUB2_EVENT_ASIC_TO_L1;
    shub2_local_int_send(s, SHUB2_LOCAL_INT_ASIC_TO_L1);
}

/*
 * An engine address names the NASID from bit 40, a quarter of the node's
 * memory in bits 37:36 and the offset in it below, whatever the address mode.
 */
static bool shub2_bte_phys(SGIShub2State *s, uint64_t addr, hwaddr *phys)
{
    unsigned quarter = 36 - s->address_mode;

    if (addr & (MAKE_64BIT_MASK(38, 2) |
                (MAKE_64BIT_MASK(0, 36) & ~MAKE_64BIT_MASK(0, quarter)))) {
        return false;
    }
    *phys = extract64(addr, 40, 14) << (SHUB2_NASID_SHIFT_BASE -
                                        s->address_mode) |
            3ULL << (quarter + 2) | extract64(addr, 36, 2) << quarter |
            extract64(addr, 0, quarter);
    return true;
}

/* Copy or fill @len bytes, in 4 KiB chunks; false if any reached no memory. */
static bool shub2_bte_move(SGIShub2State *s, unsigned n, uint64_t len,
                           bool fill)
{
    uint8_t buf[4096] = { 0 };
    hwaddr src = 0, dst;

    if (!shub2_bte_phys(s, s->bte[n].addr[1], &dst) ||
        (!fill && !shub2_bte_phys(s, s->bte[n].addr[0], &src))) {
        return false;
    }
    for (uint64_t done = 0; done < len; done += sizeof(buf)) {
        uint64_t chunk = MIN(len - done, sizeof(buf));

        if ((!fill && address_space_read(&s->dma_as, src + done,
                                         MEMTXATTRS_UNSPECIFIED, buf, chunk)) ||
            address_space_write(&s->dma_as, dst + done,
                                MEMTXATTRS_UNSPECIFIED, buf, chunk)) {
            return false;
        }
    }
    return true;
}

/*
 * A control write with the busy bit runs the whole transfer, under the BQL;
 * the length field bounds it to under 8 MiB. The status it leaves, which the
 * notification line gets too, has no busy bit and no length left. A failure
 * sets the error bit; the code hardware gives with it is not known.
 */
static void shub2_bte_control(SGIShub2State *s, unsigned n, uint64_t value)
{
    uint64_t len = (value & SHUB2_BTE_LENGTH_MASK) << SHUB2_BTE_LINE_SHIFT;
    hwaddr notify;
    uint64_t line;
    bool ok;

    s->bte[n].csr = value;
    if (!(value & SHUB2_BTE_BUSY)) {
        return;
    }
    ok = s->dma_mr && !(value & SHUB2_BTE_PIO_MODES) &&
         shub2_bte_move(s, n, len, value & SHUB2_BTE_ZEROFILL);
    s->bte[n].csr &= ~(SHUB2_BTE_BUSY | SHUB2_BTE_LENGTH_MASK |
                       SHUB2_BTE_ERROR);
    s->bte[n].csr |= ok ? 0 : SHUB2_BTE_ERROR;
    if (value & SHUB2_BTE_NOTIFY) {
        line = cpu_to_le64(s->bte[n].csr);
        if (!s->dma_mr || !shub2_bte_phys(s, s->bte[n].addr[2], &notify) ||
            address_space_write(&s->dma_as, notify, MEMTXATTRS_UNSPECIFIED,
                                &line, sizeof(line))) {
            s->bte[n].csr |= SHUB2_BTE_ERROR;
        }
    }
    if (s->bte[n].csr & SHUB2_BTE_ERROR) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-shub2: transfer engine %u failed: "
                      "control 0x%" PRIx64 " source 0x%" PRIx64
                      " destination 0x%" PRIx64 " notify 0x%" PRIx64 "\n", n,
                      value, s->bte[n].addr[0], s->bte[n].addr[1],
                      s->bte[n].addr[2]);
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
    sgi_sn2_nasid_changed();
}

static bool shub2_ni_linked(SGIShub2State *s, unsigned port)
{
    Object *peer;
    unsigned peer_index;

    return sgi_net_port_neighbor(OBJECT(s), port, &peer, &peer_index);
}

/*
 * Send the request VEC_PARMS holds; it completes inside the start write. No
 * reply leaves VEC_STATUS clear, so the PROM's poll times out.
 */
static void shub2_vec_start(SGIShub2State *s, uint64_t parms)
{
    uint64_t route = *shub2_word(s, SHUB2_VEC_ROUTE);
    unsigned port = extract64(parms, 1, 1);
    bool write = parms & 1;
    SGINetPacket packet = {
        .op = write ? SGI_NET_PACKET_WRITE : SGI_NET_PACKET_READ,
        .addr = parms & SHUB2_VEC_ADDR_MASK,
        .data = *shub2_word(s, SHUB2_VEC_DATA),
    };
    SGINetPacketResult result;

    /* The port picked the first hop; a 0 or 0xf nibble ends the rest. */
    for (unsigned hop = 0; hop < SGI_NET_PORT_MAX_HOPS; hop++) {
        unsigned nibble = (route >> (4 * hop)) & 0xf;

        if (!nibble || nibble == SHUB2_VEC_ROUTE_END) {
            break;
        }
        packet.vector |= (uint64_t)nibble << (4 * hop);
    }
    /* sgi_net_port_forward() consumes the low nibble: the exit port's own. */
    packet.vector = packet.vector << 4 | (port + 1);
    result = sgi_net_port_forward(OBJECT(s), port, port, &packet,
                                  &error_abort);
    if (result != SGI_NET_PACKET_OK) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub2: vector %s 0x%" PRIx64
                      " route 0x%" PRIx64 " port %u got no reply (%s)\n",
                      write ? "write" : "read", packet.addr, route, port,
                      result == SGI_NET_PACKET_ERROR ? "refused" :
                      "nothing answered");
        return;
    }
    *shub2_word(s, SHUB2_VEC_STATUS) = SHUB2_VEC_VALID |
        (parms & SHUB2_VEC_PIO_ID_MASK) | packet.addr | write;
    if (!write) {
        *shub2_word(s, SHUB2_VEC_RDDATA) = packet.value;
    }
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
        *data |= *data ? SHUB2_SLICE_WORD_CPUS_READY : 0;
        break;
    case K_ADDRESS_MODE:
        *data = s->address_mode;
        break;
    case K_NODE:
        *data = s->node_word;
        break;
    case K_ALIAS:
    case K_ALIAS_80:
    case K_SCRATCH_ALIAS:
        *data = s->store[shub2_alias_slot(row, offset)];
        break;
    case K_NAMED:
        if (!s->store_valid[slot]) {
            qemu_log_mask(LOG_UNIMP, "sgi-shub2: read of 0x%" HWADDR_PRIx
                          " before any write: its reset value is not known\n",
                          offset);
        }
        /* fall through */
    case K_STORE:
    case K_VEC_PARMS:
        *data = s->store[slot];
        break;
    case K_NI_STAT:
        *data = shub2_ni_linked(s, n) ? SHUB2_NI_LINK_UP : SHUB2_NI_LINK_DOWN;
        break;
    case K_NI_FLOW:
        *data = shub2_ni_linked(s, extract64(offset, 13, 1)) ?
                SHUB2_NI_FLOW_UP : SHUB2_NI_FLOW_DOWN;
        break;
    case K_EVENT_OCCURRED:
        *data = s->event;
        break;
    case K_EVENT_CLEAR:
        *data = n ? 0 : s->event;
        break;
    case K_PIO_WRITE_STATUS:
    case K_PIO_WRITE_STATUS_ALIAS:
        *data = SHUB2_PIO_WRITES_OK;
        break;
    case K_BTE_CSR:
        *data = s->bte[n].csr;
        break;
    case K_BTE_ADDR:
        *data = s->bte[n].addr[extract64(offset, 7, 2) - 1];
        break;
    case K_BTE_STAT:
        for (unsigned i = 0; i < SGI_SHUB2_BTES; i++) {
            *data |= s->bte[i].csr & SHUB2_BTE_ERROR ? 2ULL << (8 * i) : 0;
        }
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
    case K_MMRBIST_CTL:
        *data = s->mbist_ctl;
        break;
    case K_LBI_CTL:
        *data = s->lbi_ctl;
        break;
    case K_LBI_STATUS:      /* word-writable flash, no error */
    case K_L1_TX_STATUS:    /* never busy: a word goes out at once */
    case K_PROCESSOR_TYPE:
    case K_PROGRESS_COPY:
    case K_EVENT:
        break;
    case K_RACK_SLOT:
        *data = s->rack_slot;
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

/* One store purges the page on every processor of this node. */
static MemTxResult shub2_purge(SGIShub2State *s, hwaddr offset, uint64_t value,
                               unsigned size)
{
    bool purged = false;

    if (size != 8 || (offset & 15) || !(value & SHUB2_PTC_START)) {
        return shub2_refuse(offset, size, true, value,
                            "not a purge: 8 bytes with START set",
                            MEMTX_ERROR);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(s->slice_cpu); i++) {
        if (s->slice_cpu[i]) {
            ia64_cpu_purge_tc(s->slice_cpu[i], value & SHUB2_PTC_VPN,
                              extract64(value, 2, 6), extract64(offset, 4, 24),
                              value & 1);
            purged = true;
        }
    }
    if (!purged) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub2: purge reaches no processor: none "
                      "is linked to this node\n");
    }
    return MEMTX_OK;
}

static MemTxResult shub2_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    SGIShub2State *s = opaque;
    const Shub2Row *row = NULL;
    unsigned slot = 0, n = 0;
    MemTxResult r;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (offset - SHUB2_PTC < SHUB2_PTC_SIZE) {
        return shub2_purge(s, offset, value, size);
    }
    r = shub2_decode(offset, size, true, value, &row, &slot, &n);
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
    case K_NAMED:
        s->store[slot] = value;
        s->store_valid[slot] = true;
        break;
    case K_VEC_PARMS:
        s->store[slot] = value & ~(SHUB2_VEC_START | SHUB2_VEC_BUSY);
        s->store_valid[slot] = true;
        if (value & SHUB2_VEC_START) {
            shub2_vec_start(s, value);
        }
        break;
    case K_NI_FLOW:
        break;      /* the credits follow the link */
    case K_ALIAS:
    case K_ALIAS_80:
        s->store[shub2_alias_slot(row, offset)] &= ~value;
        break;
    case K_EVENT_OCCURRED:
        /* As on SHub 1, a one sets a pending bit; the alias clears it. */
        s->event |= value;
        break;
    case K_IPI_INT:
        /* A message without the send bit has no documented effect. */
        if (!(value & SHUB2_IPI_INT_SEND)) {
            return shub2_refuse(offset, size, true, value, "send bit clear",
                                MEMTX_ERROR);
        }
        return shub2_ipi(s, offset, value);
    case K_PIO_WRITE_STATUS:
    case K_PIO_WRITE_STATUS_ALIAS:
        break;      /* no error bit is ever set, so there is none to clear */
    case K_BTE_CSR:
        shub2_bte_control(s, n, value);
        break;
    case K_BTE_ADDR:
        s->bte[n].addr[extract64(offset, 7, 2) - 1] = value &
                                                      SHUB2_BTE_ADDR_MASK;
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
        s->event &= n ? s->event : ~value;
        shub2_note("event clear", offset, value);
        break;
    case K_L1_TX_DATA:
        shub2_l1_send(s, value);
        shub2_l1_idle(s);
        break;
    case K_MMRBIST_CTL:
        /*
         * Every run completes at once and passes, as SHub 1's do: hardware
         * clears the go and reset bits, and no DRAM is modelled to fail.
         */
        s->mbist_ctl = (value & ~(SHUB2_MMRBIST_GO | SHUB2_MMRBIST_FAIL |
                                  SHUB2_MMRBIST_RESET)) | SHUB2_MMRBIST_IDLE;
        break;
    case K_LBI_CTL:
        s->lbi_ctl = value;
        break;
    case K_HARD_RESET:
        if (value & ~SHUB2_HARD_RESET_BIT) {
            return shub2_refuse(offset, size, true, value,
                                "bits 63:1 are reserved", MEMTX_ERROR);
        }
        if (value) {
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        }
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

static uint64_t shub2_flash_read(void *opaque, hwaddr offset, unsigned size)
{
    /* The region stays in ROM mode, so its reads never come here. */
    g_assert_not_reached();
}

/*
 * The firmware stores data words, and 0xffff to erase, with no command
 * cycles, between setting and clearing the control byte's bit 0.
 */
static MemTxResult shub2_flash_write(void *opaque, hwaddr offset,
                                     uint64_t value, unsigned size,
                                     MemTxAttrs attrs)
{
    SGIShub2State *s = opaque;

    if (!(s->lbi_ctl & SHUB2_LBI_CTL_WRITE_ENABLE)) {
        return shub2_refuse(SGI_SHUB2_FLASH_BASE + offset, size, true, value,
                            "the flash is not write-enabled", MEMTX_ERROR);
    }
    stn_le_p((uint8_t *)memory_region_get_ram_ptr(&s->flash) + offset, size,
             value);
    memory_region_flush_rom_device(&s->flash, offset, size);
    if (s->flash_blk && offset < SGI_SHUB2_FLASH_IMAGE &&
        blk_pwrite(s->flash_blk, offset, size,
                   (uint8_t *)memory_region_get_ram_ptr(&s->flash) + offset,
                   0) < 0) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-shub2: the flash file write at "
                      "0x%" HWADDR_PRIx " failed\n", offset);
    }
    return MEMTX_OK;
}

static const MemoryRegionOps shub2_flash_ops = {
    .read = shub2_flash_read,
    .write_with_attrs = shub2_flash_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/* An access at @offset of the global window, the flash included. */
static MemTxResult shub2_global_rw(SGIShub2State *s, hwaddr offset,
                                   uint64_t *value, unsigned size, bool write)
{
    if (offset >= SGI_SHUB2_FLASH_BASE) {
        hwaddr at = offset - SGI_SHUB2_FLASH_BASE;

        if (at + size > SGI_SHUB2_FLASH_SIZE) {
            return shub2_refuse(offset, size, write, *value,
                                "past the end of the window", MEMTX_ERROR);
        }
        if (write) {
            return shub2_flash_write(s, at, *value, size,
                                     MEMTXATTRS_UNSPECIFIED);
        }
        *value = ldn_le_p((uint8_t *)memory_region_get_ram_ptr(&s->flash) + at,
                          size);
        return MEMTX_OK;
    }
    return write ? shub2_write(s, offset, *value, size,
                               MEMTXATTRS_UNSPECIFIED) :
                   shub2_read(s, offset, value, size, MEMTXATTRS_UNSPECIFIED);
}

static bool shub2_nasid_match(Object *port, unsigned index, void *opaque)
{
    return object_dynamic_cast(port, TYPE_SGI_SN2_NASID_TARGET) &&
           SGI_SN2_NASID_TARGET_GET_CLASS(port)->nasid(port) ==
           *(unsigned *)opaque;
}

/* The one target over up cables with @nasid, kept until a NASID changes. */
static Object *shub2_reach(SGIShub2State *s, unsigned nasid)
{
    if (s->reach_generation != sgi_sn2_nasid_generation() ||
        s->reach_nasid != nasid) {
        s->reach = NULL;
        if (sgi_net_port_find(OBJECT(s), shub2_nasid_match, &nasid, &s->reach,
                              NULL) != 1) {
            s->reach = NULL;
        }
        s->reach_nasid = nasid;
        s->reach_generation = sgi_sn2_nasid_generation();
    }
    return s->reach;
}

/*
 * An address nothing nearer answers: another SHub's global window, a TIO's
 * widget space (address space 0) or its registers (address space 1).
 */
static MemTxResult shub2_remote_rw(SGIShub2State *s, hwaddr a, uint64_t *value,
                                   unsigned size, bool write)
{
    unsigned shift = SHUB2_NASID_SHIFT_BASE - s->address_mode;
    unsigned as = extract64(a, shift - 2, 2);
    unsigned nasid = a >> shift;
    hwaddr offset = extract64(a, 0, shift - 2);
    Object *target;

    if (as == SHUB2_AS_CACHEABLE && write) {
        /* The PROM's scrub stores; hardware's answer is unknown. */
        qemu_log_mask(LOG_UNIMP, "sgi-shub2: store to 0x%" HWADDR_PRIx
                      " dropped: no memory claim (approximation)\n", a);
        return MEMTX_OK;
    }
    if (as != SHUB2_AS_IO && !(as == SHUB2_AS_TIO && (nasid & 1))) {
        return shub2_refuse(a, size, write, *value, "no memory claim or "
                            "register window answers", MEMTX_ERROR);
    }
    target = shub2_reach(s, nasid);
    if (!target) {
        return shub2_refuse(a, size, write, *value,
                            "no single reachable node has this NASID",
                            MEMTX_DECODE_ERROR);
    }
    if (as == SHUB2_AS_TIO) {
        offset |= SHUB2_TARGET_GLOBAL_BIT;
    } else if (!(nasid & 1)) {
        if (offset < SGI_SHUB2_GLOBAL_MMR_BASE ||
            offset - SGI_SHUB2_GLOBAL_MMR_BASE >= SGI_SHUB2_MMR_SIZE) {
            return shub2_refuse(a, size, write, *value, "outside the node's "
                                "global window", MEMTX_DECODE_ERROR);
        }
        offset = SHUB2_TARGET_GLOBAL_BIT | (offset - SGI_SHUB2_GLOBAL_MMR_BASE);
    }
    return SGI_SN2_NASID_TARGET_GET_CLASS(target)->access(target, NULL, 0,
                                                          offset, value, size,
                                                          write);
}

static MemTxResult shub2_remote_read(void *opaque, hwaddr addr, uint64_t *data,
                                     unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return shub2_remote_rw(opaque, addr, data, size, false);
}

static MemTxResult shub2_remote_write(void *opaque, hwaddr addr,
                                      uint64_t value, unsigned size,
                                      MemTxAttrs attrs)
{
    /*
     * The store is posted, so one that nothing takes does not fail at the
     * processor: the PROM writes progress codes at a TIO's NASID. The error
     * bits hardware sets for it in the PIO write status are not modelled.
     */
    if (shub2_remote_rw(opaque, addr, &value, size, true) != MEMTX_OK) {
        qemu_log_mask(LOG_UNIMP, "sgi-shub2: store to 0x%" HWADDR_PRIx
                      " lost: nothing took it\n", addr);
    }
    return MEMTX_OK;
}

static const MemoryRegionOps shub2_remote_ops = {
    .read_with_attrs = shub2_remote_read,
    .write_with_attrs = shub2_remote_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

static unsigned shub2_target_nasid(Object *target)
{
    return sgi_shub2_nasid(SGI_SHUB2(target));
}

static MemTxResult shub2_target_access(Object *target, SGIShubState *from,
                                       unsigned slice, hwaddr offset,
                                       uint64_t *value, unsigned size,
                                       bool write)
{
    offset &= ~SHUB2_TARGET_GLOBAL_BIT;
    if (offset >= SGI_SHUB2_MMR_SIZE) {
        return shub2_refuse(offset, size, write, *value,
                            "outside the global window", MEMTX_DECODE_ERROR);
    }
    return shub2_global_rw(SGI_SHUB2(target), offset, value, size, write);
}

static SGINetPacketResult shub2_net_receive(Object *port, unsigned index,
                                            SGINetPacket *packet, Error **errp)
{
    SGIShub2State *s = SGI_SHUB2(port);
    bool write = packet->op == SGI_NET_PACKET_WRITE;
    unsigned exit = packet->vector & 0xf;
    uint64_t value = packet->data;

    if (packet->vector) {
        /* Nibble 1 leaves by NI0, 2 by NI1 (inferred, as SHub 1's). */
        if (exit != 1 && exit != 2) {
            return SGI_NET_PACKET_NONE;
        }
        return sgi_net_port_forward(port, index, exit - 1, packet, errp);
    }
    packet->source = sgi_shub2_nasid(s);
    if (!write && packet->op != SGI_NET_PACKET_READ) {
        return SGI_NET_PACKET_ERROR;
    }
    if ((!packet->addr || packet->addr == SHUB2_NET_IDENTITY) && !write) {
        /* The node word's NASID, and the arrival port in bit 56 (inferred). */
        packet->value = (uint64_t)SHUB2_CHIP_PART << SHUB2_CHIP_PART_SHIFT |
                        (uint64_t)sgi_shub2_nasid(s) <<
                        SHUB2_NODE_WORD_NASID_SHIFT | (uint64_t)index << 56;
        return SGI_NET_PACKET_OK;
    }
    if (packet->addr >= SGI_SHUB2_MMR_SIZE ||
        shub2_global_rw(s, packet->addr, &value, 8, write) != MEMTX_OK) {
        return SGI_NET_PACKET_ERROR;
    }
    packet->value = value;
    return SGI_NET_PACKET_OK;
}

static const char *shub2_net_describe(Object *port, unsigned index)
{
    return index == 0 ? "the SHub 2's NI0 port" : "the SHub 2's NI1 port";
}

static bool shub2_net_forwards(Object *port, unsigned index)
{
    return true;
}

static bool shub2_net_neighbor(Object *port, unsigned index,
                               Object **peer_port, unsigned *peer_index)
{
    SGIShub2State *s = SGI_SHUB2(port);

    return index < 2 && s->ni_cable[index] &&
           sgi_net_cable_neighbor(s->ni_cable[index], port, index, peer_port,
                                  peer_index);
}

/* Pass the flood on, once, to the wired peers. */
static void shub2_net_peer_changed(Object *port, unsigned index)
{
    SGIShub2State *s = SGI_SHUB2(port);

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

MemoryRegion *sgi_shub2_flash(SGIShub2State *s)
{
    return &s->flash;
}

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
    s->mbist_ctl = SHUB2_MMRBIST_IDLE;
    s->lbi_ctl = 0;
    s->event = 0;
    memset(s->bte, 0, sizeof(s->bte));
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
    /* The path tells each node's flash from the others'. */
    g_autofree char *path = object_get_canonical_path(OBJECT(dev));
    g_autofree char *flash = g_strdup_printf("%s/flash", path);

    if (s->address_mode > 4) {
        error_setg(errp, "sgi-shub2: address-mode %u is above 4",
                   s->address_mode);
        return;
    }
    if (!memory_region_init_rom_device(&s->flash, OBJECT(dev),
                                       &shub2_flash_ops, s, flash,
                                       SGI_SHUB2_FLASH_SIZE, errp)) {
        return;
    }
    memset(memory_region_get_ram_ptr(&s->flash), 0xff, SGI_SHUB2_FLASH_SIZE);
    if (s->flash_blk) {
        int64_t len = blk_getlength(s->flash_blk);

        if (len != SGI_SHUB2_FLASH_IMAGE) {
            error_setg(errp, "sgi-shub2: the flash file is %" PRId64 " bytes, "
                       "not %u", len, (unsigned)SGI_SHUB2_FLASH_IMAGE);
            return;
        }
        if (blk_set_perm(s->flash_blk, BLK_PERM_CONSISTENT_READ |
                         BLK_PERM_WRITE, BLK_PERM_ALL, errp) < 0) {
            return;
        }
        if (blk_pread(s->flash_blk, 0, SGI_SHUB2_FLASH_IMAGE,
                      memory_region_get_ram_ptr(&s->flash), 0) < 0) {
            error_setg(errp, "sgi-shub2: cannot read the flash file");
            return;
        }
    }
    memory_region_init_alias(&s->flash_local, OBJECT(dev),
                             "sgi-shub2.flash.local", &s->flash, 0,
                             SGI_SHUB2_FLASH_SIZE);
    memory_region_add_subregion(&s->local_mmr, SGI_SHUB2_FLASH_BASE,
                                &s->flash_local);
    memory_region_init_alias(&s->flash_global, OBJECT(dev),
                             "sgi-shub2.flash.global", &s->flash, 0,
                             SGI_SHUB2_FLASH_SIZE);
    memory_region_add_subregion(&s->global_mmr, SGI_SHUB2_FLASH_BASE,
                                &s->flash_global);
    if (s->dma_mr) {
        address_space_init(&s->dma_as, s->dma_mr, "sgi-shub2.dma");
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
    memory_region_init_io(&s->remote_mmr, obj, &shub2_remote_ops, s,
                          "sgi-shub2.remote", SGI_SHUB2_NASID_SPACE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->local_mmr);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->global_mmr);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->remote_mmr);
    s->peers = g_ptr_array_new();
    s->peers_generation = UINT64_MAX;
}

static void shub2_finalize(Object *obj)
{
    SGIShub2State *s = SGI_SHUB2(obj);

    if (s->dma_as.root) {
        address_space_destroy(&s->dma_as);
    }
    g_ptr_array_unref(s->peers);
}

#define SHUB2_SLICE_CPU(n) \
    DEFINE_PROP_LINK("slice" #n "-cpu", SGIShub2State, slice_cpu[n], \
                     TYPE_CPU, CPUState *)

static const Property shub2_properties[] = {
    DEFINE_PROP_UINT8("address-mode", SGIShub2State, address_mode, 0),
    DEFINE_PROP_CHR("chardev", SGIShub2State, l1_chr),
    /* The first 4 MiB of the flash, the PROM's variables; unset: erased. */
    DEFINE_PROP_DRIVE("flash", SGIShub2State, flash_blk),
    /* SH2_RACK_SLOT_DATA, the identity word the L1 shifts in; 0 is none. */
    DEFINE_PROP_UINT64("rack-slot", SGIShub2State, rack_slot, 0),
    SHUB2_SLICE_CPU(0),
    SHUB2_SLICE_CPU(1),
    /* Where the transfer engines reach memory; without it they all fail. */
    DEFINE_PROP_LINK("dma-memory", SGIShub2State, dma_mr, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_LINK("ni0-cable", SGIShub2State, ni_cable[0],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
    DEFINE_PROP_LINK("ni1-cable", SGIShub2State, ni_cable[1],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
};

static int shub2_post_load(void *opaque, int version_id)
{
    SGIShub2State *s = opaque;

    if (s->l1_rx_len > sizeof(s->l1_rx)) {
        return -EINVAL;
    }
    shub2_global_remap(s);
    /* An incoming migration's images are inactive: the file is shared then. */
    if (s->flash_blk && !runstate_check(RUN_STATE_INMIGRATE) &&
        blk_pwrite(s->flash_blk, 0, SGI_SHUB2_FLASH_IMAGE,
                   memory_region_get_ram_ptr(&s->flash), 0) < 0) {
        return -EIO;
    }
    return 0;
}

static const VMStateDescription shub2_bte_vmstate = {
    .name = "sgi-shub2/bte",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(csr, SGIShub2Bte),
        VMSTATE_UINT64_ARRAY(addr, SGIShub2Bte, 3),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription shub2_vmstate = {
    .name = "sgi-shub2",
    .version_id = 6,
    .minimum_version_id = 6,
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
        VMSTATE_UINT64_V(mbist_ctl, SGIShub2State, 4),
        VMSTATE_UINT8_V(lbi_ctl, SGIShub2State, 4),
        VMSTATE_UINT64_V(event, SGIShub2State, 4),
        VMSTATE_STRUCT_ARRAY(bte, SGIShub2State, SGI_SHUB2_BTES, 4,
                             shub2_bte_vmstate, SGIShub2Bte),
        VMSTATE_END_OF_LIST()
    },
};

static void shub2_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGINetPortClass *npc = SGI_NET_PORT_CLASS(oc);
    SGISn2NasidTargetClass *ntc = SGI_SN2_NASID_TARGET_CLASS(oc);

    shub2_assign_slots();
    dc->desc = "SGI SHub 2 node controller (local and global MMR windows)";
    dc->realize = shub2_realize;
    dc->vmsd = &shub2_vmstate;
    device_class_set_props(dc, shub2_properties);
    rc->phases.hold = shub2_reset_hold;
    npc->describe = shub2_net_describe;
    npc->forwards = shub2_net_forwards;
    npc->neighbor = shub2_net_neighbor;
    npc->peer_changed = shub2_net_peer_changed;
    npc->receive = shub2_net_receive;
    ntc->nasid = shub2_target_nasid;
    ntc->access = shub2_target_access;
}

static const TypeInfo shub2_type = {
    .name = TYPE_SGI_SHUB2,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIShub2State),
    .instance_init = shub2_init,
    .instance_finalize = shub2_finalize,
    .class_init = shub2_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_NET_PORT },
        { TYPE_SGI_SN2_NASID_TARGET },
        { }
    },
};

static void shub2_register_types(void)
{
    type_register_static(&shub2_type);
}

type_init(shub2_register_types)
