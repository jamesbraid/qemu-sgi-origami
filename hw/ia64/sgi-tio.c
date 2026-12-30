/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The TIO: a NUMAlink I/O node with an odd NASID of its own, as the Prism and
 * the Altix 4700 carry it. It answers the registers the PROMs touch and
 * refuses everything else, visibly. docs/system/ia64/tio.rst rates each
 * behaviour.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "chardev/char-fe.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "hw/ia64/sgi-shub.h"
#include "hw/ia64/sgi-shub2.h"
#include "hw/ia64/sgi-tio.h"
#include "hw/ia64/sgi-sn2-nasid-target.h"
#include "hw/mips/sgi-net-port.h"
#include "hw/mips/sgi/net-cable.h"

#define TIO_PART                0x4422
/* Part, manufacturer 0x24 and a fixed 1: a write leaves the low half. */
#define TIO_IDENTITY_BITS       ((uint64_t)TIO_PART << 12 | 0x24 << 1 | 1)
/* A real TIO comes out of reset as NASID 1, with 0x20 nodes a bit. */
#define TIO_NI_PORT_SHIFT       56
#define TIO_NODE_ID_RESET       0x0020000100000000ULL
#define TIO_REVISION_SHIFT      28
#define TIO_NASID_SHIFT         32
#define TIO_NASID_MASK          0x3fff
/* The linked values are a Prism TIO's; the others an Altix 350's SHub 1's. */
#define TIO_LINK_UP             9
#define TIO_LINK_DOWN           3
#define TIO_FLOW_UP             0x181800ULL
#define TIO_FLOW_DOWN           0x1800ULL
#define TIO_PORT_SHIFT          13
#define TIO_GLOBAL_BIT          BIT_ULL(35)
#define TIO_SLOTS               8
#define TIO_CORELETS            3
#define TIO_WINDOW_SHIFT        28
#define TIO_BIG_SHIFT           30
#define TIO_BIG_BASE            (1ULL << TIO_BIG_SHIFT)
#define TIO_ITTE_VALID          BIT_ULL(16)
#define TIO_ITTE_CORELET_SHIFT  12
#define TIO_ITTE_GIB_MASK       0xff
#define TIO_WIDGET_SIZE         (4ULL << TIO_BIG_SHIFT)
#define TIO_STORE_WORDS         (1677 + 602)
#define TIO_L1_RX_SIZE          512
#define TIO_CORETALK_BITS       54
#define TYPE_SGI_TIO_IOMMU "sgi-tio-iommu"
#define TIO_CORETALK_NASID_SHIFT 40
#define TIO_CHIPLET_SHIFT       38
#define TIO_CHIPLET_LOCAL       1
#define TIO_MEMORY_NASIDS       BIT(11)
#define TIO_TARGET_NASID_SHIFT  50
#define TIO_TARGET_PID_SHIFT    4
#define TIO_TARGET_PID_BITS     16
#define TIO_TARGET_TYPE_BITS    3
#define TIO_VECTOR_SHIFT        56
#define TIO_SHUB2_VECTOR_MASK   0xff
#define TIO_GC_SOURCE_SHIFT     32
#define TIO_GC_SOURCE_INTERNAL  1
#define TIO_GC_MAX_COUNT_MASK   0x3ff0ULL
/* Conveyor belt 3's credits, with nothing on corelet 3. */
#define TIO_FPGA_CREDITS        3

/* Global window offsets of the rows with a behaviour of their own. */
#define TIO_IDENTITY            0x100000000ULL
/* The same word in the SHub 2 PROM's view, at the start of the registers. */
#define TIO_IDENTITY_SHUB2      0x80000000ULL
#define TIO_NODE_ID             0x90060e80ULL
#define TIO_GC_SRC_CTRL         0x90060700ULL
#define TIO_RTC                 0x901c0000ULL
/* Scratch 2, where the L1 leaves the identity word. */
#define TIO_SCRATCH2            0x901d0100ULL
#define TIO_LOCK_RELEASE        0x901d0180ULL
#define TIO_LOCK_STATUS         0x901d0188ULL

typedef enum {
    ROW_NONE,
    ROW_IDENTITY,
    ROW_NODE_ID,
    ROW_LOCK_RELEASE,
    ROW_LOCK_STATUS,
    ROW_LINK,
    ROW_FLOW,
    ROW_L1_TX,
    ROW_L1_STATUS,
    ROW_L1_RX,
    ROW_L1_RX_STATUS,
    ROW_PORT_STATUS,
    ROW_NI_RESET_EN,
    ROW_SLOT_TARGET,
    ROW_SLOT_IN_USE,
    ROW_TRIGGER,
    ROW_STATUS,
    ROW_ITTE,
    ROW_FPGA_CREDIT,
    ROW_STORE,
    ROW_ALIAS,          /* 8 above a store word: a written 1 clears */
} TioRow;

/* count words from base, step apart; a ROW_STORE run takes store slots. */
static const struct TioRun {
    uint32_t base;
    uint16_t count;
    uint16_t step;
    TioRow row;
} tio_runs[] = {
    { 0xd0000000, 2, 0x2000, ROW_LINK },
    { 0xd0000048, 2, 0x2000, ROW_PORT_STATUS },
    { 0xd0000010, 2, 0x2000, ROW_NI_RESET_EN },
    /* Link-quality words of each port, and the controller's status word. */
    { 0xd0001040, 4, 0x10, ROW_FLOW },
    { 0xd0003040, 4, 0x10, ROW_FLOW },
    /* The controller word link: transmit, its status, receive, its status. */
    { 0x90038000, 1, 8, ROW_L1_TX },
    { 0x90038080, 1, 8, ROW_L1_STATUS },
    { 0x90038100, 1, 8, ROW_L1_RX },
    { 0x90038180, 1, 8, ROW_L1_RX_STATUS },
    { 0x90001080, TIO_SLOTS, 0x100, ROW_SLOT_TARGET },
    { 0x90001800, TIO_SLOTS, 0x80, ROW_SLOT_IN_USE },
    { 0x90001000, TIO_SLOTS, 0x100, ROW_TRIGGER },
    { 0x90010000, 2, 0x80, ROW_STATUS },
    { 0xb0008800, TIO_SLOTS, 8, ROW_ITTE },
    { 0xb000be18, 1, 8, ROW_FPGA_CREDIT },
    /* Node bit vectors. */
    { 0x90060000, 4, 0x80, ROW_STORE },
    { 0x90060280, 4, 0x80, ROW_STORE },
    { 0x90060800, 4, 0x80, ROW_STORE },
    { 0x90060a00, 4, 0x80, ROW_STORE },
    { 0xb0008880, 4, 8, ROW_STORE },
    { 0xb00088a0, 4, 8, ROW_STORE },
    /* Per port routing tables and words, then the shared pair of tables. */
    { 0xd0024000, 513, 8, ROW_STORE },
    { 0xd0026000, 513, 8, ROW_STORE },
    { 0xd0000020, 2, 0x2000, ROW_STORE },
    { 0xd0030490, 2, 0x200, ROW_STORE },
    { 0xd00304b0, 2, 0x200, ROW_STORE },
    { 0xd00304c0, 2, 0x200, ROW_STORE },
    { 0xd0030500, 2, 0x200, ROW_STORE },
    { 0xd0030520, 2, 0x200, ROW_STORE },
    { 0xd0020000, 513, 8, ROW_STORE },
    /* Not in SGI's list; the SHub 2 PROM reads and writes the second. */
    { 0x901d0280, 3, 0x80, ROW_STORE },
#include "sgi-tio-regs.c.inc"
};

/* Single storage words, sorted; they take the first store slots. */
static const uint32_t tio_words[] = {
    0x90000300, 0x90000480, 0x90000500, 0x90000980, 0x90000a00, 0x90010008,
    0x90010088, 0x90050280, 0x90050300, 0x90050380, 0x90050400,
    0x90050480, 0x90050508, 0x90050588, 0x90050600, 0x90060700, 0x90060f00,
    0x90071000, 0x90071100, 0x90071380, 0x90071900, 0x90071a00, 0x901c0000,
    0x901d0000, 0x901d0080, 0x901d0100,
    0xb0000008, 0xb0000018, 0xb0000020, 0xb0000028,
    0xb0002008, 0xb0002020, 0xb0002040, 0xb0002048, 0xb0004008, 0xb0004020,
    0xb0004040, 0xb0004048, 0xb0004060, 0xb0004068, 0xb0006008, 0xb0006020,
    0xb0006040, 0xb0006048, 0xb0006060, 0xb0006068, 0xb0006100, 0xb0008008,
    0xb0008020, 0xb0008040, 0xb0008048, 0xb0008050, 0xb0008058, 0xb0008060,
    0xb0008100, 0xb000a008, 0xb000a020, 0xb000a060, 0xb000a068, 0xb000b008,
    0xb000b018, 0xb000b020, 0xb000e008, 0xb000e018, 0xb000e020, 0xd0040008,
    0xd0040028, 0xd0040040, 0xd0040060, 0xd0040130, 0xd0040140, 0xd0040150,
    0xd0040160, 0xd0040170, 0xd0040208, 0xd0040218, 0xd0040228, 0xd0040238,
    0xd0040240, 0xd0040250, 0xd0040260, 0xd0040270, 0xd0040508, 0xd0040518,
    0xd0040528, 0xd0040538, 0xd0040540, 0xd0040550, 0xd0040560, 0xd0040570,
    0xd0040580, 0xd0040590, 0xd0040608, 0xd0040618, 0xd0040628, 0xd0040638,
    0xd0040640, 0xd0040650, 0xd0040660, 0xd0040670, 0xd0040680, 0xd0040690,
};

/*
 * What both TIOs of a Prism read after a reset, before the PROM set them up,
 * of the words that hold configuration or credits; the rest read 0 or differ.
 */
static const struct {
    uint32_t base;
    uint8_t count;
    uint16_t step;
    uint64_t value;
} tio_resets[] = {
    { 0x90050000, 1, 8, 0x6300000 },
    { 0x90060000, 4, 0x80, ~0ULL },
    { 0x90060480, 1, 8, 0xf06 },
    { 0xb0000100, 1, 8, 0x1fff },
    { 0xb0000108, 1, 8, 0xfffff },
    { 0xb0002140, 1, 8, 0x7070f0f },
    { 0xb0002150, 1, 8, 0xc0c0700 },
    { 0xb0002190, 1, 8, 0x30f0f },
    { 0xb0004110, 1, 8, 0xf000f00200000 },
    { 0xb0006118, 1, 8, 0x7000700400000 },
    { 0xb0008120, 1, 8, 0x802000030007 },
    { 0xb0008880, 8, 8, ~0ULL },
    { 0xb00088c0, 1, 8, 0xf06 },
    { 0xb0009060, 1, 8, 0x880 },
    { 0xb000a108, 1, 8, 0x20400088 },
    { 0xb000a120, 1, 8, 0x8200088 },
    { 0xb000b818, 2, 0x200, 4 },
    { 0xb000bc18, 1, 8, 6 },
    { 0xb000e108, 1, 8, 0xff },
    { 0xb000e150, 3, 8, 0x8000800 },
    { 0xb000e190, 1, 8, 0x88 },
    { 0xd0000018, 2, 0x2000, 5 },
    { 0xd0000020, 2, 0x2000, 0x7fc6ffd00 },
    { 0xd0030200, 1, 8, 0xf0f3f0f0f3f0000 },
    { 0xd0030210, 1, 8, 0x808081010100000 },
    { 0xd00302b0, 3, 0x10, 0xc0c0c0c0c0c },
};

struct SGITIOState {
    SysBusDevice parent_obj;

    uint8_t revision;
    /* The hubs' generation and address mode, which place memory for DMA. */
    bool shub2;
    uint8_t address_mode;
    uint64_t scratch2_reset;
    SGINetCableState *cable[2];
    SysBusDevice *corelet[TIO_CORELETS];
    MemoryRegion *dma_mr;
    IOMMUMemoryRegion coretalk;
    MemoryRegion trigger;
    AddressSpace trigger_as;
    AddressSpace dma_as;
    uint64_t net_generation;
    AddressSpace corelet_as[TIO_CORELETS];

    uint64_t node_id;
    uint64_t lock;
    uint64_t port_status[2];
    uint64_t ni_reset_en[2];
    uint64_t slot_target[TIO_SLOTS];
    uint64_t slot_in_use[TIO_SLOTS];
    uint64_t itte[TIO_SLOTS];
    uint64_t store[TIO_STORE_WORDS];

    CharFrontend l1_chr;
    /* L1 reply bytes, and the word the firmware is looking at. */
    uint8_t l1_rx[TIO_L1_RX_SIZE];
    uint32_t l1_rx_len;
    uint64_t l1_rx_word;
    bool l1_rx_full;
    /* Not migrated: these only keep the log to one line each. */
    bool l1_tx_noted;
    bool lock_noted;
};

static unsigned tio_nasid(SGITIOState *s)
{
    return (s->node_id >> TIO_NASID_SHIFT) & TIO_NASID_MASK;
}

/* Fail an access the model does not take, and say so. */
static MemTxResult tio_refuse(hwaddr offset, unsigned size, bool write,
                              uint64_t value, const char *why, MemTxResult r)
{
    qemu_log_mask(LOG_UNIMP, "sgi-tio: unsupported %s at 0x%" HWADDR_PRIx
                  " size %u value 0x%" PRIx64 ": %s\n",
                  write ? "write" : "read", offset, size, value, why);
    return r;
}

/* Present the next eight reply bytes, padded with the frame flag. */
static void tio_l1_refill(SGITIOState *s)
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

static int tio_l1_can_read(void *opaque)
{
    SGITIOState *s = opaque;

    return sizeof(s->l1_rx) - s->l1_rx_len;
}

static void tio_l1_receive(void *opaque, const uint8_t *buf, int size)
{
    SGITIOState *s = opaque;

    memcpy(s->l1_rx + s->l1_rx_len, buf, size);
    s->l1_rx_len += size;
    tio_l1_refill(s);
}

/* A word goes out as eight bytes, the first from bits 7:0. */
static void tio_l1_send(SGITIOState *s, uint64_t word)
{
    uint8_t bytes[8];

    if (!qemu_chr_fe_backend_connected(&s->l1_chr)) {
        if (!s->l1_tx_noted) {
            s->l1_tx_noted = true;
            qemu_log_mask(LOG_UNIMP, "sgi-tio: L1 transmit word dropped, "
                          "no L1 is attached\n");
        }
        return;
    }
    stq_le_p(bytes, word);
    qemu_chr_fe_write_all(&s->l1_chr, bytes, sizeof(bytes));
}

/* Drop the word held and take the next one, if its bytes have arrived. */
static void tio_l1_release(SGITIOState *s)
{
    s->l1_rx_full = false;
    tio_l1_refill(s);
    if (qemu_chr_fe_backend_connected(&s->l1_chr)) {
        qemu_chr_fe_accept_input(&s->l1_chr);
    }
}

static int tio_word_cmp(const void *a, const void *b)
{
    return *(const uint32_t *)a > *(const uint32_t *)b ? 1 :
           *(const uint32_t *)a < *(const uint32_t *)b ? -1 : 0;
}

/* The row at global window offset @off and its index (a store slot, or n). */
static TioRow tio_decode(hwaddr off, unsigned *index)
{
    unsigned slot = ARRAY_SIZE(tio_words);
    const uint32_t *word;
    uint32_t key = off;

    *index = 0;
    if (off == TIO_IDENTITY || off == TIO_IDENTITY_SHUB2) {
        return ROW_IDENTITY;
    }
    if (off == TIO_NODE_ID) {
        return ROW_NODE_ID;
    }
    if (off == TIO_LOCK_RELEASE) {
        return ROW_LOCK_RELEASE;
    }
    if (off == TIO_LOCK_STATUS) {
        return ROW_LOCK_STATUS;
    }
    if (off >> 32) {
        return ROW_NONE;
    }
    word = bsearch(&key, tio_words, ARRAY_SIZE(tio_words), sizeof(key),
                   tio_word_cmp);
    if (word) {
        *index = word - tio_words;
        return ROW_STORE;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(tio_runs); i++) {
        const struct TioRun *run = &tio_runs[i];
        uint32_t n = (key - run->base) / run->step;

        if (key >= run->base && !((key - run->base) % run->step) &&
            n < run->count) {
            *index = run->row == ROW_STORE ? slot + n : n;
            if (run->row == ROW_ALIAS) {
                g_assert(tio_decode(off - 8, index) == ROW_STORE);
            }
            return run->row;
        }
        if (run->row == ROW_STORE) {
            slot += run->count;
        }
    }
    return ROW_NONE;
}

static bool tio_match_any_shub(Object *port, unsigned index, void *opaque)
{
    return object_dynamic_cast(port, TYPE_SGI_SHUB) ||
           object_dynamic_cast(port, TYPE_SGI_SHUB2);
}

/*
 * After a reset both of a real Prism's TIOs hold one value, and once the PROM
 * has run both count in step, though it selects the external clock for one and
 * the network's for the other. So the counter follows the system clock, which
 * any SHub reads, from the first count limit on; the internal clock is not
 * modelled.
 */
static uint64_t tio_rtc(SGITIOState *s, uint64_t stored)
{
    unsigned slot;
    uint64_t control;
    Object *shub = NULL;

    tio_decode(TIO_GC_SRC_CTRL, &slot);
    control = s->store[slot];
    if (!(control & TIO_GC_MAX_COUNT_MASK) ||
        extract64(control, TIO_GC_SOURCE_SHIFT, 2) == TIO_GC_SOURCE_INTERNAL ||
        !sgi_net_port_find(OBJECT(s), tio_match_any_shub, NULL, &shub, NULL)) {
        return stored;
    }
    return object_dynamic_cast(shub, TYPE_SGI_SHUB2) ?
           sgi_shub2_rtc_count(SGI_SHUB2(shub)) :
           sgi_shub_rtc_count(SGI_SHUB(shub));
}

static uint64_t tio_identity(SGITIOState *s)
{
    return TIO_IDENTITY_BITS | (uint64_t)s->revision << TIO_REVISION_SHIFT;
}

static uint64_t *tio_row_word(SGITIOState *s, TioRow row, unsigned i)
{
    switch (row) {
    case ROW_PORT_STATUS:
        return &s->port_status[i];
    case ROW_NI_RESET_EN:
        return &s->ni_reset_en[i];
    case ROW_SLOT_TARGET:
        return &s->slot_target[i];
    case ROW_SLOT_IN_USE:
        return &s->slot_in_use[i];
    case ROW_ITTE:
        return &s->itte[i];
    case ROW_STORE:
        g_assert(i < TIO_STORE_WORDS);
        return &s->store[i];
    default:
        g_assert_not_reached();
    }
}

/* One access of 1 to 8 bytes at @addr in corelet @n's widget space. */
static MemTxResult tio_corelet(SGITIOState *s, unsigned n, hwaddr offset,
                               hwaddr addr, uint64_t *value, unsigned size,
                               bool write)
{
    uint8_t bytes[8];
    MemTxResult r;

    if (n >= TIO_CORELETS || !s->corelet[n]) {
        /* The PROM's ID loads: 4 or 8 bytes at any offset read 0. */
        if (!write && (size == 4 || size == 8)) {
            qemu_log_mask(LOG_UNIMP, "sgi-tio: read at 0x%" HWADDR_PRIx
                          " answered 0: no corelet linked: ID word read as 0 "
                          "(approximation)\n", offset);
            *value = 0;
            return MEMTX_OK;
        }
        return tio_refuse(offset, size, write, *value, "no corelet linked",
                          MEMTX_DECODE_ERROR);
    }
    if (addr >= TIO_WIDGET_SIZE) {
        return tio_refuse(offset, size, write, *value,
                          "beyond the corelet's 4 GiB", MEMTX_DECODE_ERROR);
    }
    stn_le_p(bytes, size, *value);
    r = address_space_rw(&s->corelet_as[n], addr, MEMTXATTRS_UNSPECIFIED,
                         bytes, size, write);
    *value = r == MEMTX_OK && !write ? ldn_le_p(bytes, size) : 0;
    return r;
}

/* Big window w, 1 to 7, takes itte entry w - 1; 8 GiB up has no entry. */
static int tio_big_entry(hwaddr offset)
{
    unsigned w = offset >> TIO_BIG_SHIFT;

    return w < TIO_SLOTS ? w - 1 : -1;
}

/* Widget space: four 256 MiB corelet windows, then big windows by itte. */
static MemTxResult tio_widget(SGITIOState *s, hwaddr offset, uint64_t *value,
                              unsigned size, bool write)
{
    int e;
    uint64_t itte;

    if (offset < TIO_BIG_BASE) {
        return tio_corelet(s, offset >> TIO_WINDOW_SHIFT, offset,
                           offset & MAKE_64BIT_MASK(0, TIO_WINDOW_SHIFT),
                           value, size, write);
    }
    e = tio_big_entry(offset);
    if (e < 0 || !(s->itte[e] & TIO_ITTE_VALID)) {
        return tio_refuse(offset, size, write, *value,
                          "no valid big window entry", MEMTX_DECODE_ERROR);
    }
    itte = s->itte[e];
    return tio_corelet(s, extract64(itte, TIO_ITTE_CORELET_SHIFT, 2), offset,
                       (itte & TIO_ITTE_GIB_MASK) << TIO_BIG_SHIFT |
                       (offset & (TIO_BIG_BASE - 1)), value, size, write);
}

/* One access by node offset (bit 35 set: the global window), host order. */
static MemTxResult tio_access(SGITIOState *s, hwaddr offset, uint64_t *value,
                              unsigned size, bool write)
{
    uint64_t in = *value;
    unsigned i;
    TioRow row;
    uint64_t *word;

    if (!(offset & TIO_GLOBAL_BIT)) {
        return tio_widget(s, offset, value, size, write);
    }
    row = tio_decode(offset & (TIO_GLOBAL_BIT - 1) & ~7ULL, &i);
    if (row == ROW_NONE) {
        return tio_refuse(offset, size, write, in, "register not modelled",
                          MEMTX_DECODE_ERROR);
    }
    if (size != 8 || (offset & 7)) {
        return tio_refuse(offset, size, write, in,
                          "registers take aligned 8-byte accesses",
                          MEMTX_ERROR);
    }
    *value = 0;
    switch (row) {
    case ROW_IDENTITY:
    case ROW_LINK:
    case ROW_FLOW:
    case ROW_STATUS:
        if (write) {
            return tio_refuse(offset, size, write, in, "register is read-only",
                              MEMTX_ERROR);
        }
        if (row == ROW_IDENTITY) {
            *value = tio_identity(s);
        } else if (row == ROW_LINK || row == ROW_FLOW) {
            Object *peer;
            unsigned peer_index;
            unsigned port = row == ROW_LINK ? i : extract64(offset,
                                                            TIO_PORT_SHIFT, 1);

            if (sgi_net_port_neighbor(OBJECT(s), port, &peer, &peer_index)) {
                *value = row == ROW_LINK ? TIO_LINK_UP : TIO_FLOW_UP;
            } else {
                *value = row == ROW_LINK ? TIO_LINK_DOWN : TIO_FLOW_DOWN;
            }
        }
        return MEMTX_OK;
    case ROW_NODE_ID: {
        unsigned old = tio_nasid(s);

        if (write) {
            s->node_id = deposit64(in, 0, 32, tio_identity(s)) &
                         ~BIT_ULL(TIO_NI_PORT_SHIFT);
            if (tio_nasid(s) != old) {
                sgi_sn2_nasid_changed();
            }
        } else {
            *value = s->node_id;
        }
        return MEMTX_OK;
    }
    case ROW_LOCK_STATUS:
        if (write) {
            return tio_refuse(offset, size, write, in, "register is read-only",
                              MEMTX_ERROR);
        }
        /* A read takes the lock, as the SHub's pair does (inferred). */
        if (!s->lock_noted) {
            s->lock_noted = true;
            qemu_log_mask(LOG_UNIMP, "sgi-tio: a lock read takes the lock "
                          "(approximation)\n");
        }
        *value = s->lock;
        s->lock = 1;
        return MEMTX_OK;
    case ROW_LOCK_RELEASE:
        if (!write || in) {
            return tio_refuse(offset, size, write, in, write ?
                              "value not known" : "register is write-only",
                              MEMTX_ERROR);
        }
        s->lock = 0;
        return MEMTX_OK;
    case ROW_L1_TX:
        if (!write) {
            return tio_refuse(offset, size, write, in, "register is write-only",
                              MEMTX_ERROR);
        }
        tio_l1_send(s, in);
        return MEMTX_OK;
    case ROW_L1_RX:
        if (write || !s->l1_rx_full) {
            return tio_refuse(offset, size, write, in, write ?
                              "register is read-only" :
                              "no L1 reply word is waiting", MEMTX_ERROR);
        }
        *value = s->l1_rx_word;
        return MEMTX_OK;
    case ROW_L1_RX_STATUS:
        if (!write) {
            *value = s->l1_rx_full;
        } else if (in) {
            return tio_refuse(offset, size, write, in, "value not known",
                              MEMTX_ERROR);
        } else {
            tio_l1_release(s);
        }
        return MEMTX_OK;
    case ROW_TRIGGER:
        return tio_refuse(offset, size, write, in,
                          "an interrupt trigger is not a global window "
                          "register", MEMTX_ERROR);
    case ROW_ALIAS:
        if (write) {
            s->store[i] &= ~in;
        } else {
            *value = s->store[i];
        }
        return MEMTX_OK;
    case ROW_FPGA_CREDIT:
    case ROW_L1_STATUS:
        if (write) {
            return tio_refuse(offset, size, write, in, "register is read-only",
                              MEMTX_ERROR);
        }
        if (row == ROW_FPGA_CREDIT) {
            *value = TIO_FPGA_CREDITS;
            return MEMTX_OK;
        }
        qemu_log_mask(LOG_UNIMP, "sgi-tio: read at 0x%" HWADDR_PRIx " answered "
                      "0: no controller (approximation)\n", offset);
        return MEMTX_OK;
    default:
        word = tio_row_word(s, row, i);
        if (write) {
            *word = in;
        } else {
            *value = (offset & (TIO_GLOBAL_BIT - 1)) == TIO_RTC ?
                     tio_rtc(s, *word) : *word;
        }
        return MEMTX_OK;
    }
}

static bool tio_shub_match(Object *port, unsigned index, void *opaque)
{
    return (object_dynamic_cast(port, TYPE_SGI_SHUB) &&
            sgi_shub_nasid(SGI_SHUB(port)) == *(unsigned *)opaque) ||
           (object_dynamic_cast(port, TYPE_SGI_SHUB2) &&
            sgi_shub2_nasid(SGI_SHUB2(port)) == *(unsigned *)opaque);
}

/* The one SHub over up cables that holds @nasid; none or several is NULL. */
static Object *tio_find_shub(SGITIOState *s, unsigned nasid)
{
    Object *found = NULL;

    return sgi_net_port_find(OBJECT(s), tio_shub_match, &nasid, &found,
                             NULL) == 1 ? found : NULL;
}

static bool tio_deliver(Object *shub, unsigned pid, uint8_t vector)
{
    return object_dynamic_cast(shub, TYPE_SGI_SHUB2) ?
           sgi_shub2_deliver_vector(SGI_SHUB2(shub), pid, vector) :
           sgi_shub_deliver_vector(SGI_SHUB(shub), pid, vector);
}

/* A store to a slot's trigger raises the slot's vector on its processor. */
static MemTxResult tio_trigger(SGITIOState *s, hwaddr addr, uint64_t *value,
                               unsigned size, bool write)
{
    unsigned chiplet = extract64(addr, TIO_CHIPLET_SHIFT, 2), slot;
    uint64_t target, in = *value;
    Object *shub;
    unsigned pid;

    if (chiplet != TIO_CHIPLET_LOCAL ||
        tio_decode(addr & (BIT_ULL(TIO_CHIPLET_SHIFT) - 1), &slot) !=
        ROW_TRIGGER) {
        return tio_refuse(addr, size, write, in, "not an interrupt trigger",
                          MEMTX_DECODE_ERROR);
    }
    if (!write || size != 8) {
        return tio_refuse(addr, size, write, in,
                          "a trigger takes 8-byte writes", MEMTX_ERROR);
    }
    target = s->slot_target[slot];
    shub = tio_find_shub(s, target >> TIO_TARGET_NASID_SHIFT);
    if (!shub) {
        return tio_refuse(addr, size, write, in,
                          "no single SHub holds the slot's target NASID",
                          MEMTX_ERROR);
    }
    pid = extract64(target, TIO_TARGET_PID_SHIFT, TIO_TARGET_PID_BITS);
    if (!object_dynamic_cast(shub, TYPE_SGI_SHUB2)) {
        return tio_deliver(shub, pid, in >> TIO_VECTOR_SHIFT) ? MEMTX_OK :
                                                                MEMTX_ERROR;
    }
    if (!(s->slot_in_use[slot] & 1)) {
        return tio_refuse(addr, size, write, in, "the slot is not enabled",
                          MEMTX_ERROR);
    }
    if (extract64(target, 0, TIO_TARGET_TYPE_BITS)) {
        return tio_refuse(addr, size, write, in, "only type 0, an external "
                          "interrupt, is modelled", MEMTX_ERROR);
    }
    /* A SHub 2 takes the vector in data bits 7:0, a SHub 1 in 63:56. */
    return tio_deliver(shub, pid, in & TIO_SHUB2_VECTOR_MASK) ? MEMTX_OK :
                                                                MEMTX_ERROR;
}

/*
 * The physical address of the memory a coretalk address names. A SHub 2 node's
 * memory comes in four quarters: which one is in bits 37:36, and the offset in
 * it below, as Linux's SH2_NETWORK_ADDRESS lays them out.
 */
static bool tio_memory_phys(SGITIOState *s, hwaddr addr, hwaddr *phys)
{
    unsigned nasid = addr >> TIO_CORETALK_NASID_SHIFT;
    unsigned quarter = 36 - s->address_mode;

    if (extract64(addr, TIO_CHIPLET_SHIFT, 2) || nasid & 1) {
        return false;
    }
    if (!s->shub2) {
        *phys = (hwaddr)nasid << SGI_SHUB_NASID_SHIFT |
                SGI_SHUB_CACHEABLE_BASE | extract64(addr, 0, 36);
        return !extract64(addr, 36, 2) && nasid < TIO_MEMORY_NASIDS;
    }
    *phys = (hwaddr)nasid << (quarter + 4) | 3ULL << (quarter + 2) |
            extract64(addr, 36, 2) << quarter | extract64(addr, 0, quarter);
    return !(extract64(addr, 0, 36) >> quarter) &&
           nasid < 1U << (10 + s->address_mode);
}

static MemTxResult tio_trigger_read(void *opaque, hwaddr addr, uint64_t *data,
                                    unsigned size, MemTxAttrs attrs)
{
    *data = 0;
    return tio_trigger(opaque, addr, data, size, false);
}

static MemTxResult tio_trigger_write(void *opaque, hwaddr addr, uint64_t data,
                                     unsigned size, MemTxAttrs attrs)
{
    return tio_trigger(opaque, addr, &data, size, true);
}

static const MemoryRegionOps tio_trigger_ops = {
    .read_with_attrs = tio_trigger_read,
    .write_with_attrs = tio_trigger_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * Coretalk: NASID 53:40, chiplet 39:38, node offset 37:0. Our own NASID
 * reaches the interrupt triggers; any other even NASID is that node's memory.
 */
static IOMMUTLBEntry tio_translate(IOMMUMemoryRegion *iommu, hwaddr addr,
                                   IOMMUAccessFlags flag, int iommu_idx)
{
    SGITIOState *s = container_of(iommu, SGITIOState, coretalk);
    IOMMUTLBEntry entry = {
        .target_as = &s->trigger_as,
        .iova = addr & ~0xfffULL,
        .translated_addr = addr & ~0xfffULL,
        .addr_mask = 0xfff,
        .perm = IOMMU_RW,
    };
    hwaddr phys;

    if (addr >> TIO_CORETALK_NASID_SHIFT == tio_nasid(s)) {
        return entry;
    }
    if (tio_memory_phys(s, addr, &phys)) {
        entry.target_as = &s->dma_as;
        entry.translated_addr = phys & ~0xfffULL;
        return entry;
    }
    qemu_log_mask(LOG_UNIMP, "sgi-tio: unsupported DMA at 0x%" HWADDR_PRIx
                  ": no memory path to this coretalk address\n", addr);
    entry.perm = IOMMU_NONE;
    return entry;
}

static int tio_notify_flags(IOMMUMemoryRegion *iommu,
                            IOMMUNotifierFlag old_flags,
                            IOMMUNotifierFlag new_flags, Error **errp)
{
    if (new_flags != IOMMU_NOTIFIER_NONE) {
        error_setg(errp, "sgi-tio does not support cached DMA mappings");
        return -EINVAL;
    }
    return 0;
}

static void tio_iommu_class_init(ObjectClass *klass, const void *data)
{
    IOMMUMemoryRegionClass *ic = IOMMU_MEMORY_REGION_CLASS(klass);

    ic->translate = tio_translate;
    ic->notify_flag_changed = tio_notify_flags;
}

static unsigned tio_target_nasid(Object *obj)
{
    return tio_nasid(SGI_TIO(obj));
}

static MemTxResult tio_target_access(Object *obj, SGIShubState *from,
                                     unsigned slice, hwaddr offset,
                                     uint64_t *value, unsigned size,
                                     bool write)
{
    return tio_access(SGI_TIO(obj), offset, value, size, write);
}

static SGINetPacketResult tio_net_receive(Object *port, unsigned index,
                                          SGINetPacket *packet, Error **errp)
{
    SGITIOState *s = SGI_TIO(port);
    unsigned exit = packet->vector & 0xf;
    hwaddr offset = packet->addr | TIO_GLOBAL_BIT;
    bool write = packet->op == SGI_NET_PACKET_WRITE;
    uint64_t value = packet->data;

    if (packet->vector) {
        /* Nibble 1 leaves by port 0, 2 by port 1 (inferred, as the SHub's). */
        if (exit != 1 && exit != 2) {
            return SGI_NET_PACKET_NONE;
        }
        return sgi_net_port_forward(port, index, exit - 1, packet, errp);
    }
    packet->source = tio_nasid(s);
    if (!write && packet->op != SGI_NET_PACKET_READ) {
        tio_refuse(offset, 8, false, 0, "packet is neither a read nor a write",
                   MEMTX_ERROR);
        return SGI_NET_PACKET_ERROR;
    }
    if (!write && !packet->addr) {
        /*
         * Where the SHub 2 PROM reads a chip's identity: the node word's
         * fields, with the arrival port in bit 56.
         */
        packet->value = tio_identity(s) |
                        (uint64_t)tio_nasid(s) << TIO_NASID_SHIFT |
                        (uint64_t)index << TIO_NI_PORT_SHIFT;
        return SGI_NET_PACKET_OK;
    }
    if (tio_access(s, offset, &value, 8, write)) {
        return SGI_NET_PACKET_ERROR;
    }
    if (!write) {
        unsigned slot;
        TioRow row = tio_decode(packet->addr, &slot);

        /* The PROM pairs up cable ends by the port its request came in on. */
        if (row == ROW_IDENTITY || row == ROW_NODE_ID) {
            value |= (uint64_t)index << TIO_NI_PORT_SHIFT;
        }
    }
    packet->value = value;
    return SGI_NET_PACKET_OK;
}

static const char *tio_net_describe(Object *port, unsigned index)
{
    return index == 0 ? "the TIO's port 0" : "the TIO's port 1";
}

static bool tio_net_forwards(Object *port, unsigned index)
{
    return true;
}

static bool tio_net_neighbor(Object *port, unsigned index, Object **peer_port,
                             unsigned *peer_index)
{
    SGITIOState *s = SGI_TIO(port);

    return index < 2 && s->cable[index] &&
           sgi_net_cable_neighbor(s->cable[index], port, index, peer_port,
                                  peer_index);
}

/* Nothing is cached here; pass the flood on, once, to the wired peers. */
static void tio_net_peer_changed(Object *port, unsigned index)
{
    SGITIOState *s = SGI_TIO(port);

    sgi_sn2_nasid_changed();
    if (s->net_generation == sgi_net_port_flood_current()) {
        return;
    }
    s->net_generation = sgi_net_port_flood_current();
    for (unsigned p = 0; p < 2; p++) {
        Object *peer;
        unsigned peer_index;

        if (s->cable[p] &&
            sgi_net_cable_other_end(s->cable[p], port, p, &peer,
                                    &peer_index)) {
            sgi_net_port_peer_changed(peer, peer_index);
        }
    }
}

static void tio_realize(DeviceState *dev, Error **errp)
{
    SGITIOState *s = SGI_TIO(dev);

    if (s->revision > 15) {
        error_setg(errp, "sgi-tio: revision is required: 0 to 15");
        return;
    }
    if (s->address_mode > (s->shub2 ? 4 : 0)) {
        error_setg(errp, "sgi-tio: address-mode is 0 to 4, with shub2 only");
        return;
    }
    if (!s->dma_mr) {
        error_setg(errp, "sgi-tio: dma-memory is required");
        return;
    }
    for (unsigned n = 0; n < TIO_CORELETS; n++) {
        SysBusDevice *sbd = s->corelet[n];

        if (sbd && (!DEVICE(sbd)->realized || sbd->num_mmio < 1)) {
            error_setg(errp, "sgi-tio: corelet-%u must be realized and have "
                       "an MMIO region", n);
            return;
        }
    }
    for (unsigned n = 0; n < TIO_CORELETS; n++) {
        if (s->corelet[n]) {
            address_space_init(&s->corelet_as[n],
                               sysbus_mmio_get_region(s->corelet[n], 0),
                               "sgi-tio.corelet");
        }
    }
    address_space_init(&s->dma_as, s->dma_mr, "sgi-tio.dma");
    address_space_init(&s->trigger_as, &s->trigger, "sgi-tio.trigger");
    qemu_chr_fe_set_handlers(&s->l1_chr, tio_l1_can_read, tio_l1_receive, NULL,
                             NULL, s, NULL, true);
}

static void tio_unrealize(DeviceState *dev)
{
    SGITIOState *s = SGI_TIO(dev);

    for (unsigned n = 0; n < TIO_CORELETS; n++) {
        if (s->corelet[n]) {
            address_space_destroy(&s->corelet_as[n]);
        }
    }
    address_space_destroy(&s->trigger_as);
    address_space_destroy(&s->dma_as);
}

static void tio_instance_init(Object *obj)
{
    SGITIOState *s = SGI_TIO(obj);

    memory_region_init_iommu(&s->coretalk, sizeof(s->coretalk),
                             TYPE_SGI_TIO_IOMMU, obj, "sgi-tio.coretalk",
                             1ULL << TIO_CORETALK_BITS);
    memory_region_init_io(&s->trigger, obj, &tio_trigger_ops, s,
                          "sgi-tio.trigger", 1ULL << TIO_CORETALK_BITS);
}

static void tio_reset_hold(Object *obj, ResetType type)
{
    SGITIOState *s = SGI_TIO(obj);
    unsigned slot;

    s->lock = 0;
    memset(s->port_status, 0, sizeof(s->port_status));
    s->ni_reset_en[0] = s->ni_reset_en[1] = 1;
    memset(s->slot_target, 0, sizeof(s->slot_target));
    memset(s->slot_in_use, 0, sizeof(s->slot_in_use));
    memset(s->itte, 0, sizeof(s->itte));
    memset(s->store, 0, sizeof(s->store));
    for (unsigned i = 0; i < ARRAY_SIZE(tio_resets); i++) {
        for (unsigned n = 0; n < tio_resets[i].count; n++) {
            g_assert(tio_decode(tio_resets[i].base + n * tio_resets[i].step,
                                &slot) == ROW_STORE);
            s->store[slot] = tio_resets[i].value;
        }
    }
    tio_decode(TIO_SCRATCH2, &slot);
    s->store[slot] = s->scratch2_reset;
    s->l1_rx_len = 0;
    s->l1_rx_word = 0;
    s->l1_rx_full = false;
    if (qemu_chr_fe_backend_connected(&s->l1_chr)) {
        qemu_chr_fe_accept_input(&s->l1_chr);
    }
    s->node_id = TIO_NODE_ID_RESET | tio_identity(s);
    sgi_sn2_nasid_changed();
}

static int tio_post_load(void *opaque, int version_id)
{
    SGITIOState *s = opaque;

    if (s->l1_rx_len > sizeof(s->l1_rx)) {
        return -EINVAL;
    }
    sgi_sn2_nasid_changed();
    return 0;
}

static const Property tio_properties[] = {
    DEFINE_PROP_UINT8("revision", SGITIOState, revision, 0xff),
    DEFINE_PROP_BOOL("shub2", SGITIOState, shub2, false),
    DEFINE_PROP_UINT8("address-mode", SGITIOState, address_mode, 0),
    DEFINE_PROP_UINT64("scratch2-reset", SGITIOState, scratch2_reset, 0),
    DEFINE_PROP_LINK("port0-cable", SGITIOState, cable[0],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
    DEFINE_PROP_LINK("port1-cable", SGITIOState, cable[1],
                     TYPE_SGI_NET_CABLE, SGINetCableState *),
    DEFINE_PROP_LINK("corelet-0", SGITIOState, corelet[0], TYPE_SYS_BUS_DEVICE,
                     SysBusDevice *),
    DEFINE_PROP_LINK("corelet-1", SGITIOState, corelet[1], TYPE_SYS_BUS_DEVICE,
                     SysBusDevice *),
    DEFINE_PROP_LINK("corelet-2", SGITIOState, corelet[2], TYPE_SYS_BUS_DEVICE,
                     SysBusDevice *),
    DEFINE_PROP_LINK("dma-memory", SGITIOState, dma_mr, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_CHR("chardev", SGITIOState, l1_chr),
};

static const VMStateDescription tio_vmstate = {
    .name = "sgi-tio",
    .version_id = 4,
    .minimum_version_id = 4,
    .post_load = tio_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(node_id, SGITIOState),
        VMSTATE_UINT64(lock, SGITIOState),
        VMSTATE_UINT64_ARRAY(port_status, SGITIOState, 2),
        VMSTATE_UINT64_ARRAY(ni_reset_en, SGITIOState, 2),
        VMSTATE_UINT64_ARRAY(slot_target, SGITIOState, TIO_SLOTS),
        VMSTATE_UINT64_ARRAY(slot_in_use, SGITIOState, TIO_SLOTS),
        VMSTATE_UINT64_ARRAY(itte, SGITIOState, TIO_SLOTS),
        VMSTATE_UINT64_ARRAY(store, SGITIOState, TIO_STORE_WORDS),
        VMSTATE_UINT8_ARRAY(l1_rx, SGITIOState, TIO_L1_RX_SIZE),
        VMSTATE_UINT32(l1_rx_len, SGITIOState),
        VMSTATE_UINT64(l1_rx_word, SGITIOState),
        VMSTATE_BOOL(l1_rx_full, SGITIOState),
        VMSTATE_END_OF_LIST()
    },
};

static void tio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGINetPortClass *npc = SGI_NET_PORT_CLASS(oc);
    SGISn2NasidTargetClass *ntc = SGI_SN2_NASID_TARGET_CLASS(oc);

    dc->desc = "SGI Prism TIO (NUMAlink I/O node)";
    dc->realize = tio_realize;
    dc->unrealize = tio_unrealize;
    dc->vmsd = &tio_vmstate;
    dc->user_creatable = false;
    device_class_set_props(dc, tio_properties);
    rc->phases.hold = tio_reset_hold;
    npc->describe = tio_net_describe;
    npc->forwards = tio_net_forwards;
    npc->neighbor = tio_net_neighbor;
    npc->peer_changed = tio_net_peer_changed;
    npc->receive = tio_net_receive;
    ntc->nasid = tio_target_nasid;
    ntc->access = tio_target_access;
}

static const TypeInfo tio_types[] = {
    {
        .name = TYPE_SGI_TIO,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(SGITIOState),
        .instance_init = tio_instance_init,
        .class_init = tio_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_SGI_NET_PORT },
            { TYPE_SGI_SN2_NASID_TARGET },
            { }
        },
    }, {
        .name = TYPE_SGI_TIO_IOMMU,
        .parent = TYPE_IOMMU_MEMORY_REGION,
        .class_init = tio_iommu_class_init,
    },
};

DEFINE_TYPES(tio_types)
