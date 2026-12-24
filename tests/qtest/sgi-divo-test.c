/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * QTest for the DIVO board's LINC PCI function behind the Bridge: identity,
 * config space, the 128 MiB window, its special words, the interrupt, the
 * mailbox, the flash and the firmware stand-in's packets. sgi-divo-board-test.c
 * covers the board that places two of them.
 *
 * The facts, and the stand-in as an approximation, are in
 * docs/system/mips/sgi/hardware/divo.rst. A test marked "approximation" pins
 * a model choice, not a measured hardware fact.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "libqos/qgraph.h"
#include "libqos/pci.h"
#include "libqos/pci-sgi-bridge.h"
#include "sgi-migrate.h"
#include "hw/pci/pci_regs.h"

#define LINC_VENDOR_ID      0x10a9
#define LINC_DEVICE_ID      0x0002
#define LINC_SLOT           2
#define BRIDGE_INT_STATUS   0x40000104ULL
#define BRIDGE_DIRECT_MAP   0x40000084ULL
#define TRANSFER_RAM        0x02000000ULL
/* The board's DMA names widget 8, which this head answers with a copy. */
#define HUB_ALIAS(a)        ((8ULL << 48) | (a))
/* The same transfer RAM again, 2 GiB higher. */
#define HIGH_RAM            (0x80000000ULL | TRANSFER_RAM)

#define CFG_BAR1            0x14
#define MAILBOX             0x4400000
#define VIP_ID_REG          0x4c00800
#define CTL                 0x7800000
#define STATUS              0x7800018
#define FLASH               0x7c00000

#define OP_CONTROL          0x03
#define OP_RING_BASE        0x09
#define OP_BUFFER_BASE      0x0c
#define OP_RING_CONSUMED    0x0b
#define OP_READ_BYTE        0x10
#define OP_READ_HALF        0x11
#define OP_READ_WORD        0x12
#define PKT_READ_REPLY      0x04000000
#define READ_UNALIGNED      14
#define OP_BLOCK_SEND       0x20
#define OP_DMA_BUFFER0      0x21
#define OP_LOAD_FIRST       0x23
#define OP_DMA_BUFFER1      0x24
#define OP_LOAD_AUDIO       0x28
#define OP_DMA_ABORT        0x26
#define OP_UNKNOWN          0x3f

#define STATUS_BYTES        0x4000
#define STATUS_CONSUMER     0x14
#define RING_ENTRIES        64
#define ENTRY               0x80
#define VALID               0x7c

/* The file sink's path; its directory also holds a test's log files. */
static char *sink_path;

typedef struct QDivo {
    QOSGraphObject obj;
    QPCIDevice dev;
} QDivo;

typedef struct Divo {
    QDivo *divo;
    QPCIDevice *dev;
    QTestState *qts;
    QGuestAllocator *alloc;
    QPCIBar bar;
    uint64_t ring;
    uint64_t status;
} Divo;

static void *divo_get_driver(void *obj, const char *interface)
{
    QDivo *divo = obj;

    if (!g_strcmp0(interface, "pci-device")) {
        return &divo->dev;
    }
    fprintf(stderr, "%s not present in sgi-divo-linc\n", interface);
    g_assert_not_reached();
}

static void *divo_create(void *pci_bus, QGuestAllocator *alloc, void *addr)
{
    QDivo *divo = g_new0(QDivo, 1);

    qpci_device_init(&divo->dev, pci_bus, addr);
    divo->obj.get_driver = divo_get_driver;
    return &divo->obj;
}

static void divo_open(Divo *t, void *obj, QGuestAllocator *alloc)
{
    memset(t, 0, sizeof(*t));
    t->divo = obj;
    t->dev = &t->divo->dev;
    t->qts = t->dev->bus->qts;
    t->alloc = alloc;
    qtest_sysbus_mmio_map(t->qts, "/machine/peripheral/hub-ram", 0,
                          HUB_ALIAS(TRANSFER_RAM));
    qtest_sysbus_mmio_map(t->qts, "/machine/peripheral/hub-ram-high", 0,
                          HUB_ALIAS(HIGH_RAM));
    qpci_device_enable(t->dev);
    t->bar = qpci_iomap(t->dev, 0, NULL);
}

static uint32_t rd(Divo *t, uint32_t off)
{
    return qpci_io_readl(t->dev, t->bar, off);
}

static void wr(Divo *t, uint32_t off, uint32_t val)
{
    qpci_io_writel(t->dev, t->bar, off, val);
}

static bool pin(Divo *t)
{
    return qtest_readl(t->qts, BRIDGE_INT_STATUS) & (1u << LINC_SLOT);
}

/* A flash byte at the host's offset sits at that offset xor 3 on the bus. */
static void fl_wb(Divo *t, uint32_t at, uint8_t val)
{
    qpci_io_writeb(t->dev, t->bar, FLASH + (at ^ 3), val);
}

static uint8_t fl_rb(Divo *t, uint32_t at)
{
    return qpci_io_readb(t->dev, t->bar, FLASH + (at ^ 3));
}

static void fl_cmd(Divo *t, uint8_t cmd)
{
    fl_wb(t, 0x5555, 0xaa);
    fl_wb(t, 0x2aaa, 0x55);
    fl_wb(t, 0x5555, cmd);
}

/* The stand-in answers after a short delay, as a board's firmware would. */
static void settle(Divo *t)
{
    qtest_clock_step(t->qts, 1000000);
}

/* The host sends a word as two word cycles, the upper half first. */
static void mb_send(Divo *t, unsigned slot, uint64_t word)
{
    wr(t, MAILBOX + slot * 0x10000, word >> 32);
    wr(t, MAILBOX + slot * 0x10000 + 4, word);
    settle(t);
}

static uint64_t op_word(unsigned op, uint64_t payload)
{
    return ((uint64_t)op << 58) | payload;
}

/* A DMA address field: address >> 7 in bits 40:0. */
static uint64_t dma_field(uint64_t addr)
{
    return addr >> 7;
}

static void ring_setup(Divo *t)
{
    t->ring = guest_alloc(t->alloc, RING_ENTRIES * ENTRY);
    qtest_memset(t->qts, HUB_ALIAS(t->ring), 0, RING_ENTRIES * ENTRY);
    mb_send(t, 0, op_word(OP_RING_BASE, dma_field(t->ring)));
}

/* A word-value DMA window delivers the device's dwords as host numbers. */
static uint32_t entry_word(Divo *t, unsigned entry, unsigned dword)
{
    uint8_t bytes[4];

    qtest_memread(t->qts, HUB_ALIAS(t->ring) + entry * ENTRY + dword * 4,
                  bytes, 4);
    return ldl_be_p(bytes);
}

static bool entry_valid(Divo *t, unsigned entry)
{
    return entry_word(t, entry, VALID / 4) != 0;
}

static void ack(Divo *t)
{
    wr(t, STATUS, 1u << 20);
}

static void test_identity(void *obj, void *data, QGuestAllocator *alloc)
{
    QDivo *divo = obj;
    QPCIDevice *dev = &divo->dev;

    g_assert_cmphex(qpci_config_readw(dev, PCI_VENDOR_ID), ==, LINC_VENDOR_ID);
    g_assert_cmphex(qpci_config_readw(dev, PCI_DEVICE_ID), ==, LINC_DEVICE_ID);
    g_assert_cmphex(qpci_config_readb(dev, PCI_INTERRUPT_PIN), ==, 1);
}

/* Dword 0x10 is a 128 MiB window; dword 0x14 is not a BAR and holds 0. */
static void test_config(void *obj, void *data, QGuestAllocator *alloc)
{
    QDivo *divo = obj;
    QPCIDevice *dev = &divo->dev;

    qpci_config_writel(dev, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(dev, PCI_BASE_ADDRESS_0), ==, 0xf8000000);
    qpci_config_writel(dev, CFG_BAR1, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(dev, CFG_BAR1), ==, 0);
}

/* Everything outside the special words is plain storage, to the last word. */
static void test_storage(void *obj, void *data, QGuestAllocator *alloc)
{
    static const uint32_t offsets[] = {
        0x0, 0x100, 0x4c00804, 0x4c00f10, 0x7800008, 0x7800020, 0x7802008,
        0x781000c, 0x7e08000, 0x7ffffff - 3,
    };
    Divo t;

    divo_open(&t, obj, alloc);
    for (unsigned i = 0; i < ARRAY_SIZE(offsets); i++) {
        wr(&t, offsets[i], 0x70345600 + i);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(offsets); i++) {
        g_assert_cmphex(rd(&t, offsets[i]), ==, 0x70345600 + i);
    }
}

static void test_special_words(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    g_assert_cmphex(rd(&t, VIP_ID_REG), ==, 0x000810a9);
    wr(&t, VIP_ID_REG, 0);
    g_assert_cmphex(rd(&t, VIP_ID_REG), ==, 0x000810a9);
    /* Bit 6 of the control word reads 0, whatever was written. */
    wr(&t, CTL, 0xffffffff);
    g_assert_cmphex(rd(&t, CTL), ==, 0xffffffbf);
    wr(&t, CTL, 0x40);
    g_assert_cmphex(rd(&t, CTL), ==, 0);
}

/* A packet raises INTA; write-1-to-clear drops it; a new one raises it. */
static void test_interrupt(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    ack(&t);
    g_assert(!pin(&t));
    mb_send(&t, 1, op_word(OP_READ_BYTE, 0x100));
    g_assert(pin(&t));
    g_assert_cmphex(rd(&t, STATUS) & (3u << 20), ==, 1u << 20);
    /* A write of a zero bit changes nothing. */
    wr(&t, STATUS, 0);
    g_assert(pin(&t));
    ack(&t);
    g_assert(!pin(&t));
    g_assert_cmphex(rd(&t, STATUS) & (3u << 20), ==, 0);
    mb_send(&t, 2, op_word(OP_READ_BYTE, 0x104));
    g_assert(pin(&t));
    /* Bits 21 and 20 clear together; the panic bit never sets. */
    wr(&t, STATUS, 3u << 20);
    g_assert(!pin(&t));
    g_assert_cmphex(rd(&t, STATUS) & (1u << 21), ==, 0);
    /* The other bits are storage. */
    wr(&t, STATUS, 0x01000000);
    g_assert_cmphex(rd(&t, STATUS), ==, 0x01000000);
}

/* A word of host memory as the host reads it. */
static uint32_t mem_word(Divo *t, uint64_t addr)
{
    uint8_t bytes[4];

    qtest_memread(t->qts, HUB_ALIAS(addr), bytes, 4);
    return ldl_be_p(bytes);
}

/*
 * The board keeps its consumer index in the host's packet buffer, dword
 * 0x14, and writes it after every word. Established by the shipped host
 * code, which reads it from there; the packet is the model's choice.
 */
static void test_consumer(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t status;

    divo_open(&t, obj, alloc);
    status = guest_alloc(alloc, STATUS_BYTES);
    qtest_memset(t.qts, HUB_ALIAS(status), 0xaa, STATUS_BYTES);
    ring_setup(&t);
    g_assert_cmphex(mem_word(&t, status + STATUS_CONSUMER), ==, 0xaaaaaaaa);
    mb_send(&t, 4, op_word(OP_BUFFER_BASE, dma_field(status)));
    g_assert_cmphex(mem_word(&t, status + STATUS_CONSUMER), ==, 4);
    /* The rest of the block is the host's. */
    g_assert_cmphex(mem_word(&t, status + 0x10), ==, 0xaaaaaaaa);
    g_assert_cmphex(entry_word(&t, 1, 0), ==, 0x01000000);
    g_assert_cmphex(entry_word(&t, 1, 1), ==, 4);
    mb_send(&t, 7, op_word(0x0a, 0x40));
    g_assert_cmphex(mem_word(&t, status + STATUS_CONSUMER), ==, 7);
    g_assert_cmphex(entry_word(&t, 2, 1), ==, 7);
    /* A half-sent word completes nothing. */
    wr(&t, MAILBOX + 9 * 0x10000, 0);
    g_assert_cmphex(mem_word(&t, status + STATUS_CONSUMER), ==, 7);
    /* The report of consumed packets moves it too, with no packet. */
    mb_send(&t, 8, op_word(OP_RING_CONSUMED, 1));
    g_assert_cmphex(mem_word(&t, status + STATUS_CONSUMER), ==, 8);
}

/*
 * A read of any width gets the type the firmware sends, the value of the
 * load's width in word 1 and the return code in word 2.
 */
static void test_standin_replies(void *obj, void *data, QGuestAllocator *alloc)
{
    static const unsigned ops[] = { OP_READ_BYTE, OP_READ_HALF, OP_READ_WORD };
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    /* Entry 0 is the consumer packet for the announcement itself. */
    for (unsigned i = 0; i < ARRAY_SIZE(ops); i++) {
        mb_send(&t, 1 + i, op_word(ops[i], 0x7e08004));
        g_assert_cmphex(entry_word(&t, 1 + 2 * i, 0), ==, 0x01000000);
        g_assert(entry_valid(&t, 2 + 2 * i));
        g_assert_cmphex(entry_word(&t, 2 + 2 * i, 0), ==, PKT_READ_REPLY);
        g_assert_cmphex(entry_word(&t, 2 + 2 * i, 1), ==, 0);
        g_assert_cmphex(entry_word(&t, 2 + 2 * i, 2), ==, 0);
        g_assert(!entry_valid(&t, 3 + 2 * i));
    }
}

/* An unaligned halfword or word read fails with code 14; a byte never does. */
static void test_standin_unaligned(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    static const struct {
        unsigned op;
        uint32_t addr;
        unsigned code;
    } reads[] = {
        { OP_READ_BYTE, 0x7e08001, 0 },
        { OP_READ_HALF, 0x7e08001, READ_UNALIGNED },
        { OP_READ_HALF, 0x7e08002, 0 },
        { OP_READ_WORD, 0x7e08001, READ_UNALIGNED },
        { OP_READ_WORD, 0x7e08002, READ_UNALIGNED },
        { OP_READ_WORD, 0x7e08004, 0 },
    };
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    for (unsigned i = 0; i < ARRAY_SIZE(reads); i++) {
        mb_send(&t, 1 + i, op_word(reads[i].op, reads[i].addr));
        g_assert_cmphex(entry_word(&t, 2 + 2 * i, 0), ==, PKT_READ_REPLY);
        g_assert_cmpuint(entry_word(&t, 2 + 2 * i, 2), ==, reads[i].code);
    }
}

/* Pipe 0's straps read set: bit 0 of 0x05000004, bit 7 of 0x07e08000. */
static void check_straps(void *obj, QGuestAllocator *alloc, bool input)
{
    static const struct {
        unsigned op;
        uint32_t addr;
        uint32_t input;
    } reads[] = {
        { OP_READ_BYTE, 0x5000004, 0x01 },
        { OP_READ_BYTE, 0x7e08000, 0x80 },
        { OP_READ_BYTE, 0x3e08000, 0x80 },
        { OP_READ_BYTE, 0x7e08004, 0 },
        { OP_READ_BYTE, 0x5000005, 0 },
        { OP_READ_HALF, 0x5000004, 0 },
        { OP_READ_WORD, 0x7e08000, 0 },
    };
    Divo t;
    uint32_t want;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    for (unsigned i = 0; i < ARRAY_SIZE(reads); i++) {
        mb_send(&t, 1 + i, op_word(reads[i].op, reads[i].addr));
        g_assert_cmphex(entry_word(&t, 2 + 2 * i, 0), ==, PKT_READ_REPLY);
        want = input ? reads[i].input : 0;
        g_assert_cmphex(entry_word(&t, 2 + 2 * i, 1), ==, want);
        g_assert_cmpuint(entry_word(&t, 2 + 2 * i, 2), ==, 0);
    }
}

static void test_straps_input(void *obj, void *data, QGuestAllocator *alloc)
{
    check_straps(obj, alloc, true);
}

static void test_straps_output(void *obj, void *data, QGuestAllocator *alloc)
{
    check_straps(obj, alloc, false);
}

/* Approximation: block sends and loads read their DMA and complete. */
static void test_standin_blocks(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t block;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    block = guest_alloc(alloc, 1024);
    qtest_memset(t.qts, HUB_ALIAS(block), 0xa5, 1024);

    /* Three command words at the block, scratch slot 2. Each command */
    /* has a consumer packet before its completion. */
    mb_send(&t, 1, op_word(OP_BLOCK_SEND, (3ULL << 51) | (2ULL << 49) |
                                          dma_field(block)));
    g_assert_cmphex(entry_word(&t, 2, 0), ==, 0x08000000);
    g_assert_cmphex(entry_word(&t, 2, 2), ==, 2);

    mb_send(&t, 2, op_word(OP_LOAD_FIRST, (1ULL << 49) | dma_field(block)));
    g_assert_cmphex(entry_word(&t, 4, 0), ==, 0x20000000);
    g_assert_cmphex(entry_word(&t, 4, 1), ==, 1);

    mb_send(&t, 3, op_word(OP_LOAD_AUDIO, (3ULL << 49) | dma_field(block)));
    g_assert_cmphex(entry_word(&t, 6, 0), ==, 0x40000000);
    g_assert_cmphex(entry_word(&t, 6, 1), ==, 3);
}

/* A word the stand-in does not know is consumed and gets no other packet. */
static void test_standin_unknown(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    mb_send(&t, 1, op_word(OP_UNKNOWN, 0));
    g_assert_cmphex(entry_word(&t, 1, 0), ==, 0x01000000);
    g_assert(!entry_valid(&t, 2));
}

/* The next entry follows the host's report; an unread entry is kept. */
static void test_ring_position(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    mb_send(&t, 1, op_word(OP_RING_CONSUMED, 9));
    /* The report is not itself acknowledged. */
    g_assert(!entry_valid(&t, 1));
    qtest_writel(t.qts, HUB_ALIAS(t.ring) + 11 * ENTRY + VALID, 1);
    mb_send(&t, 2, op_word(OP_READ_BYTE, 0));
    g_assert(entry_valid(&t, 10));
    g_assert_cmphex(entry_word(&t, 10, 0), ==, 0x01000000);
    /* A valid entry is not overwritten; the reply waits for the host. */
    g_assert_cmphex(entry_word(&t, 11, 0), ==, 0);
    g_assert(!entry_valid(&t, 12));
    qtest_writel(t.qts, HUB_ALIAS(t.ring) + 11 * ENTRY + VALID, 0);
    settle(&t);
    g_assert_cmphex(entry_word(&t, 11, 0), ==, PKT_READ_REPLY);
    g_assert(!entry_valid(&t, 12));

    /* The ring wraps after 64 entries; entry 0 still holds an old packet. */
    mb_send(&t, 5, op_word(OP_RING_CONSUMED, 62));
    mb_send(&t, 6, op_word(OP_READ_BYTE, 0));
    g_assert_cmphex(entry_word(&t, 63, 0), ==, 0x01000000);
    g_assert_cmphex(entry_word(&t, 63, 1), ==, 6);
    g_assert_cmphex(entry_word(&t, 0, 1), ==, 0);
}

/* A consumed report that trails the board's own packets must not rewind it. */
static void test_ring_late_report(void *obj, void *data,
                                  QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    mb_send(&t, 1, op_word(OP_READ_BYTE, 0));
    /* The host consumed entry 0 while entries 1 and 2 were already posted. */
    mb_send(&t, 2, op_word(OP_RING_CONSUMED, 0));
    mb_send(&t, 3, op_word(OP_READ_BYTE, 0));
    g_assert_cmphex(entry_word(&t, 3, 0), ==, 0x01000000);
    g_assert_cmphex(entry_word(&t, 3, 1), ==, 3);
    g_assert_cmphex(entry_word(&t, 4, 0), ==, PKT_READ_REPLY);
    /* The packets already there are not overwritten. */
    g_assert_cmphex(entry_word(&t, 1, 1), ==, 1);
    g_assert_cmphex(entry_word(&t, 2, 0), ==, PKT_READ_REPLY);
}

/* A full ring holds packets back, in order, until the host reads entries. */
static void test_ring_full(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    /* The announcement and 33 replies of two packets each are 67 packets. */
    for (unsigned i = 1; i <= 33; i++) {
        mb_send(&t, i % 32, op_word(OP_READ_BYTE, 0));
    }
    for (unsigned i = 0; i < RING_ENTRIES; i++) {
        g_assert(entry_valid(&t, i));
    }
    g_assert_cmphex(entry_word(&t, 0, 0), ==, 0x01000000);
    g_assert_cmphex(entry_word(&t, 1, 0), ==, 0x01000000);

    for (unsigned i = 0; i < 3; i++) {
        qtest_writel(t.qts, HUB_ALIAS(t.ring) + i * ENTRY + VALID, 0);
    }
    settle(&t);
    settle(&t);
    g_assert_cmphex(entry_word(&t, 0, 0), ==, PKT_READ_REPLY);
    g_assert_cmphex(entry_word(&t, 1, 0), ==, 0x01000000);
    g_assert_cmphex(entry_word(&t, 1, 1), ==, 1);
    g_assert_cmphex(entry_word(&t, 2, 0), ==, PKT_READ_REPLY);
    g_assert(entry_valid(&t, 2));
}

/* The announcement and 33 replies of two packets each overfill the ring. */
static void fill_ring(Divo *t)
{
    for (unsigned i = 1; i <= 33; i++) {
        mb_send(t, i % 32, op_word(OP_READ_BYTE, 0));
    }
}

/*
 * A host that never reads loses replies past the 128 the board holds: after
 * the ring's 64 packets and the 128 held, the rest were dropped.
 */
static void test_ring_held_limit(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    unsigned total = RING_ENTRIES;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    for (unsigned i = 1; i <= 97; i++) {
        mb_send(&t, i % 32, op_word(OP_READ_BYTE, 0));
    }
    for (unsigned round = 0; round < 6; round++) {
        unsigned n = 0;

        for (unsigned i = 0; i < RING_ENTRIES; i++) {
            qtest_writel(t.qts, HUB_ALIAS(t.ring) + i * ENTRY + VALID, 0);
        }
        settle(&t);
        settle(&t);
        for (unsigned i = 0; i < RING_ENTRIES; i++) {
            n += entry_valid(&t, i);
        }
        total += n;
    }
    g_assert_cmpuint(total, ==, RING_ENTRIES + 128);
}

/* Packets held for a full ring are not carried into a new ring. */
static void test_ring_held_reannounce(void *obj, void *data,
                                      QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    fill_ring(&t);
    ring_setup(&t);
    settle(&t);
    settle(&t);
    g_assert_cmphex(entry_word(&t, 0, 0), ==, 0x01000000);
    g_assert(!entry_valid(&t, 1));
}

/* The log of the machine so far; it is flushed after every message. */
static char *log_start(Divo *t, const char *name)
{
    g_autofree char *dir = g_path_get_dirname(sink_path);
    char *path = g_build_filename(dir, name, NULL);

    g_free(qtest_hmp(t->qts, "logfile %s", path));
    g_free(qtest_hmp(t->qts, "log guest_errors,unimp"));
    return path;
}

static char *log_read(const char *path)
{
    char *text = NULL;

    g_assert(g_file_get_contents(path, &text, NULL, NULL));
    return text;
}

/* Words sent with no time to answer them: replies queue up, 2 for each. */
static void flood(Divo *t, unsigned words)
{
    for (unsigned i = 0; i < words; i++) {
        wr(t, MAILBOX + (i % 32) * 0x10000,
           op_word(OP_READ_BYTE, 0) >> 32);
        wr(t, MAILBOX + (i % 32) * 0x10000 + 4, 0);
    }
}

/*
 * A reset drops the held packets and the board's note that its ring is full.
 * The only trace of that note is the log: a reply refused because 128 are
 * already waiting says why when the ring is full. Without it the board has no
 * ring, and the reply says only that 128 are waiting.
 */
static void test_ring_held_reset(void *obj, void *data, QGuestAllocator *alloc)
{
    static const char *full = "waiting for the host to read its full ring";
    Divo t;
    g_autofree char *before = NULL, *after = NULL, *text = NULL;

    divo_open(&t, obj, alloc);
    before = log_start(&t, "before.log");
    ring_setup(&t);
    fill_ring(&t);
    flood(&t, 80);
    text = log_read(before);
    g_assert_nonnull(strstr(text, "replies are already waiting"));
    g_assert_nonnull(strstr(text, full));
    g_free(g_steal_pointer(&text));

    /* The reset cleared the BAR and the command register. */
    qtest_system_reset(t.qts);
    qpci_device_enable(t.dev);
    t.dev->bars_mapped[0] = false;
    t.bar = qpci_iomap(t.dev, 0, NULL);
    after = log_start(&t, "after.log");
    flood(&t, 80);
    text = log_read(after);
    g_assert_nonnull(strstr(text, "replies are already waiting"));
    g_assert_null(strstr(text, full));
    g_free(g_steal_pointer(&text));
    unlink(before);
    unlink(after);

    /* No packet held for the old ring reaches a ring the host sets up now. */
    settle(&t);
    ring_setup(&t);
    settle(&t);
    settle(&t);
    g_assert_cmphex(entry_word(&t, 0, 0), ==, 0x01000000);
    g_assert(!entry_valid(&t, 1));
}

/* A halfword read is answered and logged: no caller of it was seen. */
static void test_half_read_logged(void *obj, void *data,
                                  QGuestAllocator *alloc)
{
    Divo t;
    g_autofree char *path = NULL, *text = NULL;

    divo_open(&t, obj, alloc);
    path = log_start(&t, "half.log");
    ring_setup(&t);
    mb_send(&t, 1, op_word(OP_READ_BYTE, 0x7e08004));
    text = log_read(path);
    g_assert_null(strstr(text, "halfword read"));
    g_free(g_steal_pointer(&text));
    mb_send(&t, 2, op_word(OP_READ_HALF, 0x7e08004));
    text = log_read(path);
    g_assert_nonnull(strstr(text, "halfword read at 0x3e08004"));
    g_assert_cmphex(entry_word(&t, 4, 0), ==, PKT_READ_REPLY);
    unlink(path);
}

/* A wider read that covers a strap byte is logged: its byte lane is unknown. */
static void test_strap_wide_logged(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    Divo t;
    g_autofree char *path = NULL, *text = NULL;

    divo_open(&t, obj, alloc);
    path = log_start(&t, "wide.log");
    ring_setup(&t);
    mb_send(&t, 1, op_word(OP_READ_WORD, 0x7e08000));
    text = log_read(path);
    g_assert_nonnull(strstr(text, "a read of 4 bytes at 0x3e08000 covers a "
                                  "strap byte"));
    g_assert_cmphex(entry_word(&t, 2, 1), ==, 0);
    unlink(path);
}

/* A host that zeroes its ring and announces it again gets entry 0 back. */
static void test_ring_reannounce(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    ring_setup(&t);
    for (unsigned i = 1; i <= 10; i++) {
        mb_send(&t, i, op_word(OP_READ_BYTE, 0));
    }
    g_assert(entry_valid(&t, 20));
    ring_setup(&t);
    /* The announcement's own consumer packet is the new ring's entry 0. */
    g_assert_cmphex(entry_word(&t, 0, 0), ==, 0x01000000);
    mb_send(&t, 11, op_word(OP_READ_BYTE, 0));
    g_assert_cmphex(entry_word(&t, 1, 0), ==, 0x01000000);
    g_assert_cmphex(entry_word(&t, 2, 0), ==, PKT_READ_REPLY);
    g_assert(!entry_valid(&t, 3));
}

/* No packet is sent before the host announces its ring. */
static void test_no_ring(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    mb_send(&t, 1, op_word(OP_READ_BYTE, 0));
    g_assert(!pin(&t));
}

static void test_flash_identity(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    /* Erased. */
    g_assert_cmphex(fl_rb(&t, 0), ==, 0xff);
    g_assert_cmphex(fl_rb(&t, 0x7ffff), ==, 0xff);
    fl_cmd(&t, 0x90);
    g_assert_cmphex(fl_rb(&t, 0), ==, 0x1f);
    g_assert_cmphex(fl_rb(&t, 1), ==, 0xa4);
    /* The halfword at host offset 0 sits at bus offset 2. */
    g_assert_cmphex(qpci_io_readw(t.dev, t.bar, FLASH + 2), ==, 0x1fa4);
    fl_wb(&t, 0, 0xf0);
    g_assert_cmphex(fl_rb(&t, 0), ==, 0xff);
}

static void test_flash_program_erase(void *obj, void *data,
                                     QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    /* One sector, 256 bytes in ascending order, then it reads back. */
    fl_cmd(&t, 0xa0);
    for (unsigned i = 0; i < 256; i++) {
        fl_wb(&t, 0x1100 + i, i ^ 0x5a);
    }
    for (unsigned i = 0; i < 256; i++) {
        g_assert_cmphex(fl_rb(&t, 0x1100 + i), ==, i ^ 0x5a);
    }
    /* The load ended with the sector: the next byte is not data. */
    fl_wb(&t, 0x1200, 0x11);
    g_assert_cmphex(fl_rb(&t, 0x1200), ==, 0xff);

    /* Sector erase of the written sector only. */
    fl_cmd(&t, 0xa0);
    for (unsigned i = 0; i < 256; i++) {
        fl_wb(&t, 0x1200 + i, 0x77);
    }
    fl_cmd(&t, 0x80);
    fl_wb(&t, 0x5555, 0xaa);
    fl_wb(&t, 0x2aaa, 0x55);
    fl_wb(&t, 0x1180, 0x30);
    g_assert_cmphex(fl_rb(&t, 0x1100), ==, 0xff);
    g_assert_cmphex(fl_rb(&t, 0x11ff), ==, 0xff);
    g_assert_cmphex(fl_rb(&t, 0x1200), ==, 0x77);

    /* One prefix erases further sectors until 0xf0 ends it. */
    fl_cmd(&t, 0xa0);
    for (unsigned i = 0; i < 256; i++) {
        fl_wb(&t, 0x2000 + i, 0x33);
    }
    fl_cmd(&t, 0xa0);
    for (unsigned i = 0; i < 256; i++) {
        fl_wb(&t, 0x2100 + i, 0x44);
    }
    fl_cmd(&t, 0x80);
    fl_wb(&t, 0x5555, 0xaa);
    fl_wb(&t, 0x2aaa, 0x55);
    fl_wb(&t, 0x2000, 0x30);
    fl_wb(&t, 0x2100, 0x30);
    g_assert_cmphex(fl_rb(&t, 0x2000), ==, 0xff);
    g_assert_cmphex(fl_rb(&t, 0x2100), ==, 0xff);
    g_assert_cmphex(fl_rb(&t, 0x1200), ==, 0x77);
    fl_wb(&t, 0, 0xf0);
    /* Instant completion is the model's choice; no source checks it. */
}

/* A write that is not part of a command changes nothing. */
static void test_flash_stray(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;

    divo_open(&t, obj, alloc);
    fl_wb(&t, 0x7034, 0x42);
    g_assert_cmphex(fl_rb(&t, 0x7034), ==, 0xff);
    fl_wb(&t, 0x5555, 0xaa);
    fl_wb(&t, 0x2aaa, 0x99);
    fl_wb(&t, 0x5555, 0x90);
    g_assert_cmphex(fl_rb(&t, 0), ==, 0xff);
}

/* An access the window cannot take as a word cycle is refused. */
static void test_narrow_mailbox(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t status;

    divo_open(&t, obj, alloc);
    status = guest_alloc(alloc, STATUS_BYTES);
    mb_send(&t, 0, op_word(OP_BUFFER_BASE, dma_field(status)));
    qpci_io_writeb(t.dev, t.bar, MAILBOX + 5 * 0x10000 + 3, 0xff);
    g_assert_cmphex(mem_word(&t, status + STATUS_CONSUMER), ==, 0);
}

/* Video out. The rhythm and the packet's time words are approximations. */
#define CTL_WIDTH           0
#define CTL_FIELD_LINES     1
#define CTL_ROW_DWORDS      2
#define CTL_FRAME_MODE      6
#define CTL_DMA             0x13
#define PAGE                0x4000
#define DESC_HEADER         0x50
#define PKT_DMA_DONE        0x8000
#define NTSC_FRAME_NS       33366666
#define PAL_FRAME_NS        40000000
#define NTSC_PAGES          43
#define PAL_PAGES           51

static uint64_t ctl_word(unsigned index, uint32_t val)
{
    return op_word(OP_CONTROL, ((uint64_t)index << 52) | val);
}

static uint64_t sink_get(Divo *t, const char *prop)
{
    QDict *r = qtest_qmp(t->qts, "{'execute':'qom-get','arguments':"
                         "{'path':'/machine/peripheral/rec',"
                         "'property':%s}}", prop);
    uint64_t v = qdict_get_int(r, "return");

    qobject_unref(r);
    return v;
}

static void sink_wait(Divo *t, uint64_t written)
{
    for (int i = 0; i < 2000 && sink_get(t, "written") < written; i++) {
        g_usleep(5000);
    }
    g_assert_cmpuint(sink_get(t, "written"), ==, written);
}

/* Fill the board's view: ring, status block and a frame format. */
static void video_setup_bpp(Divo *t, unsigned width, unsigned lines,
                            unsigned bpp, unsigned mode)
{
    uint64_t status = guest_alloc(t->alloc, STATUS_BYTES);

    /* The device outlives the test before it: stop whatever it was doing. */
    mb_send(t, 0, op_word(OP_DMA_ABORT, 0));
    ring_setup(t);
    mb_send(t, 1, op_word(OP_BUFFER_BASE, dma_field(status)));
    mb_send(t, 2, ctl_word(CTL_WIDTH, width));
    mb_send(t, 3, ctl_word(CTL_FIELD_LINES, lines));
    mb_send(t, 4, ctl_word(CTL_ROW_DWORDS, width * bpp / 32));
    mb_send(t, 5, ctl_word(CTL_FRAME_MODE, mode));
}

static void video_setup(Divo *t, unsigned width, unsigned lines)
{
    video_setup_bpp(t, width, lines, 16, 1);
}

/*
 * A buffer of the given pages, its bytes a function of the position, and a
 * descriptor that lists the pages. Returns the descriptor's address.
 */
static uint64_t make_buffer(Divo *t, unsigned pages, uint8_t seed)
{
    uint64_t desc = guest_alloc(t->alloc, DESC_HEADER + 8 * pages);
    uint64_t data = guest_alloc(t->alloc, pages * PAGE);
    g_autofree uint8_t *bytes = g_malloc(pages * PAGE);
    g_autofree uint8_t *list = g_malloc(8 * pages);

    /* The direct window reaches widget 8 at offset zero. */
    qtest_writel(t->qts, BRIDGE_DIRECT_MAP, 8u << 20);
    for (unsigned i = 0; i < pages * PAGE; i++) {
        bytes[i] = seed + i * 7 + (i >> 8);
    }
    qtest_memwrite(t->qts, HUB_ALIAS(data), bytes, pages * PAGE);
    for (unsigned i = 0; i < pages; i++) {
        /* Odd pages are 32-bit direct addresses, zero extended. */
        if (i & 1) {
            stq_be_p(list + 8 * i, 0x80000000ULL | (uint32_t)(data + i * PAGE));
        } else if (i % 4 == 0) {
            /*
             * A 64-bit address of a page above 2 GiB: its low word has bit 31
             * set. The copy the direct window would reach by mistake is wrong.
             */
            uint64_t high = 0x80000000ULL | (data + i * PAGE);

            qtest_memset(t->qts, HUB_ALIAS(data + i * PAGE), 0x5a, PAGE);
            qtest_memwrite(t->qts, HUB_ALIAS(high), bytes + i * PAGE, PAGE);
            stq_be_p(list + 8 * i, (1ULL << 63) | high);
        } else {
            stq_be_p(list + 8 * i, (1ULL << 63) | (data + i * PAGE));
        }
    }
    qtest_memwrite(t->qts, HUB_ALIAS(desc + DESC_HEADER), list, 8 * pages);
    return desc;
}

static uint64_t buffer_word(unsigned op, unsigned pages, uint64_t desc)
{
    return op_word(op, ((uint64_t)pages << 49) | dma_field(desc));
}

/* The ring entry of the first valid packet of a type, or -1. */
static int find_packet(Divo *t, uint32_t type)
{
    for (unsigned i = 0; i < RING_ENTRIES; i++) {
        if (entry_valid(t, i) && entry_word(t, i, 0) == type) {
            return i;
        }
    }
    return -1;
}

static unsigned count_packets(Divo *t, uint32_t type)
{
    unsigned n = 0;

    for (unsigned i = 0; i < RING_ENTRIES; i++) {
        n += entry_valid(t, i) && entry_word(t, i, 0) == type;
    }
    return n;
}

static void test_video_out_frame(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc;
    g_autofree char *file = NULL;
    const char *head = "YUV4MPEG2 W720 H486 F30000:1001 It A0:0 C422\n";
    size_t hlen = strlen(head), luma = 720 * 486;
    gsize len;
    const uint8_t *last;
    int at;
    uint64_t before;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "written");
    video_setup(&t, 720, 243);
    desc = make_buffer(&t, NTSC_PAGES, 0x11);
    /* The start comes in a command block, as the shipped library sends it. */
    {
        uint64_t block = guest_alloc(alloc, 16);
        uint8_t words[8];

        stq_be_p(words, ctl_word(CTL_DMA, 1));
        qtest_memwrite(t.qts, HUB_ALIAS(block), words, 8);
        mb_send(&t, 4, op_word(OP_BLOCK_SEND, (1ULL << 51) | dma_field(block)));
    }
    mb_send(&t, 5, buffer_word(OP_DMA_BUFFER0, NTSC_PAGES, desc));

    /* Nothing completes before a frame time, and one does at it. */
    qtest_clock_step(t.qts, NTSC_FRAME_NS - 3000000);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    qtest_clock_step(t.qts, 3000000);
    at = find_packet(&t, PKT_DMA_DONE);
    g_assert_cmpint(at, >=, 0);
    g_assert_cmphex(entry_word(&t, at, 1), ==, 0);
    g_assert_cmpuint(entry_word(&t, at, 2), ==, 0);
    g_assert_cmpuint(entry_word(&t, at, 3), >, 0);
    g_assert_cmpuint(entry_word(&t, at, 4), ==, 0);
    g_assert_cmpuint(entry_word(&t, at, 5), ==, 0);
    sink_wait(&t, before + 1);

    /* The file is the frame: planar, luma and then the two chroma planes. */
    g_assert(g_file_get_contents(sink_path, &file, &len, NULL));
    g_assert_cmpuint(len, ==, hlen + (before + 1) * (6 + 2 * luma));
    g_assert(!memcmp(file, head, hlen));
    last = (const uint8_t *)file + len - 6 - 2 * luma;
    g_assert(!memcmp(last, "FRAME\n", 6));
    for (unsigned i = 0; i < 720 * 486 / 2; i++) {
        uint8_t y0 = 0x11 + (4 * i + 1) * 7 + ((4 * i + 1) >> 8);
        uint8_t cb = 0x11 + (4 * i) * 7 + ((4 * i) >> 8);
        uint8_t cr = 0x11 + (4 * i + 2) * 7 + ((4 * i + 2) >> 8);
        uint8_t y1 = 0x11 + (4 * i + 3) * 7 + ((4 * i + 3) >> 8);
        const uint8_t *f = last + 6;

        g_assert_cmphex(f[2 * i], ==, y0);
        g_assert_cmphex(f[2 * i + 1], ==, y1);
        g_assert_cmphex(f[luma + i], ==, cb);
        g_assert_cmphex(f[luma + luma / 2 + i], ==, cr);
    }
}

/* Two buffers complete a frame time apart; a stop lets them finish. */
static void test_video_out_rhythm(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t d0, d1, before;
    int a, b;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "written");
    video_setup(&t, 720, 243);
    d0 = make_buffer(&t, NTSC_PAGES, 0x21);
    d1 = make_buffer(&t, NTSC_PAGES, 0x31);
    mb_send(&t, 4, ctl_word(CTL_DMA, 1));
    mb_send(&t, 5, buffer_word(OP_DMA_BUFFER0, NTSC_PAGES, d0));
    mb_send(&t, 6, buffer_word(OP_DMA_BUFFER1, NTSC_PAGES, d1));
    /* The stop comes at once, as for a one-frame transfer. */
    mb_send(&t, 7, ctl_word(CTL_DMA, 0));

    qtest_clock_step(t.qts, NTSC_FRAME_NS - 5000000);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    qtest_clock_step(t.qts, 5000000);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    a = find_packet(&t, PKT_DMA_DONE);
    g_assert_cmphex(entry_word(&t, a, 1), ==, 0);
    g_assert_cmpuint(entry_word(&t, a, 5), ==, 0);
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
    b = a + 1;
    while (!entry_valid(&t, b) || entry_word(&t, b, 0) != PKT_DMA_DONE) {
        b++;
    }
    g_assert_cmphex(entry_word(&t, b, 1), ==, 1);
    g_assert_cmpuint(entry_word(&t, b, 5), ==, 2);
    /* Nothing follows once both are done. */
    qtest_clock_step(t.qts, 3 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
    sink_wait(&t, before + 2);
}

/* The count goes up by 1 for a field, where a frame takes 2. */
static void test_video_out_field_count(void *obj, void *data,
                                       QGuestAllocator *alloc)
{
    Divo t;
    uint64_t d0, d1;
    int a, b;

    divo_open(&t, obj, alloc);
    video_setup_bpp(&t, 720, 243, 16, 4);
    d0 = make_buffer(&t, 22, 0x21);
    d1 = make_buffer(&t, 22, 0x31);
    mb_send(&t, 4, ctl_word(CTL_DMA, 1));
    mb_send(&t, 5, buffer_word(OP_DMA_BUFFER0, 22, d0));
    mb_send(&t, 6, buffer_word(OP_DMA_BUFFER1, 22, d1));
    mb_send(&t, 7, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, 2 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
    a = find_packet(&t, PKT_DMA_DONE);
    b = a + 1;
    while (!entry_valid(&t, b) || entry_word(&t, b, 0) != PKT_DMA_DONE) {
        b++;
    }
    g_assert_cmpuint(entry_word(&t, a, 5), ==, 0);
    g_assert_cmpuint(entry_word(&t, b, 5), ==, 1);
}

/* A 625-line format completes at 25 frames a second. */
static void test_video_out_pal(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc;

    divo_open(&t, obj, alloc);
    video_setup(&t, 720, 288);
    desc = make_buffer(&t, PAL_PAGES, 0x61);
    mb_send(&t, 4, ctl_word(CTL_DMA, 1));
    mb_send(&t, 5, buffer_word(OP_DMA_BUFFER0, PAL_PAGES, desc));
    mb_send(&t, 6, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, PAL_FRAME_NS - 5000000);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    qtest_clock_step(t.qts, 5000000);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
}

/* A buffer that is not a frame of the format completes and plays nothing. */
static void test_video_out_other_buffer(void *obj, void *data,
                                        QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc, before;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "frames");
    video_setup(&t, 720, 243);
    desc = make_buffer(&t, 2, 0x41);
    mb_send(&t, 4, ctl_word(CTL_DMA, 1));
    mb_send(&t, 5, buffer_word(OP_DMA_BUFFER0, 2, desc));
    mb_send(&t, 6, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, 2 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    g_assert_cmpuint(sink_get(&t, "frames"), ==, before);
}

/* An abort drops the queue and no completion follows. */
static void test_video_out_abort(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc;

    divo_open(&t, obj, alloc);
    video_setup(&t, 720, 243);
    desc = make_buffer(&t, NTSC_PAGES, 0x51);
    mb_send(&t, 4, ctl_word(CTL_DMA, 1));
    mb_send(&t, 5, buffer_word(OP_DMA_BUFFER0, NTSC_PAGES, desc));
    mb_send(&t, 6, op_word(OP_DMA_ABORT, 0));
    qtest_clock_step(t.qts, 2 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 0);
}

/* The last frame of the sink: the pointer to its planes, or NULL. */
static const uint8_t *sink_last(char **file, size_t luma_bytes)
{
    gsize len;

    g_assert(g_file_get_contents(sink_path, file, &len, NULL));
    return (const uint8_t *)*file + len - luma_bytes * 2;
}

static void play_one(Divo *t, uint64_t desc, unsigned pages)
{
    mb_send(t, 6, ctl_word(CTL_DMA, 1));
    mb_send(t, 7, buffer_word(OP_DMA_BUFFER0, pages, desc));
    mb_send(t, 8, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t->qts, 2 * NTSC_FRAME_NS);
}

/*
 * Rows of 3 or 4 bytes a pixel are R, G, B (then alpha, ignored), converted
 * to limited-range BT.601 4:2:2 with the pair's chroma averaged. The
 * packing is chosen by the row length, the model's approximation.
 */
static void check_rgb(void *obj, QGuestAllocator *alloc, unsigned bytes,
                      unsigned pages)
{
    Divo t;
    uint64_t desc, before;
    g_autofree char *file = NULL;
    size_t luma = 720 * 486;
    const uint8_t *f;
    const uint8_t seed = 0x31;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "written");
    video_setup_bpp(&t, 720, 243, bytes * 8, 1);
    desc = make_buffer(&t, pages, seed);
    play_one(&t, desc, pages);
    sink_wait(&t, before + 1);
    f = sink_last(&file, luma);
    for (unsigned y = 0; y < 486; y++) {
        for (unsigned x = 0; x < 720; x += 2) {
            double cb = 0, cr = 0;

            for (unsigned k = 0; k < 2; k++) {
                unsigned o = y * 720 * bytes + (x + k) * bytes;
                double r = (uint8_t)(seed + (o + 0) * 7 + ((o + 0) >> 8));
                double g = (uint8_t)(seed + (o + 1) * 7 + ((o + 1) >> 8));
                double b = (uint8_t)(seed + (o + 2) * 7 + ((o + 2) >> 8));

                g_assert_cmpuint(f[y * 720 + x + k], ==,
                                 lround(16 + (65.481 * r + 128.553 * g +
                                              24.966 * b) / 255));
                cb += 128 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255;
                cr += 128 + (112.0 * r - 93.786 * g - 18.214 * b) / 255;
            }
            g_assert_cmpuint(f[luma + (y * 720 + x) / 2], ==, lround(cb / 2));
            g_assert_cmpuint(f[luma + luma / 2 + (y * 720 + x) / 2], ==,
                             lround(cr / 2));
        }
    }
}

static void test_video_out_rgb24(void *obj, void *data, QGuestAllocator *alloc)
{
    check_rgb(obj, alloc, 3, 65);
}

static void test_video_out_rgba32(void *obj, void *data,
                                  QGuestAllocator *alloc)
{
    check_rgb(obj, alloc, 4, 86);
}

/*
 * Capture type 4 sends one field of lines, not two: the buffer is accepted
 * and, being not the sink's frame size, counted and dropped there.
 */
static void test_video_out_field(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc, frames, dropped;

    divo_open(&t, obj, alloc);
    /* The sink drops a field whose format differs from the last frame. */
    video_setup(&t, 720, 243);
    desc = make_buffer(&t, NTSC_PAGES, 0x15);
    play_one(&t, desc, NTSC_PAGES);
    for (int i = 0; i < 2000 && sink_get(&t, "frames") == 0; i++) {
        g_usleep(5000);
    }
    g_assert_cmpuint(sink_get(&t, "frames"), >, 0);
    frames = sink_get(&t, "frames");
    dropped = sink_get(&t, "dropped");
    video_setup_bpp(&t, 720, 243, 16, 4);
    desc = make_buffer(&t, 22, 0x71);
    play_one(&t, desc, 22);
    for (int i = 0; i < 2000 && sink_get(&t, "dropped") == dropped; i++) {
        g_usleep(5000);
    }
    g_assert_cmpuint(sink_get(&t, "frames"), ==, frames + 1);
    g_assert_cmpuint(sink_get(&t, "dropped"), ==, dropped + 1);
}

/* A row length no packing has completes the buffer and plays nothing. */
static void test_video_out_odd_row(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc, before;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "frames");
    video_setup_bpp(&t, 720, 243, 20, 1);
    desc = make_buffer(&t, 54, 0x41);
    play_one(&t, desc, 54);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    g_assert_cmpuint(sink_get(&t, "frames"), ==, before);
}

/* A buffer queued before the start word plays once the stream starts. */
static void test_video_out_queue_first(void *obj, void *data,
                                       QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc;

    divo_open(&t, obj, alloc);
    video_setup(&t, 720, 243);
    desc = make_buffer(&t, NTSC_PAGES, 0x15);
    mb_send(&t, 4, buffer_word(OP_DMA_BUFFER0, NTSC_PAGES, desc));
    qtest_clock_step(t.qts, 2 * NTSC_FRAME_NS);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    mb_send(&t, 5, ctl_word(CTL_DMA, 1));
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
}

/*
 * Video in, on the input pipe. The packings' byte layouts are the guide's
 * (the page's table); the picture, the packing chosen by the row length and
 * the made-up time code are the model's approximations.
 */
#define CTL_TIMING          3
#define CTL_COMPRESSION     4
#define CTL_DOMINANCE       7
#define CTL_RASTER          0x17
#define PKT_CAPTURE_FAILED  0x80000000u
#define SENTINEL            0xa5

typedef struct {
    char comp;
    unsigned bits, pad;
} Slot;

typedef struct {
    const char *name;
    unsigned group_px, group_dw, repeat_px, nslots;
    Slot slots[4];
} Packing;

static const Packing PK_4_8 = {
    "4_8", 4, 1, 1, 1, { { 'a', 8, 0 } }
};
static const Packing PK_R242_8 = {
    "R242_8", 2, 1, 2, 4,
    { { 'b', 8, 0 }, { 'a', 8, 0 }, { 'r', 8, 0 }, { 'c', 8, 0 } }
};
static const Packing PK_R242_10 = {
    "R242_10", 8, 5, 2, 4,
    { { 'b', 10, 0 }, { 'a', 10, 0 }, { 'r', 10, 0 }, { 'c', 10, 0 } }
};
static const Packing PK_R242_10_L = {
    "R242_10_in_16_L", 2, 2, 2, 4,
    { { 'b', 10, 6 }, { 'a', 10, 6 }, { 'r', 10, 6 }, { 'c', 10, 6 } }
};

/* One sample of the picture: a, c are Y of pixel x, x + 1; b, r are Cb, Cr. */
static unsigned sample(char comp, unsigned x, unsigned k, unsigned field)
{
    switch (comp) {
    case 'a':
        return 16 + (x * 7 + k * 3 + field * 100) % 220;
    case 'c':
        return 16 + ((x + 1) * 7 + k * 3 + field * 100) % 220;
    case 'b':
        return 16 + (x / 2 * 5 + k + field * 40) % 225;
    default:
        return 16 + (x / 2 * 3 + k * 2 + field * 60) % 225;
    }
}

/* One row of a packing, built as a string of bits, most significant first. */
static void expect_row(const Packing *p, uint8_t *row, unsigned width,
                       unsigned k, unsigned field)
{
    GString *bits = g_string_new("");

    for (unsigned x = 0; x < width; x += p->repeat_px) {
        for (unsigned i = 0; i < p->nslots; i++) {
            const Slot *sl = &p->slots[i];
            unsigned v = sample(sl->comp, x, k, field);

            v = (v << (sl->bits - 8)) | (v >> (16 - sl->bits));
            for (int b = sl->bits - 1; b >= 0; b--) {
                g_string_append_c(bits, '0' + ((v >> b) & 1));
            }
            for (int b = sl->bits - 1; b >= (int)(sl->bits - sl->pad); b--) {
                g_string_append_c(bits, '0' + ((v >> b) & 1));
            }
        }
    }
    g_assert_cmpuint(bits->len % 8, ==, 0);
    memset(row, 0, bits->len / 8);
    for (unsigned i = 0; i < bits->len; i++) {
        row[i / 8] |= (bits->str[i] - '0') << (7 - i % 8);
    }
    g_string_free(bits, true);
}

/* A buffer of pages holding the sentinel, listed as a capture descriptor. */
static uint64_t make_capture_buffer(Divo *t, unsigned pages, uint64_t *data)
{
    uint64_t desc = guest_alloc(t->alloc, DESC_HEADER + 8 * pages);
    g_autofree uint8_t *list = g_malloc(8 * pages);

    *data = guest_alloc(t->alloc, pages * PAGE);
    qtest_writel(t->qts, BRIDGE_DIRECT_MAP, 8u << 20);
    qtest_memset(t->qts, HUB_ALIAS(*data), SENTINEL, pages * PAGE);
    for (unsigned i = 0; i < pages; i++) {
        /* Odd pages are 32-bit direct addresses, as for playout. */
        if (i & 1) {
            stq_be_p(list + 8 * i,
                     0x80000000ULL | (uint32_t)(*data + i * PAGE));
        } else {
            stq_be_p(list + 8 * i, (1ULL << 63) | (*data + i * PAGE));
        }
    }
    qtest_memwrite(t->qts, HUB_ALIAS(desc + DESC_HEADER), list, 8 * pages);
    return desc;
}

static void capture_setup(Divo *t, unsigned standard, unsigned dominance,
                          unsigned width, unsigned lines, unsigned dwords,
                          unsigned type)
{
    uint64_t status = guest_alloc(t->alloc, STATUS_BYTES);

    t->status = status;
    mb_send(t, 0, op_word(OP_DMA_ABORT, 0));
    ring_setup(t);
    mb_send(t, 1, op_word(OP_BUFFER_BASE, dma_field(status)));
    mb_send(t, 2, ctl_word(CTL_WIDTH, width));
    mb_send(t, 3, ctl_word(CTL_FIELD_LINES, lines));
    mb_send(t, 4, ctl_word(CTL_ROW_DWORDS, dwords));
    mb_send(t, 5, ctl_word(CTL_TIMING, standard));
    mb_send(t, 6, ctl_word(CTL_DOMINANCE, dominance));
    mb_send(t, 7, ctl_word(CTL_FRAME_MODE, type));
}

static void capture_start(Divo *t)
{
    mb_send(t, 8, ctl_word(CTL_DMA, 1));
}

static void capture_queue(Divo *t, unsigned slot, unsigned pages,
                          uint64_t desc)
{
    mb_send(t, 9 + slot, buffer_word(slot ? OP_DMA_BUFFER1 : OP_DMA_BUFFER0,
                                     pages, desc));
}

static void read_buffer(Divo *t, uint64_t data, uint8_t *buf, size_t len)
{
    qtest_memread(t->qts, HUB_ALIAS(data), buf, len);
}

/* The k-th completion entry of the ring, or -1. */
static int nth_packet(Divo *t, uint32_t type, unsigned n)
{
    for (unsigned i = 0; i < RING_ENTRIES; i++) {
        if (entry_valid(t, i) && entry_word(t, i, 0) == type && !n--) {
            return i;
        }
    }
    return -1;
}

/* The words of a completion that are the same for every capture. */
static void check_completion(Divo *t, int at, unsigned slot, uint64_t count,
                             unsigned bytes, unsigned standard)
{
    g_assert_cmpint(at, >=, 0);
    g_assert_cmphex(entry_word(t, at, 0), ==, PKT_DMA_DONE);
    g_assert_cmpuint(entry_word(t, at, 1), ==, slot);
    g_assert_cmpuint(entry_word(t, at, 4), ==, count >> 32);
    g_assert_cmpuint(entry_word(t, at, 5), ==, (uint32_t)count);
    g_assert_cmpuint(entry_word(t, at, 6), ==, bytes);
    /* The made-up VITC is valid on the first field only. */
    g_assert_cmpuint(entry_word(t, at, 7), ==, 1);
    g_assert_cmpuint(entry_word(t, at, 8), ==, 0);
    g_assert_cmphex(entry_word(t, at, 13), ==, standard ? 0x204 : 0x102);
    for (unsigned w = 16; w < 23; w++) {
        g_assert_cmpuint(entry_word(t, at, w), ==, 0);
    }
    g_assert_cmpuint(entry_word(t, at, 23), ==, 0);
}

/*
 * A frame holds the two fields on alternate rows; the page's table says which
 * rows the first field (an even count) takes: 525-line with dominance 0 and
 * 625-line with dominance 1 the odd ones.
 */
static void check_frame(void *obj, QGuestAllocator *alloc, unsigned standard,
                        unsigned dominance)
{
    Divo t;
    const unsigned lines = standard ? 288 : 243;
    const unsigned pages = standard ? PAL_PAGES : NTSC_PAGES;
    const unsigned row = 1440;
    const int64_t frame_ns = standard ? PAL_FRAME_NS : NTSC_FRAME_NS;
    const bool first_odd = standard == dominance;
    g_autofree uint8_t *got = g_malloc(2 * lines * row);
    g_autofree uint8_t *want = g_malloc(row);
    uint64_t desc, data;

    divo_open(&t, obj, alloc);
    capture_setup(&t, standard, dominance, 720, lines, 360, 1);
    desc = make_capture_buffer(&t, pages, &data);
    capture_start(&t);
    capture_queue(&t, 0, pages, desc);
    /* The mailbox words' own replies have raised the line. */
    ack(&t);
    qtest_clock_step(t.qts, frame_ns - 3000000);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    g_assert(!pin(&t));
    qtest_clock_step(t.qts, 3000000);
    check_completion(&t, find_packet(&t, PKT_DMA_DONE), 0, 0,
                     2 * lines * row, standard);
    g_assert(pin(&t));
    ack(&t);
    g_assert(!pin(&t));

    read_buffer(&t, data, got, 2 * lines * row);
    for (unsigned r = 0; r < 2 * lines; r++) {
        /* Field 0 is the first in time, field 1 the second. */
        unsigned field = (r & 1) == first_odd ? 0 : 1;

        expect_row(&PK_R242_8, want, 720, r / 2, field);
        g_assert_cmpmem(got + r * row, row, want, row);
    }
    /*
     * By hand: the first line of the first field is Y 16, 23, 30, 37 with
     * chroma 16, 21 and 16, 19; the second field's is 116, 123, 130, 137
     * with chroma 56, 61 and 76, 79.
     */
    {
        static const uint8_t f0[] = { 0x10, 0x10, 0x10, 0x17,
                                      0x15, 0x1e, 0x13, 0x25 };
        static const uint8_t f1[] = { 0x38, 0x74, 0x4c, 0x7b,
                                      0x3d, 0x82, 0x4f, 0x89 };

        g_assert_cmpmem(got + (first_odd ? row : 0), 8, f0, 8);
        g_assert_cmpmem(got + (first_odd ? 0 : row), 8, f1, 8);
    }
}

static void test_capture_frame_525(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    check_frame(obj, alloc, 0, 0);
}

static void test_capture_frame_525_dom1(void *obj, void *data,
                                        QGuestAllocator *alloc)
{
    check_frame(obj, alloc, 0, 1);
}

static void test_capture_frame_625(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    check_frame(obj, alloc, 1, 0);
}

static void test_capture_frame_625_dom1(void *obj, void *data,
                                        QGuestAllocator *alloc)
{
    check_frame(obj, alloc, 1, 1);
}

/* One field a buffer: consecutive rows, the field alternating, a field time. */
static void test_capture_fields(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    const unsigned row = 1440, bytes = 243 * row, pages = 22;
    uint64_t d[2], buf[2];
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 360, 4);
    d[0] = make_capture_buffer(&t, pages, &buf[0]);
    d[1] = make_capture_buffer(&t, pages, &buf[1]);
    capture_start(&t);
    capture_queue(&t, 0, pages, d[0]);
    capture_queue(&t, 1, pages, d[1]);
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, NTSC_FRAME_NS / 2 - 3000000);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    qtest_clock_step(t.qts, 3000000);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    qtest_clock_step(t.qts, NTSC_FRAME_NS / 2);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
    check_completion(&t, nth_packet(&t, PKT_DMA_DONE, 0), 0, 0, bytes, 0);
    check_completion(&t, nth_packet(&t, PKT_DMA_DONE, 1), 1, 1, bytes, 0);
    for (unsigned b = 0; b < 2; b++) {
        read_buffer(&t, buf[b], got, bytes);
        for (unsigned k = 0; k < 243; k++) {
            expect_row(&PK_R242_8, want, 720, k, b);
            g_assert_cmpmem(got + k * row, row, want, row);
        }
    }
    /* Nothing follows the stop once both are done. */
    qtest_clock_step(t.qts, 3 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
}

/* Each packing the model writes, one field of 525-line video. */
static void check_packing(void *obj, QGuestAllocator *alloc, const Packing *p,
                          const uint8_t *first, size_t nfirst)
{
    Divo t;
    const unsigned dwords = 720 / p->group_px * p->group_dw;
    const unsigned row = dwords * 4, bytes = 243 * row;
    const unsigned pages = (bytes + PAGE - 1) / PAGE;
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);
    uint64_t desc, buf;

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, dwords, 4);
    desc = make_capture_buffer(&t, pages, &buf);
    capture_start(&t);
    capture_queue(&t, 0, pages, desc);
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    check_completion(&t, find_packet(&t, PKT_DMA_DONE), 0, 0, bytes, 0);
    read_buffer(&t, buf, got, bytes);
    g_assert_cmpmem(got, nfirst, first, nfirst);
    for (unsigned k = 0; k < 243; k++) {
        expect_row(p, want, 720, k, 0);
        g_assert_cmpmem(got + k * row, row, want, row);
    }
    /* The buffer ends after its last row; the page's tail is not touched. */
    g_assert_cmpuint(pages * PAGE, >, bytes);
    read_buffer(&t, buf + bytes, want, 1);
    g_assert_cmphex(want[0], ==, SENTINEL);
}

static void test_capture_r242_8(void *obj, void *data, QGuestAllocator *alloc)
{
    static const uint8_t first[] = { 0x10, 0x10, 0x10, 0x17,
                                     0x15, 0x1e, 0x13, 0x25 };

    check_packing(obj, alloc, &PK_R242_8, first, sizeof(first));
}

static void test_capture_4_8(void *obj, void *data, QGuestAllocator *alloc)
{
    static const uint8_t first[] = { 0x10, 0x17, 0x1e, 0x25 };

    check_packing(obj, alloc, &PK_4_8, first, sizeof(first));
}

/* Cb, Y0, Cr, Y1 of 0x10, 0x10, 0x10, 0x17 as 10 bits, packed edge to edge. */
static void test_capture_r242_10(void *obj, void *data, QGuestAllocator *alloc)
{
    static const uint8_t first[] = { 0x10, 0x04, 0x01, 0x00, 0x5c };

    check_packing(obj, alloc, &PK_R242_10, first, sizeof(first));
}

/* The same samples, each in 16 bits with its top six bits repeated below. */
static void test_capture_r242_10_l(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    static const uint8_t first[] = { 0x10, 0x04, 0x10, 0x04,
                                     0x10, 0x04, 0x17, 0x05 };

    check_packing(obj, alloc, &PK_R242_10_L, first, sizeof(first));
}

/* A capture the model cannot write fails and leaves the buffer alone. */
typedef struct {
    unsigned standard, dominance, type, width, dwords, compression, raster;
    unsigned pages;
    const char *why;
} Refusal;

static void check_refused(void *obj, QGuestAllocator *alloc, const Refusal *r)
{
    Divo t;
    g_autofree char *path = NULL, *text = NULL;
    g_autofree uint8_t *got = g_malloc(r->pages * PAGE);
    uint64_t desc, buf;
    int at;

    divo_open(&t, obj, alloc);
    path = log_start(&t, "capture-refused.log");
    capture_setup(&t, r->standard, r->dominance, r->width, 243, r->dwords,
                  r->type);
    mb_send(&t, 8, ctl_word(CTL_COMPRESSION, r->compression));
    mb_send(&t, 9, ctl_word(CTL_RASTER, r->raster));
    desc = make_capture_buffer(&t, r->pages, &buf);
    mb_send(&t, 10, ctl_word(CTL_DMA, 1));
    mb_send(&t, 11, buffer_word(OP_DMA_BUFFER0, r->pages, desc));
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    at = find_packet(&t, PKT_CAPTURE_FAILED);
    g_assert_cmpint(at, >=, 0);
    g_assert_cmpuint(entry_word(&t, at, 1), ==, 0);
    g_assert_cmpuint(entry_word(&t, at, 6), ==, 0);
    g_assert_cmpuint(entry_word(&t, at, 7), ==, 0);
    g_assert_cmpuint(entry_word(&t, at, 8), ==, 0);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    read_buffer(&t, buf, got, r->pages * PAGE);
    for (unsigned i = 0; i < r->pages * PAGE; i++) {
        g_assert_cmphex(got[i], ==, SENTINEL);
    }
    text = log_read(path);
    g_assert_nonnull(strstr(text, r->why));
    unlink(path);
}

/* The refusals start from a good field capture and change one thing. */
#define GOOD_FIELD { 0, 0, 4, 720, 360, 0, 0, 22, NULL }

/* A 64-bit pixel: the library refuses those packings and no layout is known. */
static void test_capture_refused_64(void *obj, void *data,
                                    QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.dwords = 1440;
    r.pages = 86;
    r.why = "has no packing the model writes";
    check_refused(obj, alloc, &r);
}

/*
 * 24 bits a pixel is 444_8: bytes R, G, B (guide figure C-11), the model's
 * YCbCr picture converted back by the inverse of the playout matrix, which is
 * solved here from the forward matrix rather than copied from the model.
 */
static void rgb_from_ycc(uint8_t *px, int y, int cb, int cr)
{
    static const double fwd[3][3] = {
        { 65.481, 128.553, 24.966 },
        { -37.797, -74.203, 112.0 },
        { 112.0, -93.786, -18.214 },
    };
    double det = 0, inv[3][3];
    double v[3] = { y - 16, cb - 128, cr - 128 };

    for (int i = 0; i < 3; i++) {
        det += fwd[0][i] * (fwd[1][(i + 1) % 3] * fwd[2][(i + 2) % 3] -
                            fwd[1][(i + 2) % 3] * fwd[2][(i + 1) % 3]);
    }
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            inv[j][i] = (fwd[(i + 1) % 3][(j + 1) % 3] *
                         fwd[(i + 2) % 3][(j + 2) % 3] -
                         fwd[(i + 1) % 3][(j + 2) % 3] *
                         fwd[(i + 2) % 3][(j + 1) % 3]) / det;
        }
    }
    for (int c = 0; c < 3; c++) {
        double d = 255 * (inv[c][0] * v[0] + inv[c][1] * v[1] +
                          inv[c][2] * v[2]);

        px[c] = d < 0 ? 0 : d > 255 ? 255 : lround(d);
    }
}

static void expect_rgb_row(uint8_t *row, unsigned width, unsigned k)
{
    for (unsigned x = 0; x < width; x++) {
        rgb_from_ycc(row + x * 3, sample('a', x, k, 0), sample('b', x, k, 0),
                     sample('r', x, k, 0));
    }
}

static void test_capture_444_8(void *obj, void *data, QGuestAllocator *alloc)
{
    /*
     * Pixels 0 to 3, worked by hand. R and B clamp to 0 here, so only the
     * whole-buffer check below can tell R from B.
     */
    static const uint8_t first[] = { 0x00, 0x87, 0x00, 0x00, 0x8f, 0x00,
                                     0x00, 0x93, 0x00, 0x00, 0x9b, 0x00 };
    Divo t;
    const unsigned row = 540 * 4, bytes = 243 * row;
    const unsigned pages = (bytes + PAGE - 1) / PAGE;
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);
    uint64_t desc, buf;

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 540, 4);
    desc = make_capture_buffer(&t, pages, &buf);
    capture_start(&t);
    capture_queue(&t, 0, pages, desc);
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    check_completion(&t, find_packet(&t, PKT_DMA_DONE), 0, 0, bytes, 0);
    read_buffer(&t, buf, got, bytes);
    g_assert_cmpmem(got, sizeof(first), first, sizeof(first));
    for (unsigned k = 0; k < 243; k++) {
        expect_rgb_row(want, 720, k);
        for (unsigned i = 0; i < row; i++) {
            g_assert_cmpint(abs(got[k * row + i] - want[i]), <=, 1);
        }
    }
}

static void test_capture_refused_rice(void *obj, void *data,
                                      QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.compression = 1;
    r.why = "a compressed or raster capture is not modelled";
    check_refused(obj, alloc, &r);
}

static void test_capture_refused_raster(void *obj, void *data,
                                        QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.raster = 1;
    r.why = "a compressed or raster capture is not modelled";
    check_refused(obj, alloc, &r);
}

/* A page count that does not match the controls fails the capture. */
static void test_capture_refused_pages(void *obj, void *data,
                                       QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.pages = 30;
    r.why = "a buffer of 30 pages for a capture of 349920 bytes";
    check_refused(obj, alloc, &r);
}

/* The standard word is 0 for 525-line and 1 for 625-line. */
static void test_capture_refused_standard(void *obj, void *data,
                                          QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.standard = 2;
    r.why = "video standard 2 is neither 525-line nor 625-line";
    check_refused(obj, alloc, &r);
}

/* The firmware's transfer start takes only a frame or a field. */
static void test_capture_refused_type(void *obj, void *data,
                                      QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.type = 2;
    r.why = "capture type 2 is neither a frame nor a field";
    check_refused(obj, alloc, &r);
}

/* The dominance word is 0 or 1. */
static void test_capture_refused_dominance(void *obj, void *data,
                                           QGuestAllocator *alloc)
{
    Refusal r = GOOD_FIELD;

    r.dominance = 2;
    r.why = "field dominance 2 is neither 0 nor 1";
    check_refused(obj, alloc, &r);
}

/* An abort ends the capture before it fills a buffer; a stop lets it finish. */
static void test_capture_stop(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    const unsigned pages = 22;
    uint64_t d0, b0, d1, b1;
    uint8_t byte;

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 360, 4);
    d0 = make_capture_buffer(&t, pages, &b0);
    capture_start(&t);
    capture_queue(&t, 0, pages, d0);
    mb_send(&t, 12, op_word(OP_DMA_ABORT, 0));
    qtest_clock_step(t.qts, 4 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 0);
    read_buffer(&t, b0, &byte, 1);
    g_assert_cmphex(byte, ==, SENTINEL);

    /* The stream restarts, the queued buffer is filled, the stop ends it. */
    capture_start(&t);
    capture_queue(&t, 0, pages, d0);
    mb_send(&t, 13, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    read_buffer(&t, b0, &byte, 1);
    g_assert_cmphex(byte, !=, SENTINEL);

    /* After the stop a queued buffer is not filled. */
    d1 = make_capture_buffer(&t, pages, &b1);
    capture_queue(&t, 1, pages, d1);
    qtest_clock_step(t.qts, 4 * NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    read_buffer(&t, b1, &byte, 1);
    g_assert_cmphex(byte, ==, SENTINEL);
}

/*
 * A completion held for its reply delay crosses a migration whole. The
 * completion fills words up to 23, so the tag in word 13 would come back 0
 * if the held packets were narrower than a ring entry.
 */
static void test_capture_migrate(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t, d;
    g_autofree char *dir = g_dir_make_tmp("sgi-divo-mig-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    g_autofree char *args = g_strdup_printf(
        "-M none %s -device sgi-xio-test-target,id=hub-ram,size=16M "
        "-device sgi-xio-test-target,id=hub-ram-high,size=16M "
        "-device sgi-video-file-sink,id=rec,path=%s/dest.y4m "
        "-device sgi-divo-linc,addr=02.0,out-sink=rec,pipe=0 "
        "-incoming defer", QPCI_SGI_BRIDGE_HEAD, dir);
    QTestState *to;
    uint64_t desc, buf;
    int64_t now;

    divo_open(&t, obj, alloc);
    capture_setup(&t, 1, 0, 720, 288, 360, 4);
    desc = make_capture_buffer(&t, 26, &buf);
    capture_start(&t);
    capture_queue(&t, 0, 26, desc);
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    /* Past the field time, short of the 100 us the reply waits. */
    qtest_clock_step(t.qts, PAL_FRAME_NS / 2 - 2000000 + 20000);
    g_assert_cmpint(find_packet(&t, PKT_DMA_DONE), ==, -1);
    /* The field tick has run: it stamps the clock into the status block. */
    g_assert_cmpuint(mem_word(&t, t.status + 4), !=, 0);

    now = qtest_clock_step(t.qts, 1);
    to = qtest_init(args);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(t.qts, uri);
    sgi_migrate_resume(to);
    qtest_sysbus_mmio_map(to, "/machine/peripheral/hub-ram", 0,
                          HUB_ALIAS(TRANSFER_RAM));
    qtest_sysbus_mmio_map(to, "/machine/peripheral/hub-ram-high", 0,
                          HUB_ALIAS(HIGH_RAM));
    d = t;
    d.qts = to;
    /* The destination's clock starts at 0, behind the held timer's expiry. */
    qtest_clock_step(to, now + 1000000);
    check_completion(&d, find_packet(&d, PKT_DMA_DONE), 0, 0, 288 * 1440, 1);
    qtest_quit(to);
    /* The later tests share this machine, which the migration stopped. */
    qtest_qmp_assert_success(t.qts, "{'execute':'cont'}");
    g_remove(sock);
    g_rmdir(dir);
}

/*
 * A linked source supplies the picture. The fixture is three 720 by 486
 * frames of 4:2:2 with a different pattern in each, written by the test.
 */
#define SRC_W               720
#define SRC_H               486
#define SRC_FRAMES          3
/* Past a tick's reply delay, short of the next tick. */
#define MARGIN_NS           1000000

static unsigned src_luma(unsigned n, unsigned x, unsigned r)
{
    return 16 + (x * 3 + r * 5 + n * 50) % 200;
}

static unsigned src_cb(unsigned n, unsigned x, unsigned r)
{
    return 16 + (x / 2 * 7 + r * 2 + n * 30) % 200;
}

static unsigned src_cr(unsigned n, unsigned x, unsigned r)
{
    return 16 + (x / 2 * 11 + r * 3 + n * 70) % 200;
}

static void write_source(const char *path)
{
    GString *file = g_string_new("YUV4MPEG2 W720 H486 F30000:1001 Ip C422\n");

    for (unsigned n = 0; n < SRC_FRAMES; n++) {
        g_string_append(file, "FRAME\n");
        for (unsigned r = 0; r < SRC_H; r++) {
            for (unsigned x = 0; x < SRC_W; x++) {
                g_string_append_c(file, src_luma(n, x, r));
            }
        }
        for (unsigned r = 0; r < SRC_H; r++) {
            for (unsigned x = 0; x < SRC_W; x += 2) {
                g_string_append_c(file, src_cb(n, x, r));
            }
        }
        for (unsigned r = 0; r < SRC_H; r++) {
            for (unsigned x = 0; x < SRC_W; x += 2) {
                g_string_append_c(file, src_cr(n, x, r));
            }
        }
    }
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    g_string_free(file, true);
}

/* Row r of frame n as R242_8 (Cb, Y, Cr, Y), or as 444_8 (R, G, B). */
static void src_row(uint8_t *row, bool rgb, unsigned n, unsigned r)
{
    for (unsigned x = 0; x < SRC_W; x += 2) {
        if (rgb) {
            for (unsigned k = 0; k < 2; k++) {
                rgb_from_ycc(row + (x + k) * 3, src_luma(n, x + k, r),
                             src_cb(n, x, r), src_cr(n, x, r));
            }
        } else {
            row[x * 2] = src_cb(n, x, r);
            row[x * 2 + 1] = src_luma(n, x, r);
            row[x * 2 + 2] = src_cr(n, x, r);
            row[x * 2 + 3] = src_luma(n, x + 1, r);
        }
    }
}

/* A frame buffer's worth of the source, then a stop once it is queued. */
static void test_source_frames(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    const unsigned row = 1440, bytes = SRC_H * row, pages = NTSC_PAGES;
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);
    uint64_t d[2], buf[2];

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 360, 1);
    d[0] = make_capture_buffer(&t, pages, &buf[0]);
    d[1] = make_capture_buffer(&t, pages, &buf[1]);
    capture_start(&t);
    capture_queue(&t, 0, pages, d[0]);
    capture_queue(&t, 1, pages, d[1]);
    qtest_clock_step(t.qts, 2 * NTSC_FRAME_NS + MARGIN_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
    for (unsigned b = 0; b < 2; b++) {
        read_buffer(&t, buf[b], got, bytes);
        for (unsigned r = 0; r < SRC_H; r++) {
            src_row(want, false, b, r);
            g_assert_cmpmem(got + r * row, row, want, row);
        }
    }

    /* The third frame is the file's last; a fourth has no source. */
    d[0] = make_capture_buffer(&t, pages, &buf[0]);
    capture_queue(&t, 0, pages, d[0]);
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 3);
    read_buffer(&t, buf[0], got, bytes);
    src_row(want, false, 2, SRC_H - 1);
    g_assert_cmpmem(got + (SRC_H - 1) * row, row, want, row);
    d[1] = make_capture_buffer(&t, pages, &buf[1]);
    capture_queue(&t, 1, pages, d[1]);
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_CAPTURE_FAILED), ==, 1);
    read_buffer(&t, buf[1], got, 1);
    g_assert_cmphex(got[0], ==, SENTINEL);

    /* A new stream starts at the file's first frame again. */
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, 2 * NTSC_FRAME_NS + MARGIN_NS);
    capture_start(&t);
    d[0] = make_capture_buffer(&t, pages, &buf[0]);
    capture_queue(&t, 0, pages, d[0]);
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    read_buffer(&t, buf[0], got, bytes);
    src_row(want, false, 0, 100);
    g_assert_cmpmem(got + 100 * row, row, want, row);
}

/*
 * A field takes every other row of the frame, the rows the page's rule gives
 * its count, and the two fields of a pair share one frame.
 */
static void test_source_fields(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    const unsigned row = 1440, bytes = 243 * row, pages = 22;
    /* 525-line video with dominance 0: the first field takes the odd rows. */
    const bool first_odd = true;
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);
    uint64_t d[2], buf[2];

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 360, 4);
    d[0] = make_capture_buffer(&t, pages, &buf[0]);
    d[1] = make_capture_buffer(&t, pages, &buf[1]);
    capture_start(&t);
    capture_queue(&t, 0, pages, d[0]);
    capture_queue(&t, 1, pages, d[1]);
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 2);
    for (unsigned b = 0; b < 2; b++) {
        bool odd = first_odd ^ b;

        read_buffer(&t, buf[b], got, bytes);
        for (unsigned k = 0; k < 243; k++) {
            src_row(want, false, 0, 2 * k + odd);
            g_assert_cmpmem(got + k * row, row, want, row);
        }
    }
    /* The next pair is the file's second frame. */
    d[0] = make_capture_buffer(&t, pages, &buf[0]);
    capture_queue(&t, 0, pages, d[0]);
    qtest_clock_step(t.qts, NTSC_FRAME_NS / 2);
    read_buffer(&t, buf[0], got, bytes);
    src_row(want, false, 1, 2 * 242 + first_odd);
    g_assert_cmpmem(got + 242 * row, row, want, row);
}

/*
 * A migration between the two fields of a pair keeps the source's place: the
 * second field is still the first one's frame, not the next.
 */
static void test_source_migrate(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t, d;
    const unsigned row = 1440, bytes = 243 * row, pages = 22;
    g_autofree char *dir = g_dir_make_tmp("sgi-divo-mig-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    g_autofree char *indir = g_path_get_dirname(sink_path);
    g_autofree char *in = g_build_filename(indir, "in.y4m", NULL);
    g_autofree char *args = g_strdup_printf(
        "-M none %s -device sgi-xio-test-target,id=hub-ram,size=16M "
        "-device sgi-xio-test-target,id=hub-ram-high,size=16M "
        "-device sgi-video-file-sink,id=rec,path=%s/dest.y4m "
        "-device sgi-video-file-source,id=src,path=%s,lockstep=on "
        "-device sgi-divo-linc,addr=02.0,out-sink=rec,pipe=0,in-source=src "
        "-incoming defer", QPCI_SGI_BRIDGE_HEAD, dir, in);
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);
    QTestState *to;
    uint64_t d0, d1, b0, b1;
    int64_t now;

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 360, 4);
    d0 = make_capture_buffer(&t, pages, &b0);
    d1 = make_capture_buffer(&t, pages, &b1);
    capture_start(&t);
    capture_queue(&t, 0, pages, d0);
    capture_queue(&t, 1, pages, d1);
    /* The first field is in its buffer; the second is due. */
    qtest_clock_step(t.qts, NTSC_FRAME_NS / 2 + MARGIN_NS);
    read_buffer(&t, b0, got, 1);
    g_assert_cmphex(got[0], !=, SENTINEL);

    now = qtest_clock_step(t.qts, 1);
    to = qtest_init(args);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(t.qts, uri);
    sgi_migrate_resume(to);
    qtest_sysbus_mmio_map(to, "/machine/peripheral/hub-ram", 0,
                          HUB_ALIAS(TRANSFER_RAM));
    qtest_sysbus_mmio_map(to, "/machine/peripheral/hub-ram-high", 0,
                          HUB_ALIAS(HIGH_RAM));
    d = t;
    d.qts = to;
    qtest_clock_step(to, now + NTSC_FRAME_NS / 2);
    read_buffer(&d, b1, got, bytes);
    for (unsigned k = 0; k < 243; k++) {
        /* Dominance 0, 525 lines: the second field takes the even rows. */
        src_row(want, false, 0, 2 * k);
        g_assert_cmpmem(got + k * row, row, want, row);
    }
    qtest_quit(to);
    qtest_qmp_assert_success(t.qts, "{'execute':'cont'}");
    g_remove(sock);
    g_rmdir(dir);
}

/* 24 bits a pixel is the source's colour, converted as the ramp's is. */
static void test_source_444_8(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    const unsigned row = 540 * 4, bytes = SRC_H * row;
    const unsigned pages = (bytes + PAGE - 1) / PAGE;
    g_autofree uint8_t *got = g_malloc(bytes);
    g_autofree uint8_t *want = g_malloc(row);
    uint64_t desc, buf;

    divo_open(&t, obj, alloc);
    capture_setup(&t, 0, 0, 720, 243, 540, 1);
    desc = make_capture_buffer(&t, pages, &buf);
    capture_start(&t);
    capture_queue(&t, 0, pages, desc);
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, NTSC_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    read_buffer(&t, buf, got, bytes);
    for (unsigned r = 0; r < SRC_H; r++) {
        src_row(want, true, 0, r);
        for (unsigned i = 0; i < 720 * 3; i++) {
            g_assert_cmpint(abs(got[r * row + i] - want[i]), <=, 1);
        }
    }
}

/* A source of another raster than the capture asks for fails the capture. */
static void test_source_raster(void *obj, void *data, QGuestAllocator *alloc)
{
    Divo t;
    g_autofree char *path = NULL, *text = NULL;
    uint64_t desc, buf;
    uint8_t byte;

    divo_open(&t, obj, alloc);
    path = log_start(&t, "source-raster.log");
    capture_setup(&t, 1, 0, 720, 288, 360, 1);
    desc = make_capture_buffer(&t, PAL_PAGES, &buf);
    capture_start(&t);
    capture_queue(&t, 0, PAL_PAGES, desc);
    mb_send(&t, 12, ctl_word(CTL_DMA, 0));
    qtest_clock_step(t.qts, PAL_FRAME_NS);
    g_assert_cmpuint(count_packets(&t, PKT_CAPTURE_FAILED), ==, 1);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 0);
    read_buffer(&t, buf, &byte, 1);
    g_assert_cmphex(byte, ==, SENTINEL);
    text = log_read(path);
    g_assert_nonnull(strstr(text, "the in-source is 720 by 486, not the "
                                  "720 by 576"));
    unlink(path);
}

/*
 * Without a capture-type word the input pipe's reset value, 4, captures one
 * field (the field's bytes in word 6); the output pipe's, 1, wants a frame
 * and does not play a field.
 */
static void test_reset_type_input(void *obj, void *data,
                                  QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc, buf, before;
    int at;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "frames");
    mb_send(&t, 0, op_word(OP_DMA_ABORT, 0));
    ring_setup(&t);
    mb_send(&t, 2, ctl_word(CTL_WIDTH, 720));
    mb_send(&t, 3, ctl_word(CTL_FIELD_LINES, 243));
    mb_send(&t, 4, ctl_word(CTL_ROW_DWORDS, 360));
    desc = make_capture_buffer(&t, 22, &buf);
    play_one(&t, desc, 22);
    at = find_packet(&t, PKT_DMA_DONE);
    g_assert_cmpint(at, >=, 0);
    g_assert_cmpuint(entry_word(&t, at, 6), ==, 243 * 1440);
    /* Pipe 0 captures: nothing is played to its sink. */
    g_assert_cmpuint(sink_get(&t, "frames"), ==, before);
}

/* Output pipe: the capture type resets to 1, a frame. */
static void test_reset_type_output(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    Divo t;
    uint64_t desc, before;

    divo_open(&t, obj, alloc);
    before = sink_get(&t, "frames");
    mb_send(&t, 0, op_word(OP_DMA_ABORT, 0));
    ring_setup(&t);
    mb_send(&t, 2, ctl_word(CTL_WIDTH, 720));
    mb_send(&t, 3, ctl_word(CTL_FIELD_LINES, 243));
    mb_send(&t, 4, ctl_word(CTL_ROW_DWORDS, 360));
    desc = make_buffer(&t, 22, 0x15);
    play_one(&t, desc, 22);
    g_assert_cmpuint(count_packets(&t, PKT_DMA_DONE), ==, 1);
    g_assert_cmpuint(sink_get(&t, "frames"), ==, before);
}

static void divo_register_nodes(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-divo-XXXXXX", NULL);
    g_autofree char *before = NULL;
    g_autofree char *src_path = NULL;
    /* The playout tests sit on pipe 1; pipe 0 is the input pipe. */
    QOSGraphEdgeOptions opts = {
        .extra_device_opts = "addr=02.0,out-sink=rec,pipe=1",
    };
    QOSGraphEdgeOptions in_opts = {
        .extra_device_opts = "addr=02.0,out-sink=rec,pipe=0",
    };
    QOSGraphEdgeOptions src_opts = {
        .extra_device_opts = "addr=02.0,out-sink=rec,pipe=0,in-source=src",
    };

    g_assert(dir);
    sink_path = g_build_filename(dir, "out.y4m", NULL);
    before = g_strdup_printf("-device sgi-xio-test-target,id=hub-ram,size=16M "
                             "-device sgi-xio-test-target,id=hub-ram-high,"
                             "size=16M "
                             "-device sgi-video-file-sink,id=rec,path=%s",
                             sink_path);
    opts.before_cmd_line = g_strdup(before);
    src_path = g_build_filename(dir, "in.y4m", NULL);
    write_source(src_path);
    /* lockstep, so a frame is always there when the board asks for one. */
    src_opts.before_cmd_line = g_strdup_printf(
        "%s -device sgi-video-file-source,id=src,path=%s,lockstep=on",
        before, src_path);
    in_opts.before_cmd_line = g_steal_pointer(&before);

    add_qpci_address(&opts,
                     &(QPCIAddress) { .devfn = QPCI_DEVFN(LINC_SLOT, 0) });
    add_qpci_address(&in_opts,
                     &(QPCIAddress) { .devfn = QPCI_DEVFN(LINC_SLOT, 0) });
    add_qpci_address(&src_opts,
                     &(QPCIAddress) { .devfn = QPCI_DEVFN(LINC_SLOT, 0) });

    qos_node_create_driver("sgi-divo-linc", divo_create);
    qos_node_consumes("sgi-divo-linc", "sgi-pci-bus", &opts);
    qos_node_produces("sgi-divo-linc", "pci-device");
    qos_node_create_driver_named("sgi-divo-linc-in", "sgi-divo-linc",
                                 divo_create);
    qos_node_consumes("sgi-divo-linc-in", "sgi-pci-bus", &in_opts);
    qos_node_produces("sgi-divo-linc-in", "pci-device");
    qos_node_create_driver_named("sgi-divo-linc-src", "sgi-divo-linc",
                                 divo_create);
    qos_node_consumes("sgi-divo-linc-src", "sgi-pci-bus", &src_opts);
    qos_node_produces("sgi-divo-linc-src", "pci-device");

    qos_add_test("identity", "sgi-divo-linc", test_identity, NULL);
    qos_add_test("config", "sgi-divo-linc", test_config, NULL);
    qos_add_test("storage", "sgi-divo-linc", test_storage, NULL);
    qos_add_test("special-words", "sgi-divo-linc", test_special_words, NULL);
    qos_add_test("interrupt", "sgi-divo-linc", test_interrupt, NULL);
    qos_add_test("consumer", "sgi-divo-linc", test_consumer, NULL);
    qos_add_test("standin-replies", "sgi-divo-linc", test_standin_replies,
                 NULL);
    qos_add_test("standin-unaligned", "sgi-divo-linc", test_standin_unaligned,
                 NULL);
    qos_add_test("standin-blocks", "sgi-divo-linc", test_standin_blocks,
                 NULL);
    qos_add_test("standin-unknown", "sgi-divo-linc", test_standin_unknown,
                 NULL);
    qos_add_test("ring-position", "sgi-divo-linc", test_ring_position, NULL);
    qos_add_test("ring-late-report", "sgi-divo-linc", test_ring_late_report,
                 NULL);
    qos_add_test("ring-full", "sgi-divo-linc", test_ring_full, NULL);
    qos_add_test("ring-held-limit", "sgi-divo-linc", test_ring_held_limit,
                 NULL);
    qos_add_test("ring-held-reannounce", "sgi-divo-linc",
                 test_ring_held_reannounce, NULL);
    qos_add_test("ring-held-reset", "sgi-divo-linc", test_ring_held_reset,
                 NULL);
    qos_add_test("half-read-logged", "sgi-divo-linc", test_half_read_logged,
                 NULL);
    qos_add_test("strap-wide-logged", "sgi-divo-linc",
                 test_strap_wide_logged, NULL);
    qos_add_test("ring-reannounce", "sgi-divo-linc", test_ring_reannounce,
                 NULL);
    qos_add_test("no-ring", "sgi-divo-linc", test_no_ring, NULL);
    qos_add_test("flash-identity", "sgi-divo-linc", test_flash_identity,
                 NULL);
    qos_add_test("flash-program-erase", "sgi-divo-linc",
                 test_flash_program_erase, NULL);
    qos_add_test("flash-stray", "sgi-divo-linc", test_flash_stray, NULL);
    qos_add_test("narrow-mailbox", "sgi-divo-linc", test_narrow_mailbox,
                 NULL);
    qos_add_test("video-out-frame", "sgi-divo-linc", test_video_out_frame,
                 NULL);
    qos_add_test("video-out-rhythm", "sgi-divo-linc", test_video_out_rhythm,
                 NULL);
    qos_add_test("video-out-rgb24", "sgi-divo-linc", test_video_out_rgb24,
                 NULL);
    qos_add_test("video-out-rgba32", "sgi-divo-linc", test_video_out_rgba32,
                 NULL);
    qos_add_test("video-out-field", "sgi-divo-linc", test_video_out_field,
                 NULL);
    qos_add_test("video-out-odd-row", "sgi-divo-linc", test_video_out_odd_row,
                 NULL);
    qos_add_test("video-out-queue-first", "sgi-divo-linc",
                 test_video_out_queue_first, NULL);
    qos_add_test("video-out-field-count", "sgi-divo-linc",
                 test_video_out_field_count, NULL);
    qos_add_test("video-out-pal", "sgi-divo-linc", test_video_out_pal, NULL);
    qos_add_test("video-out-other-buffer", "sgi-divo-linc",
                 test_video_out_other_buffer, NULL);
    qos_add_test("video-out-abort", "sgi-divo-linc", test_video_out_abort,
                 NULL);
    qos_add_test("reset-type-output", "sgi-divo-linc", test_reset_type_output,
                 NULL);
    qos_add_test("reset-type-input", "sgi-divo-linc-in", test_reset_type_input,
                 NULL);
    qos_add_test("capture-frame-525", "sgi-divo-linc-in",
                 test_capture_frame_525, NULL);
    qos_add_test("capture-frame-525-dom1", "sgi-divo-linc-in",
                 test_capture_frame_525_dom1, NULL);
    qos_add_test("capture-frame-625", "sgi-divo-linc-in",
                 test_capture_frame_625, NULL);
    qos_add_test("capture-frame-625-dom1", "sgi-divo-linc-in",
                 test_capture_frame_625_dom1, NULL);
    qos_add_test("capture-fields", "sgi-divo-linc-in", test_capture_fields,
                 NULL);
    qos_add_test("capture-4-8", "sgi-divo-linc-in", test_capture_4_8, NULL);
    qos_add_test("capture-r242-8", "sgi-divo-linc-in", test_capture_r242_8,
                 NULL);
    qos_add_test("capture-r242-10", "sgi-divo-linc-in", test_capture_r242_10,
                 NULL);
    qos_add_test("capture-r242-10-l", "sgi-divo-linc-in",
                 test_capture_r242_10_l, NULL);
    qos_add_test("capture-refused-64", "sgi-divo-linc-in",
                 test_capture_refused_64, NULL);
    qos_add_test("capture-444-8", "sgi-divo-linc-in", test_capture_444_8,
                 NULL);
    qos_add_test("capture-refused-rice", "sgi-divo-linc-in",
                 test_capture_refused_rice, NULL);
    qos_add_test("capture-refused-raster", "sgi-divo-linc-in",
                 test_capture_refused_raster, NULL);
    qos_add_test("capture-refused-pages", "sgi-divo-linc-in",
                 test_capture_refused_pages, NULL);
    qos_add_test("capture-refused-standard", "sgi-divo-linc-in",
                 test_capture_refused_standard, NULL);
    qos_add_test("capture-refused-type", "sgi-divo-linc-in",
                 test_capture_refused_type, NULL);
    qos_add_test("capture-refused-dominance", "sgi-divo-linc-in",
                 test_capture_refused_dominance, NULL);
    qos_add_test("capture-stop", "sgi-divo-linc-in", test_capture_stop, NULL);
    qos_add_test("capture-migrate", "sgi-divo-linc-in", test_capture_migrate,
                 NULL);
    qos_add_test("source-frames", "sgi-divo-linc-src", test_source_frames,
                 NULL);
    qos_add_test("source-fields", "sgi-divo-linc-src", test_source_fields,
                 NULL);
    qos_add_test("source-migrate", "sgi-divo-linc-src", test_source_migrate,
                 NULL);
    qos_add_test("source-444-8", "sgi-divo-linc-src", test_source_444_8, NULL);
    qos_add_test("source-raster", "sgi-divo-linc-src", test_source_raster,
                 NULL);
    qos_add_test("straps-output", "sgi-divo-linc", test_straps_output, NULL);
    qos_add_test("straps-input", "sgi-divo-linc-in", test_straps_input, NULL);
}

libqos_init(divo_register_nodes);
