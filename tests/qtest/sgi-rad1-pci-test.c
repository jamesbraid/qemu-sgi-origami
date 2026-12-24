/*
 * Register-contract tests for the SGI PCI Digital Audio Board (RAD board 13)
 * on a Bridge test head.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * The "none" machine holds one Bridge and a block of transfer memory; no
 * machine places the card here. tests/qtest/sn1-rad1-pci-test.c covers the
 * machines that do.
 *
 * Offsets, values and channel types are restated from rad1-audio.rst rather
 * than shared with the device, so the test pins the contract independently of
 * the implementation. Where a fact is unknown the model makes a stated choice;
 * those checks name the choice.
 *
 * The cases cover the PCI identity (revision 0xd0, class 0, no interrupt
 * pin), BAR0 sizing, the board-13 start-up stores, the absence of the analog
 * interface, the UST counter and its control word, the one-shot and
 * continuous status DMA, the position-field encoding, the bus-master gate,
 * reset and migration.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqos/libqos-malloc.h"
#include "libqos/pci.h"
#include "libqos/pci-sgi-bridge.h"
#include "libqtest.h"
#include "hw/pci/pci_regs.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"

#define RAD_VENDOR          0x10a9
#define RAD_DEVICE          0x0005
#define BOARD13_REVISION    0xd0
#define BOARD12_REVISION    0xc0
#define BAR0_SIZE           0x2000

/* BAR0 registers. */
#define REG_POS_FIRST       0x04
#define REG_POS_LAST        0x2c
#define REG_UST             0x30
#define REG_UST_CONTROL     0x40
#define REG_ADAT_IN_EN      0x44
#define REG_AES_IN_EN       0x48
#define REG_4C              0x4c
#define REG_ADAT_OUT_EN     0x50
#define REG_AES_OUT_EN      0x54
#define REG_58              0x58
#define REG_STATUS_CTRL     0x5c
#define REG_70              0x70
#define REG_74              0x74
#define REG_78              0x78
#define REG_7C              0x7c
#define REG_80              0x80
#define REG_84              0x84
#define REG_88              0x88
#define REG_8C              0x8c
#define REG_90              0x90
#define REG_A0              0xa0
#define REG_A4              0xa4
#define REG_A8              0xa8
#define REG_AC              0xac
#define REG_B0              0xb0
#define REG_B4              0xb4
#define REG_B8              0xb8
#define REG_BC              0xbc
#define REG_STATUS_LIMIT    0x504
#define REG_STATUS_LO       0x500
#define REG_STATUS_HI       0x528
#define REG_SUBCODE_LAST    0x1218

/* A channel's descriptor set A, enable register and bit, tag and positions. */
typedef struct {
    const char *name;
    unsigned tag;
    unsigned a_lo, a_hi, a_ctrl;
    unsigned b_lo, b_hi, b_ctrl;
    unsigned enable_reg, enable_bit;
    unsigned pos_a, pos_b;
    unsigned slot_ptr;
    unsigned frame_bytes;
} Chan;

static const Chan AES_IN = {
    "AES3 input", 2, 0x4c8, 0x50c, 0x4cc, 0x418, 0x41c, 0x420,
    REG_AES_IN_EN, 1, 0x0c, 0x10, 0x08, 8,
};
static const Chan AES_OUT = {
    "AES3 output", 3, 0x4f0, 0x520, 0x4f4, 0x424, 0x428, 0x42c,
    REG_AES_OUT_EN, 1, 0x24, 0x28, 0x30, 8,
};
static const Chan ADAT_OUT = {
    "ADAT output", 5, 0x4e8, 0x51c, 0x4ec, 0x43c, 0x440, 0x444,
    REG_ADAT_OUT_EN, 1, 0x1c, 0x20, 0x28, 32,
};
static const Chan AES_SUB = {
    "AES3 input subcode", 6, 0x4e0, 0x518, 0x4e4, 0x448, 0x44c, 0x450,
    REG_AES_IN_EN, 4, 0x10, 0x10, 0x20, 256,
};
static const Chan ADAT_SUB = {
    "ADAT input subcode", 7, 0x4d8, 0x514, 0x4dc, 0x454, 0x458, 0x45c,
    REG_ADAT_IN_EN, 4, 0x08, 0x08, 0x18, 128,
};

/* The analog channels the board does not have: types 0 and 1. */
static const Chan ANALOG_IN = {
    "analog input", 0, 0x4d0, 0x510, 0x4d4, 0x400, 0x404, 0x408,
    REG_4C, 1, 0x14, 0x18, 0x10, 8,
};
static const Chan ANALOG_OUT = {
    "analog output", 1, 0x4f8, 0x524, 0x4fc, 0x40c, 0x410, 0x414,
    REG_58, 1, 0x2c, 0x18, 0x38, 8,
};

/* Status slots: 0x80 bytes; +0x7c bit 31 is "complete". */
#define SLOT_BYTES          0x80
#define SLOT_MIRROR         0x40
#define SLOT_FLAGS          0x78
#define SLOT_DONE           0x7c
#define DONE_BIT            0x80000000u
#define AES_NO_INPUT        0x00080000u
#define STATUS_ONESHOT      0x40001u
#define STATUS_STOP         0x1fffcu
/* Interval 250 us of 33 MHz clocks: IRIX's 250, as the driver encodes it. */
#define STATUS_CONT_250     0x480efu
#define STATUS_INTERVAL_NS  250030
#define SLOT_SENTINEL       0xa5

/* A 44.1 kHz frame is 22675.7 ns; positions below use whole-frame spans. */
#define MS(n)               ((int64_t)(n) * 1000000)

typedef struct {
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev;
    QPCIBar bar;
    uint64_t barsize;
} Rad;

static QGuestAllocator alloc;

static void rad_attach(Rad *r, QTestState *qts)
{
    r->qts = qts;
    r->bus = qpci_init_sgi_bridge(qts, &alloc);
    r->dev = qpci_device_find(r->bus, QPCI_DEVFN(2, 0));
    g_assert_nonnull(r->dev);
}

static void rad_enable(Rad *r)
{
    r->bar = qpci_iomap(r->dev, 0, &r->barsize);
    qpci_device_enable(r->dev);
}

static Rad rad_boot_with(const char *type, const char *extra)
{
    Rad r = { 0 };

    qpci_sgi_bridge_alloc_init(&alloc, 0);
    rad_attach(&r, qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                               "-device %s,id=rad,addr=2 %s", type, extra));
    rad_enable(&r);
    return r;
}

static Rad rad_boot(void)
{
    return rad_boot_with("sgi-rad1-pci", "");
}

static void rad_quit(Rad *r)
{
    g_free(r->dev);
    qpci_free_sgi_bridge(r->bus);
    qtest_quit(r->qts);
    alloc_destroy(&alloc);
}

static uint32_t rd(Rad *r, unsigned off)
{
    return qpci_io_readl(r->dev, r->bar, off);
}

static void wr(Rad *r, unsigned off, uint32_t val)
{
    qpci_io_writel(r->dev, r->bar, off, val);
}

static uint32_t word(const uint8_t *slot, unsigned off)
{
    return ldl_le_p(slot + off);
}

static void slot_read(Rad *r, uint64_t at, uint8_t *slot)
{
    qtest_memread(r->qts, at, slot, SLOT_BYTES);
}

/* A field of the 14-bit position encoding. */
static uint32_t field(uint32_t reg, unsigned shift)
{
    return (reg >> shift) & 0x3fff;
}

/*
 * The one-shot status transfer, as the driver issues it: limit -4, the slot
 * address (low then high half), then 0x40001.
 */
static void status_oneshot(Rad *r, uint64_t slot_addr)
{
    wr(r, REG_STATUS_LIMIT, 0xfffffffc);
    wr(r, REG_STATUS_LO, (uint32_t)slot_addr);
    wr(r, REG_STATUS_HI, slot_addr >> 32);
    wr(r, REG_STATUS_CTRL, STATUS_ONESHOT);
}

/*
 * Start a channel as the driver does: sets A and B identical, then the
 * enable bit. The control word is (tag << 3) plus the negated length in
 * 128-byte units, shifted left 7.
 */
static void chan_start(Rad *r, const Chan *c, uint64_t ring, unsigned bytes)
{
    uint32_t ctrl = (c->tag << 3) + ((0u - bytes / 128) << 7);

    wr(r, c->a_lo, (uint32_t)ring);
    wr(r, c->a_hi, ring >> 32);
    wr(r, c->a_ctrl, ctrl);
    wr(r, c->b_lo, (uint32_t)ring);
    wr(r, c->b_hi, ring >> 32);
    wr(r, c->b_ctrl, ctrl);
    wr(r, c->enable_reg, rd(r, c->enable_reg) | c->enable_bit);
}

static void chan_stop(Rad *r, const Chan *c)
{
    wr(r, c->enable_reg, rd(r, c->enable_reg) & ~c->enable_bit);
}

static void test_config_identity(void)
{
    Rad r = rad_boot();
    QPCIDevice *d = r.dev;

    g_assert_cmphex(qpci_config_readl(d, PCI_VENDOR_ID), ==, 0x000510a9);
    g_assert_cmphex(qpci_config_readw(d, PCI_VENDOR_ID), ==, RAD_VENDOR);
    g_assert_cmphex(qpci_config_readw(d, PCI_DEVICE_ID), ==, RAD_DEVICE);
    /* Class and revision dword: class 0, revision 0xd0 (board 13.0). */
    g_assert_cmphex(qpci_config_readl(d, PCI_CLASS_REVISION), ==,
                    BOARD13_REVISION);
    g_assert_cmphex(qpci_config_readb(d, PCI_REVISION_ID) >> 4, ==, 13);
    g_assert_cmphex(qpci_config_readb(d, PCI_REVISION_ID) & 0xf, ==, 0);
    g_assert_cmphex(qpci_config_readb(d, PCI_REVISION_ID), !=,
                    BOARD12_REVISION);
    g_assert_cmphex(qpci_config_readb(d, PCI_HEADER_TYPE), ==, 0);
    /* Subsystem 0000:0000, as the one measured RAD (approximation). */
    g_assert_cmphex(qpci_config_readw(d, PCI_SUBSYSTEM_VENDOR_ID), ==, 0);
    g_assert_cmphex(qpci_config_readw(d, PCI_SUBSYSTEM_ID), ==, 0);
    /* The driver registers no interrupt: no pin, so nothing routes. */
    g_assert_cmphex(qpci_config_readb(d, PCI_INTERRUPT_PIN), ==, 0);
    /*
     * Board-13 Status is not measured: this is the model's borrowed Octane
     * value, so the test pins the model choice, not a board read.
     */
    g_assert_cmphex(qpci_config_readw(d, PCI_STATUS), ==, 0x0480);
    rad_quit(&r);
}

static void test_bar0(void)
{
    Rad r = rad_boot();
    QPCIDevice *d = r.dev;
    uint32_t bar = qpci_config_readl(d, PCI_BASE_ADDRESS_0);

    /* One 32-bit non-prefetchable memory BAR, 0x2000 bytes (approximation). */
    g_assert_cmphex(r.barsize, ==, BAR0_SIZE);
    g_assert_cmphex(bar & 0xf, ==, 0);
    qpci_config_writel(d, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(d, PCI_BASE_ADDRESS_0), ==, 0xffffe000);
    qpci_config_writel(d, PCI_BASE_ADDRESS_0, bar);
    /* No other BAR and no expansion ROM. */
    for (unsigned i = 1; i < 6; i++) {
        qpci_config_writel(d, PCI_BASE_ADDRESS_0 + 4 * i, 0xffffffff);
        g_assert_cmphex(qpci_config_readl(d, PCI_BASE_ADDRESS_0 + 4 * i), ==,
                        0);
    }
    qpci_config_writel(d, PCI_ROM_ADDRESS, 0xfffff800);
    g_assert_cmphex(qpci_config_readl(d, PCI_ROM_ADDRESS), ==, 0);

    /* The driver maps 0x2000 bytes: the last documented word and past it. */
    wr(&r, REG_SUBCODE_LAST, 0x13579bdf);
    g_assert_cmphex(rd(&r, REG_SUBCODE_LAST), ==, 0x13579bdf);
    g_assert_cmphex(rd(&r, 0x1ff8), ==, 0);
    wr(&r, 0x1ff8, 0x1234);
    g_assert_cmphex(rd(&r, 0x1ff8), ==, 0);
    rad_quit(&r);
}

/*
 * The board-13 start-up list in the driver's order. The card stores the
 * words and acts on none of them: no channel starts, no position moves and
 * no status transfer begins. The board-12 values for the three registers
 * where the boards differ are stored the same way, because no source says a
 * register reads back differently, or decodes those bits, on either board.
 */
static const struct {
    unsigned off;
    uint32_t board13;
    uint32_t board12;
} startup[] = {
    { REG_80, 0xffffffff, 0xffffffff },
    { REG_80, 0xffe3cffe, 0xffe3cffe },
    { REG_80, 0xffe3c0fe, 0xffe3c0fe },
    { REG_80, 0xffe24070, 0xffe24070 },
    { REG_80, 0xffe20000, 0xffe20000 },
    { REG_74, 0x08000010, 0x08000010 },
    { REG_78, 0x00fac688, 0x00fac688 },
    { REG_4C, 0x05000000, 0x03000000 },
    { REG_58, 0x20000000, 0x20000000 },
    { REG_AES_IN_EN, 0x10, 0x10 },
    { REG_AES_OUT_EN, 0, 0x40000000 },
    { REG_ADAT_IN_EN, 0xa0000008, 0xa0000008 },
    { REG_ADAT_OUT_EN, 0x20000000, 0x60000000 },
    { REG_70, 0x1500, 0x1500 },
    { REG_B8, 0x9fffffff, 0x9fffffff },
    { REG_BC, 0x9fffffff, 0x9fffffff },
    { REG_A0, 0x02000001, 0x02000001 },
    { REG_7C, 0xd6d6d6d6, 0xd6d6d6d6 },
    { REG_84, 0, 0 },
    { REG_88, 0, 0 },
    { REG_8C, 0, 2 },
    { REG_90, 0, 2 },
};

static void startup_run(bool board13)
{
    Rad r = rad_boot();
    uint64_t ring = guest_alloc(&alloc, SLOT_BYTES);
    uint8_t seed[SLOT_BYTES], slot[SLOT_BYTES];

    memset(seed, SLOT_SENTINEL, sizeof(seed));
    qtest_memwrite(r.qts, ring, seed, sizeof(seed));

    for (unsigned i = 0; i < G_N_ELEMENTS(startup); i++) {
        uint32_t v = board13 ? startup[i].board13 : startup[i].board12;

        wr(&r, startup[i].off, v);
        g_assert_cmphex(rd(&r, startup[i].off), ==, v);
    }
    qtest_clock_step(r.qts, MS(5));
    for (unsigned off = REG_POS_FIRST; off <= REG_POS_LAST; off += 4) {
        g_assert_cmphex(rd(&r, off), ==, 0);
    }
    /* Nothing began a status transfer either. */
    slot_read(&r, ring, slot);
    g_assert_cmpmem(slot, sizeof(slot), seed, sizeof(seed));
    rad_quit(&r);
}

static void test_startup_board13(void)
{
    startup_run(true);
}

static void test_startup_board12_values(void)
{
    startup_run(false);
}

/*
 * Board 13 has no analog circuit: the analog input and output do not exist.
 * The same enable sequence that runs them on a board with analog audio (the
 * MediaIO daughtercard shares the engine) leaves them idle here: the
 * position registers stay zero, the pointer words stay unwritten and the
 * rings are untouched. The enable is observable as a LOG_UNIMP log, not
 * silently accepted. The digital channels still run (see test_positions).
 */
static void analog_run(const char *type, bool *moved)
{
    Rad r = rad_boot_with(type, "");
    uint64_t in_ring = guest_alloc(&alloc, 4096);
    uint64_t out_ring = guest_alloc(&alloc, 4096);
    uint64_t slot_addr = guest_alloc(&alloc, SLOT_BYTES);
    uint8_t seed[4096], got[4096], slot[SLOT_BYTES];

    memset(seed, 0x5a, sizeof(seed));
    qtest_memwrite(r.qts, in_ring, seed, sizeof(seed));
    qtest_memwrite(r.qts, out_ring, seed, sizeof(seed));
    memset(slot, SLOT_SENTINEL, sizeof(slot));
    qtest_memwrite(r.qts, slot_addr, slot, sizeof(slot));

    chan_start(&r, &ANALOG_IN, in_ring, 4096);
    chan_start(&r, &ANALOG_OUT, out_ring, 4096);
    qtest_clock_step(r.qts, MS(10));
    status_oneshot(&r, slot_addr);

    *moved = field(rd(&r, ANALOG_IN.pos_a), 18) ||
             field(rd(&r, ANALOG_OUT.pos_a), 18) ||
             field(rd(&r, ANALOG_IN.pos_b), 18);
    slot_read(&r, slot_addr, slot);
    *moved |= word(slot, ANALOG_IN.slot_ptr) != 0xa5a5a5a5 ||
              word(slot, ANALOG_OUT.slot_ptr) != 0xa5a5a5a5;
    qtest_memread(r.qts, in_ring, got, sizeof(got));
    *moved |= memcmp(got, seed, sizeof(got)) != 0;
    rad_quit(&r);
}

static void test_digital_only(void)
{
    bool moved;

    analog_run("sgi-rad1-audio", &moved);
    /* Control: the sequence is valid, it runs the analog pair elsewhere. */
    g_assert_true(moved);
    analog_run("sgi-rad1-pci", &moved);
    g_assert_false(moved);
}

/*
 * IRIX writes 0xa0, 0xa4, 0xb0 and 0xb4 in mode 13 too; their function is
 * unknown, so they are stored and traced. 0xa8 and 0xac stay unimplemented.
 */
static void test_clock_registers(void)
{
    static const struct {
        unsigned off;
        uint32_t val;
    } words[] = {
        { REG_A0, 0x02000001 },
        { REG_A4, 0x011ffe89 },
        { REG_B4, 0x00000001 },
        { REG_B0, 0x00000000 },
        { REG_A4, 0x0000ffff },
    };
    g_autofree char *log = NULL, *text = NULL, *extra = NULL;
    int fd = g_file_open_tmp("sgi-rad1-clock-XXXXXX", &log, NULL);
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-D %s -d unimp -trace sgi_rad1_audio_clock_reg",
                            log);
    r = rad_boot_with("sgi-rad1-pci", extra);

    for (unsigned i = 0; i < G_N_ELEMENTS(words); i++) {
        wr(&r, words[i].off, words[i].val);
        g_assert_cmphex(rd(&r, words[i].off), ==, words[i].val);
    }
    /* Each word is its own store. */
    g_assert_cmphex(rd(&r, REG_A0), ==, 0x02000001);
    g_assert_cmphex(rd(&r, REG_A4), ==, 0x0000ffff);
    g_assert_cmphex(rd(&r, REG_B4), ==, 1);
    g_assert_cmphex(rd(&r, REG_B0), ==, 0);

    /* The generators are not modelled: the stores start nothing. */
    qtest_clock_step(r.qts, MS(5));
    for (unsigned off = REG_POS_FIRST; off <= REG_POS_LAST; off += 4) {
        g_assert_cmphex(rd(&r, off), ==, 0);
    }

    /* Not written in mode 13: still unimplemented, and observable. */
    wr(&r, REG_A8, 0x1234);
    wr(&r, REG_AC, 0x5678);
    g_assert_cmphex(rd(&r, REG_A8), ==, 0);
    g_assert_cmphex(rd(&r, REG_AC), ==, 0);
    rad_quit(&r);

    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "BAR0 offset 0xa8 which"));
    g_assert_nonnull(strstr(text, "BAR0 offset 0xac which"));
    g_assert_null(strstr(text, "BAR0 offset 0xa0 which"));
    g_assert_null(strstr(text, "BAR0 offset 0xa4 which"));
    g_assert_null(strstr(text, "BAR0 offset 0xb0 which"));
    g_assert_null(strstr(text, "BAR0 offset 0xb4 which"));
    g_assert_nonnull(strstr(text, "clock word 0xa4 = 0x0000ffff"));
    g_assert_nonnull(strstr(text, "clock word 0xb4 = 0x00000001"));
    g_unlink(log);
}

static void test_no_mux_word(void)
{
    Rad r = rad_boot();
    QDict *rsp = qtest_qmp(r.qts,
        "{'execute':'qom-get','arguments':{'path':'/machine/peripheral/rad',"
        "'property':'mux-word'}}");

    /* The MediaIO mux serial word is not a property of this card. */
    g_assert_true(qdict_haskey(rsp, "error"));
    qobject_unref(rsp);
    rad_quit(&r);
}

static void test_ust(void)
{
    Rad r = rad_boot();
    uint32_t a, b;

    /* The liveness check: two reads 10 us apart differ by at least 3. */
    a = rd(&r, REG_UST);
    qtest_clock_step(r.qts, 10000);
    b = rd(&r, REG_UST);
    g_assert_cmpuint(b - a, >=, 3);

    /* Read-only: a write does not move or set the counter. */
    wr(&r, REG_UST, 0xdeadbeef);
    g_assert_cmpuint(rd(&r, REG_UST) - b, <=, 1);

    /*
     * The control word is stored and acts on nothing (approximation): the
     * counter stays monotonic across the 6, 2 reset sequence and the 4, 0
     * one.
     */
    qtest_clock_step(r.qts, MS(1));
    a = rd(&r, REG_UST);
    wr(&r, REG_UST_CONTROL, 6);
    g_assert_cmphex(rd(&r, REG_UST_CONTROL), ==, 6);
    g_assert_cmpuint(rd(&r, REG_UST), >=, a);
    wr(&r, REG_UST_CONTROL, 2);
    qtest_clock_step(r.qts, 20000);
    g_assert_cmpuint(rd(&r, REG_UST), >, a);
    a = rd(&r, REG_UST);
    wr(&r, REG_UST_CONTROL, 4);
    wr(&r, REG_UST_CONTROL, 0);
    g_assert_cmphex(rd(&r, REG_UST_CONTROL), ==, 0);
    g_assert_cmpuint(rd(&r, REG_UST), >=, a);
    rad_quit(&r);
}

static void test_status_oneshot(void)
{
    Rad r = rad_boot();
    uint64_t addr = guest_alloc(&alloc, SLOT_BYTES);
    uint8_t seed[SLOT_BYTES], slot[SLOT_BYTES];
    uint32_t ust;

    memset(seed, SLOT_SENTINEL, sizeof(seed));
    qtest_memwrite(r.qts, addr, seed, sizeof(seed));
    qtest_clock_step(r.qts, MS(1));

    status_oneshot(&r, addr);
    slot_read(&r, addr, slot);
    /* Complete, with no AES3 input and no ADAT: the unconnected default. */
    g_assert_cmphex(word(slot, SLOT_DONE), ==, DONE_BIT | AES_NO_INPUT);
    g_assert_cmphex(word(slot, SLOT_FLAGS), ==, 0);
    /* The rest of the slot was written: the register copy at +0x44..+0x74. */
    for (unsigned off = REG_POS_FIRST; off < REG_UST; off += 4) {
        g_assert_cmphex(word(slot, SLOT_MIRROR + off), ==, 0);
    }
    ust = word(slot, SLOT_MIRROR + REG_UST);
    g_assert_cmpuint(ust, ==, rd(&r, REG_UST));
    g_assert_cmpuint(ust, >=, 1000000 / 800);
    /* Channels that never ran leave their pointer words alone. */
    g_assert_cmphex(word(slot, AES_OUT.slot_ptr), ==, 0xa5a5a5a5);
    rad_quit(&r);
}

/*
 * The descriptor and status halves are written as two 32-bit registers and
 * name a 64-bit PCI address: widget in bits 63:60. A model that dropped the
 * high half would write the 32-bit address instead. The slot's low 32 bits
 * are also a valid transfer-memory address, so a truncating model lands
 * there; the right one lands at the same offset in the widget-1 target the
 * test maps at packet address 1 << 48.
 */
static void test_status_64bit(void)
{
    Rad r = rad_boot_with("sgi-rad1-pci",
        "-device sgi-xio-test-target,id=far,size=16M");
    uint64_t far = UINT64_C(1) << 48;
    uint64_t low = guest_alloc(&alloc, SLOT_BYTES);
    uint64_t addr = (UINT64_C(1) << 60) | low;
    uint8_t seed[SLOT_BYTES], slot[SLOT_BYTES];

    /* The target covers the same 16 MiB the transfer memory does. */
    qtest_sysbus_mmio_map(r.qts, "/machine/peripheral/far", 0,
                          far + 0x02000000);
    memset(seed, SLOT_SENTINEL, sizeof(seed));
    qtest_memwrite(r.qts, far + low, seed, sizeof(seed));
    qtest_memwrite(r.qts, low, seed, sizeof(seed));

    status_oneshot(&r, addr);
    slot_read(&r, far + low, slot);
    /*
     * The completion doubleword arrived whole. Which lane each byte takes is
     * the Bridge's placement for a 64-bit address, an open question for this
     * board, so only the multiset of bytes is checked: the done word's 0x80
     * and 0x08 and six zeros.
     */
    g_assert_cmphex(slot[SLOT_FLAGS + 0] | slot[SLOT_FLAGS + 1] |
                    slot[SLOT_FLAGS + 2] | slot[SLOT_FLAGS + 3] |
                    slot[SLOT_DONE + 0] | slot[SLOT_DONE + 1] |
                    slot[SLOT_DONE + 2] | slot[SLOT_DONE + 3], ==, 0x88);
    g_assert_cmpuint(memchr(slot + SLOT_FLAGS, 0x80, 8) != NULL, ==, 1);
    g_assert_cmpuint(memchr(slot + SLOT_FLAGS, 0xa5, 8) == NULL, ==, 1);
    /* Not truncated to the 32-bit address. */
    qtest_memread(r.qts, low, slot, sizeof(slot));
    g_assert_cmpmem(slot, sizeof(slot), seed, sizeof(seed));
    rad_quit(&r);
}

static void test_bus_master_gate(void)
{
    Rad r = rad_boot();
    uint64_t addr = guest_alloc(&alloc, SLOT_BYTES);
    uint8_t seed[SLOT_BYTES], slot[SLOT_BYTES];
    uint16_t cmd = qpci_config_readw(r.dev, PCI_COMMAND);

    memset(seed, SLOT_SENTINEL, sizeof(seed));
    qtest_memwrite(r.qts, addr, seed, sizeof(seed));

    /* Memory space on, bus master off: the card cannot reach host memory. */
    qpci_config_writew(r.dev, PCI_COMMAND, cmd & ~PCI_COMMAND_MASTER);
    status_oneshot(&r, addr);
    slot_read(&r, addr, slot);
    g_assert_cmpmem(slot, sizeof(slot), seed, sizeof(seed));

    qpci_config_writew(r.dev, PCI_COMMAND, cmd | PCI_COMMAND_MASTER);
    status_oneshot(&r, addr);
    slot_read(&r, addr, slot);
    g_assert_cmphex(word(slot, SLOT_DONE), ==, DONE_BIT | AES_NO_INPUT);
    rad_quit(&r);
}

/*
 * Continuous status with the driver's interval of 250: the first slot after
 * the start completes when the interval has elapsed, then one per interval.
 * Positions advance only while a channel runs. The driver clears each done
 * bit as it consumes the slot; this test does the same.
 */
static void test_status_continuous(void)
{
    enum { SLOTS = 4 };
    Rad r = rad_boot();
    uint64_t ring = guest_alloc(&alloc, SLOTS * SLOT_BYTES);
    uint64_t data = guest_alloc(&alloc, 4096);
    uint8_t zero[SLOTS * SLOT_BYTES] = { 0 }, slot[SLOT_BYTES];
    uint32_t last;

    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    wr(&r, REG_STATUS_LIMIT, 0x78 - SLOTS * SLOT_BYTES);
    wr(&r, REG_STATUS_LO, (uint32_t)ring);
    wr(&r, REG_STATUS_HI, ring >> 32);
    wr(&r, 0x4b4, (uint32_t)ring);
    wr(&r, 0x4b8, ring >> 32);
    wr(&r, 0x4bc, 0x78 - SLOTS * SLOT_BYTES);
    wr(&r, REG_STATUS_CTRL, STATUS_CONT_250);

    qtest_clock_step(r.qts, STATUS_INTERVAL_NS - 1000);
    slot_read(&r, ring + SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, 0);
    qtest_clock_step(r.qts, 2000);
    slot_read(&r, ring + SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);
    /* One slot per interval, in ring order, none early. */
    slot_read(&r, ring + 2 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, 0);
    qtest_clock_step(r.qts, STATUS_INTERVAL_NS);
    slot_read(&r, ring + 2 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);

    /* Idle: the AES3 output position copy stays zero while nothing runs. */
    g_assert_cmphex(word(slot, SLOT_MIRROR + AES_OUT.pos_a), ==, 0);
    chan_start(&r, &AES_OUT, data, 4096);
    qtest_clock_step(r.qts, STATUS_INTERVAL_NS * SLOTS);
    slot_read(&r, ring + 2 * SLOT_BYTES, slot);
    last = field(word(slot, SLOT_MIRROR + AES_OUT.pos_a), 18);
    g_assert_cmpuint(last, >, 0);

    /* Stopping the engine stops the completions. */
    wr(&r, REG_STATUS_CTRL, STATUS_STOP);
    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    qtest_clock_step(r.qts, STATUS_INTERVAL_NS * 3);
    qtest_memread(r.qts, ring, zero, sizeof(zero));
    for (unsigned i = 0; i < SLOTS; i++) {
        g_assert_cmphex(word(zero + i * SLOT_BYTES, SLOT_DONE), ==, 0);
    }
    rad_quit(&r);
}

/*
 * With status-batch-ns the engine wakes once per 1 ms and fills every slot
 * that came due, each carrying the UST of its own 250 us boundary, not of
 * the wake: slots 2 to 5 land together at 1.25 ms and are 312.5 ticks apart.
 */
static void status_batched_start(Rad *r, uint64_t ring, unsigned slots)
{
    wr(r, REG_STATUS_LIMIT, 0x78 - slots * SLOT_BYTES);
    wr(r, REG_STATUS_LO, (uint32_t)ring);
    wr(r, REG_STATUS_HI, ring >> 32);
    wr(r, 0x4b4, (uint32_t)ring);
    wr(r, 0x4b8, ring >> 32);
    wr(r, 0x4bc, 0x78 - slots * SLOT_BYTES);
    wr(r, REG_STATUS_CTRL, STATUS_CONT_250);
}

static void test_status_batched_ust(void)
{
    enum { SLOTS = 8 };
    Rad r = rad_boot_with("sgi-rad1-pci,status-batch-ns=1000000", "");
    uint64_t ring = guest_alloc(&alloc, SLOTS * SLOT_BYTES);
    uint8_t zero[SLOTS * SLOT_BYTES] = { 0 }, slot[SLOT_BYTES];
    uint32_t ust[SLOTS + 1];

    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    status_batched_start(&r, ring, SLOTS);

    /* Slot 1 has its own wake; slots 2 to 5 wait for the next one. */
    qtest_clock_step(r.qts, STATUS_INTERVAL_NS + 1000);
    slot_read(&r, ring + 1 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);
    slot_read(&r, ring + 2 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, 0);
    qtest_clock_step(r.qts, 4 * STATUS_INTERVAL_NS);
    for (unsigned k = 1; k <= 5; k++) {
        slot_read(&r, ring + k * SLOT_BYTES, slot);
        g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);
        ust[k] = word(slot, SLOT_MIRROR + 0x30);
    }
    slot_read(&r, ring + 6 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, 0);

    /* The values are those of the boundaries, not four copies of the wake. */
    for (unsigned k = 2; k <= 5; k++) {
        int64_t want = (int64_t)(k - 1) * STATUS_INTERVAL_NS / 800;

        g_assert_cmpint(llabs((int64_t)(ust[k] - ust[1]) - want), <=, 1);
    }
    rad_quit(&r);
}

/*
 * A guest access between wakes first completes the slots already due, in
 * order, so the engine never reads state past a boundary it has not filled.
 */
static void test_status_batched_catch_up(void)
{
    enum { SLOTS = 8 };
    Rad r = rad_boot_with("sgi-rad1-pci,status-batch-ns=1000000", "");
    uint64_t ring = guest_alloc(&alloc, SLOTS * SLOT_BYTES);
    uint8_t zero[SLOTS * SLOT_BYTES] = { 0 }, slot[SLOT_BYTES];

    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    status_batched_start(&r, ring, SLOTS);
    qtest_clock_step(r.qts, 2 * STATUS_INTERVAL_NS + 1000);
    slot_read(&r, ring + 2 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, 0);
    rd(&r, REG_UST);
    slot_read(&r, ring + 2 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);
    slot_read(&r, ring + 3 * SLOT_BYTES, slot);
    g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, 0);
    rad_quit(&r);
}

/* A wake under a ring late writes every owed slot as of its own deadline. */
static void test_status_stall_within_ring(void)
{
    enum { SLOTS = 8, OWED = 6 };
    Rad r = rad_boot_with("sgi-rad1-pci,status-batch-ns=1500000", "");
    uint64_t ring = guest_alloc(&alloc, SLOTS * SLOT_BYTES);
    uint64_t aes = guest_alloc(&alloc, 4096);
    uint8_t zero[SLOTS * SLOT_BYTES] = { 0 }, slot[SLOT_BYTES];
    uint32_t prev_ust = 0, prev_off = 0;

    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    chan_start(&r, &AES_OUT, aes, 4096);
    status_batched_start(&r, ring, SLOTS);
    qtest_clock_step(r.qts, STATUS_INTERVAL_NS + 1000);
    qtest_clock_step(r.qts, OWED * STATUS_INTERVAL_NS + 1000);

    for (unsigned k = 1; k <= OWED + 1; k++) {
        uint32_t u, o;

        slot_read(&r, ring + k * SLOT_BYTES, slot);
        g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);
        u = word(slot, SLOT_MIRROR + 0x30);
        o = word(slot, AES_OUT.slot_ptr) - (uint32_t)aes;
        if (k > 1) {
            /* One 250 us step of 11 or 12 frames, not the whole stall. */
            g_assert_true(((o - prev_off) & 4095) == 88 ||
                          ((o - prev_off) & 4095) == 96);
            g_assert_cmpint(llabs((int64_t)(u - prev_ust) -
                                  STATUS_INTERVAL_NS / 800), <=, 1);
        }
        prev_ust = u;
        prev_off = o;
    }
    rad_quit(&r);
}

/*
 * A wake more than a ring late writes a slot as of the present: it jumps by
 * the stall, and its pointer is the drain to its own UST.
 */
static void status_past_ring(int64_t batch_ns)
{
    enum { SLOTS = 8 };
    char args[64];
    uint64_t ring, aes;
    uint8_t zero[SLOTS * SLOT_BYTES] = { 0 }, slot[SLOT_BYTES];
    uint32_t ust[3], off[3];
    Rad r;

    snprintf(args, sizeof(args), "sgi-rad1-pci,status-batch-ns=%" PRId64,
             batch_ns);
    r = rad_boot_with(args, "");
    ring = guest_alloc(&alloc, SLOTS * SLOT_BYTES);
    aes = guest_alloc(&alloc, 4096);
    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    chan_start(&r, &AES_OUT, aes, 4096);
    status_batched_start(&r, ring, SLOTS);
    qtest_clock_step(r.qts, STATUS_INTERVAL_NS + 1000);
    qtest_clock_step(r.qts, DIV_ROUND_UP(batch_ns, STATUS_INTERVAL_NS) *
                     STATUS_INTERVAL_NS + 1000);

    for (unsigned k = 1; k <= 2; k++) {
        slot_read(&r, ring + k * SLOT_BYTES, slot);
        g_assert_cmphex(word(slot, SLOT_DONE) & DONE_BIT, ==, DONE_BIT);
        ust[k] = word(slot, SLOT_MIRROR + 0x30);
        off[k] = word(slot, AES_OUT.slot_ptr) - (uint32_t)aes;
    }
    g_assert_cmpint((int64_t)(ust[2] - ust[1]), >,
                    SLOTS * STATUS_INTERVAL_NS / 800);
    g_assert_cmpint(llabs((int64_t)((off[2] - off[1]) & 4095) -
                          (int64_t)(((uint64_t)(ust[2] - ust[1]) * 800 *
                                     44100 / 1000000000 * 8) & 4095)),
                    <=, 16);
    rad_quit(&r);
}

static void test_status_stall_ring(void)
{
    status_past_ring(3000000);
}

static void test_status_stall_rings(void)
{
    status_past_ring(20000000);
}

/* The channel tick, not just position reads, follows the batch. */
static void test_status_batched_tick(void)
{
    const char *types[] = { "sgi-rad1-pci",
                            "sgi-rad1-pci,status-batch-ns=5000000",
                            "sgi-rad1-pci,status-batch-ns=5000000" };
    bool moved[3];

    for (int i = 0; i < 3; i++) {
        Rad r = rad_boot_with(types[i], "");
        uint64_t ring = guest_alloc(&alloc, 4096);
        uint8_t seed[4096], got[4096];

        memset(seed, 0x5a, sizeof(seed));
        qtest_memwrite(r.qts, ring, seed, sizeof(seed));
        chan_start(&r, &AES_IN, ring, 4096);
        qtest_clock_step(r.qts, i == 2 ? MS(7) : MS(2));
        qtest_memread(r.qts, ring, got, sizeof(got));
        moved[i] = memcmp(got, seed, sizeof(got)) != 0;
        rad_quit(&r);
    }
    g_assert_true(moved[0]);
    g_assert_false(moved[1]);
    g_assert_true(moved[2]);
}

/*
 * Position encoding. Each position is a 14-bit frame count at shift 18
 * (bits 31:18), wrapping; a subcode channel's own count is the A register's
 * bits 17:4, and the parent's field in bits 31:18 of the same word is not
 * touched. The BAR0 bank and the status-slot copy agree at the same instant.
 */
static void test_positions(void)
{
    Rad r = rad_boot();
    uint64_t aes = guest_alloc(&alloc, 4096);
    uint64_t adat = guest_alloc(&alloc, 4096);
    uint64_t aes_in = guest_alloc(&alloc, 4096);
    uint64_t slot_addr = guest_alloc(&alloc, SLOT_BYTES);
    uint8_t slot[SLOT_BYTES];

    chan_start(&r, &AES_OUT, aes, 4096);
    chan_start(&r, &ADAT_OUT, adat, 4096);
    chan_start(&r, &AES_IN, aes_in, 4096);

    /* 10 ms at 44.1 kHz is 441 frames. */
    qtest_clock_step(r.qts, MS(10));
    g_assert_cmpuint(field(rd(&r, AES_OUT.pos_a), 18), ==, 441);
    g_assert_cmpuint(field(rd(&r, AES_OUT.pos_b), 18), ==, 441);
    g_assert_cmpuint(field(rd(&r, ADAT_OUT.pos_a), 18), ==, 441);
    g_assert_cmpuint(field(rd(&r, ADAT_OUT.pos_b), 18), ==, 441);
    /* The AES3 input follows the 48 kHz default receiver clock: 480. */
    g_assert_cmpuint(field(rd(&r, AES_IN.pos_a), 18), ==, 480);
    g_assert_cmpuint(field(rd(&r, AES_IN.pos_b), 18), ==, 480);

    /* The pointer word is the ring base plus the frames moved. */
    status_oneshot(&r, slot_addr);
    slot_read(&r, slot_addr, slot);
    g_assert_cmphex(word(slot, AES_OUT.slot_ptr), ==,
                    (uint32_t)aes + (441 * 8) % 4096);
    g_assert_cmphex(word(slot, ADAT_OUT.slot_ptr), ==,
                    (uint32_t)adat + (441 * 32) % 4096);
    /* Both paths of the position read give the same words. */
    for (unsigned off = REG_POS_FIRST; off <= REG_POS_LAST; off += 4) {
        g_assert_cmphex(word(slot, SLOT_MIRROR + off), ==, rd(&r, off));
    }
    /* The analog positions do not move. */
    g_assert_cmphex(rd(&r, ANALOG_IN.pos_a), ==, 0);
    g_assert_cmphex(rd(&r, ANALOG_OUT.pos_a), ==, 0);

    /* 400 ms in all is 17640 frames: the 14-bit field has wrapped. */
    qtest_clock_step(r.qts, MS(390));
    g_assert_cmpuint(17640 & 0x3fff, ==, 1256);
    g_assert_cmpuint(field(rd(&r, AES_OUT.pos_a), 18), ==, 1256);
    g_assert_cmpuint(field(rd(&r, AES_OUT.pos_b), 18), ==, 1256);
    g_assert_cmpuint(field(rd(&r, AES_IN.pos_a), 18), ==, 19200 & 0x3fff);

    /* A stopped channel holds its position. */
    chan_stop(&r, &AES_OUT);
    chan_stop(&r, &ADAT_OUT);
    qtest_clock_step(r.qts, MS(10));
    g_assert_cmpuint(field(rd(&r, AES_OUT.pos_a), 18), ==, 1256);
    rad_quit(&r);
}

static void test_subcode_positions(void)
{
    Rad r = rad_boot();
    uint64_t aes = guest_alloc(&alloc, 1024);
    uint64_t adat = guest_alloc(&alloc, 1024);

    chan_start(&r, &AES_SUB, aes, 1024);
    chan_start(&r, &ADAT_SUB, adat, 1024);
    qtest_clock_step(r.qts, MS(10));

    /*
     * One record per parent frame at 48 kHz (a model policy, flagged in the
     * device): 10 ms is 480. The count is in bits 17:4 (shift 4), and
     * bits 31:18, the parent input's B field, stay zero.
     */
    g_assert_cmpuint(field(rd(&r, AES_SUB.pos_a), 4), ==, 480);
    g_assert_cmpuint(rd(&r, AES_SUB.pos_a) >> 18, ==, 0);
    g_assert_cmpuint(field(rd(&r, ADAT_SUB.pos_a), 4), ==, 480);
    g_assert_cmpuint(rd(&r, ADAT_SUB.pos_a) >> 18, ==, 0);
    rad_quit(&r);
}

/*
 * Reset returns the stored words to zero, stops the channels and the status
 * engine, and restarts the UST from zero.
 */
static void test_reset(void)
{
    Rad r = rad_boot();
    uint64_t ring = guest_alloc(&alloc, SLOT_BYTES);
    uint64_t data = guest_alloc(&alloc, 4096);
    uint8_t zero[SLOT_BYTES] = { 0 }, slot[SLOT_BYTES];

    wr(&r, REG_BC, 0x9fffffff);
    wr(&r, REG_A4, 0x011ffe89);
    wr(&r, REG_B4, 1);
    wr(&r, REG_UST_CONTROL, 6);
    chan_start(&r, &AES_OUT, data, 4096);
    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    wr(&r, REG_STATUS_LIMIT, 0x78 - SLOT_BYTES);
    wr(&r, REG_STATUS_LO, (uint32_t)ring);
    wr(&r, REG_STATUS_HI, ring >> 32);
    wr(&r, REG_STATUS_CTRL, STATUS_CONT_250);
    qtest_clock_step(r.qts, MS(2));
    g_assert_cmpuint(field(rd(&r, AES_OUT.pos_a), 18), >, 0);

    qpci_iounmap(r.dev, r.bar);
    qtest_system_reset(r.qts);
    rad_enable(&r);
    g_assert_cmphex(rd(&r, REG_BC), ==, 0);
    g_assert_cmphex(rd(&r, REG_A4), ==, 0);
    g_assert_cmphex(rd(&r, REG_B4), ==, 0);
    g_assert_cmphex(rd(&r, REG_UST_CONTROL), ==, 0);
    g_assert_cmphex(rd(&r, AES_OUT.a_lo), ==, 0);
    g_assert_cmphex(rd(&r, REG_STATUS_CTRL), ==, 0);
    /* The UST restarted from zero. */
    g_assert_cmpuint(rd(&r, REG_UST), <=, 1);
    qtest_clock_step(r.qts, MS(5));
    for (unsigned off = REG_POS_FIRST; off <= REG_POS_LAST; off += 4) {
        g_assert_cmphex(rd(&r, off), ==, 0);
    }
    /* No completion arrives after reset. */
    qtest_memwrite(r.qts, ring, zero, sizeof(zero));
    qtest_clock_step(r.qts, MS(2));
    slot_read(&r, ring, slot);
    g_assert_cmpmem(slot, sizeof(slot), zero, sizeof(zero));
    rad_quit(&r);
}

/*
 * A running channel and the stored words travel; the UST control word and
 * the clock words, which have a subsection of their own, arrive with them.
 */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("rad1-pci-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Rad from = rad_boot(), to = { 0 };
    uint64_t data = guest_alloc(&alloc, 4096);
    uint32_t pos;

    wr(&from, REG_BC, 0x9fffffff);
    wr(&from, REG_A4, 0x011ffe89);
    wr(&from, REG_B0, 1);
    wr(&from, REG_B4, 0x2a);
    wr(&from, REG_UST_CONTROL, 6);
    chan_start(&from, &AES_OUT, data, 4096);
    qtest_clock_step(from.qts, MS(10));
    pos = field(rd(&from, AES_OUT.pos_a), 18);
    g_assert_cmpuint(pos, ==, 441);

    to.qts = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-rad1-pci,id=rad,addr=2 "
                         "-incoming %s", uri);
    qtest_qmp_assert_success(from.qts, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    sgi_migrate_resume(to.qts);
    to.dev = qpci_device_find(to.bus, QPCI_DEVFN(2, 0));
    g_assert_nonnull(to.dev);
    /* Already enabled and placed: the migrated config space says where. */
    to.bar = from.bar;

    g_assert_cmphex(rd(&to, REG_BC), ==, 0x9fffffff);
    g_assert_cmphex(rd(&to, REG_A4), ==, 0x011ffe89);
    g_assert_cmphex(rd(&to, REG_B0), ==, 1);
    g_assert_cmphex(rd(&to, REG_B4), ==, 0x2a);
    g_assert_cmphex(rd(&to, REG_UST_CONTROL), ==, 6);
    g_assert_cmphex(qpci_config_readb(to.dev, PCI_REVISION_ID), ==,
                    BOARD13_REVISION);
    g_assert_cmpuint(field(rd(&to, AES_OUT.pos_a), 18), ==, pos);
    /*
     * A qtest destination's virtual clock restarts from zero, and the
     * channel's epoch travels with it, so it counts again once the clock has
     * passed the 10 ms already played: 20 ms is 882 frames.
     */
    qtest_clock_step(to.qts, MS(20));
    g_assert_cmpuint(field(rd(&to, AES_OUT.pos_a), 18), ==, 882);

    g_free(from.dev);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.dev);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    g_rmdir(dir);
}

/* sgi_rad1_audio_out: one line a chunk, counts and clocks never going back. */
static void test_audio_out_trace(void)
{
    g_autofree char *log = NULL, *text = NULL, *extra = NULL;
    g_auto(GStrv) lines = NULL;
    uint64_t pushed = 0, last_ns = 0, last_host = 0, ring, sum = 0;
    unsigned events = 0;
    int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-audiodev none,id=a -D %s "
                            "-trace sgi_rad1_audio_out", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    ring = guest_alloc(&alloc, 4096);
    chan_start(&r, &ANALOG_OUT, ring, 4096);
    qtest_clock_step(r.qts, MS(100));
    rad_quit(&r);

    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        unsigned ch;
        unsigned long long total, n, ns, host;
        const char *at = strstr(lines[i], "sgi_rad1_audio_out ");

        if (!at) {
            continue;
        }
        g_assert_cmpint(sscanf(at, "sgi_rad1_audio_out ch %u pushed %llu "
                               "frames (+%llu) at virtual %llu ns, host "
                               "%llu ns", &ch, &total, &n, &ns, &host),
                        ==, 5);
        sum += n;
        g_assert_cmpuint(total, ==, sum);
        g_assert_cmpuint(total, >, pushed);
        g_assert_cmpuint(ns, >=, last_ns);
        g_assert_cmpuint(host, >=, last_host);
        pushed = total;
        last_ns = ns;
        last_host = host;
        events++;
    }
    g_assert_cmpuint(events, >, 10);
    /* 100 ms at 48 kHz, to within the chunk in flight. */
    g_assert_cmpuint(pushed, >=, 4800 - 480);
    g_assert_cmpuint(pushed, <=, 4800 + 480);
    g_unlink(log);
}

/* Sum the frames sgi_rad1_audio_ring_stale reports in a log. */
static uint64_t ring_stale_frames(const char *log)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    uint64_t sum = 0;

    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        unsigned ch, off, frames, same;
        const char *at = strstr(lines[i], "sgi_rad1_audio_ring_stale ");

        if (!at) {
            continue;
        }
        g_assert_cmpint(sscanf(at, "sgi_rad1_audio_ring_stale ch %u ring "
                               "offset 0x%x: %u frames read, %u unchanged",
                               &ch, &off, &frames, &same), ==, 4);
        g_assert_cmpuint(same, >, 0);
        g_assert_cmpuint(same, <=, frames);
        sum += same;
    }
    return sum;
}

/*
 * A ring the guest never rewrites reads back stale from the second lap on;
 * one it rewrites before each read never does. 4 KiB is 512 analog frames.
 */
static void test_ring_stale_trace(void)
{
    uint8_t buf[4096];
    uint64_t ring;
    unsigned i;

    for (unsigned guest_writes = 0; guest_writes < 2; guest_writes++) {
        g_autofree char *log = NULL, *extra = NULL;
        int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
        uint64_t stale;
        Rad r;

        g_assert_cmpint(fd, >=, 0);
        close(fd);
        extra = g_strdup_printf("-audiodev none,id=a -D %s "
                                "-trace sgi_rad1_audio_ring_stale", log);
        r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
        ring = guest_alloc(&alloc, 4096);
        memset(buf, 0x11, sizeof(buf));
        qtest_memwrite(r.qts, ring, buf, sizeof(buf));
        chan_start(&r, &ANALOG_OUT, ring, 4096);
        for (i = 0; i < 20; i++) {
            if (guest_writes) {
                memset(buf, 0x20 + i, sizeof(buf));
                qtest_memwrite(r.qts, ring, buf, sizeof(buf));
            }
            qtest_clock_step(r.qts, MS(5));
        }
        rad_quit(&r);
        stale = ring_stale_frames(log);
        if (guest_writes) {
            g_assert_cmpuint(stale, ==, 0);
        } else {
            /* 100 ms is 4410 frames at 44.1 kHz: all but the first lap. */
            g_assert_cmpuint(stale, >=, 4410 - 512 - 128);
        }
        g_unlink(log);
    }
}

/*
 * A burst larger than the voice's buffer is queued, not dropped: 100 ms in
 * one clock step is 4800 frames against the 1024 a null voice holds. The
 * lead is the voice buffer's, at most the 40 ms the property asks for.
 */
static void test_audio_out_queue(void)
{
    g_autofree char *log = NULL, *text = NULL, *extra = NULL;
    g_auto(GStrv) lines = NULL;
    uint64_t accepted = 0, lead = 0, pushed = 0, queued = 0, maxq = 0;
    int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-audiodev none,id=a -D %s "
                            "-trace sgi_rad1_audio_*", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    chan_start(&r, &ANALOG_OUT, guest_alloc(&alloc, 4096), 4096);
    qtest_clock_step(r.qts, MS(100));
    for (unsigned i = 0; i < 20; i++) {
        qtest_clock_step(r.qts, MS(10));
    }
    rad_quit(&r);

    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        unsigned ch;
        unsigned long long a, q, n, ns, host;
        const char *at = strstr(lines[i], "sgi_rad1_audio_");

        if (!at) {
            continue;
        }
        if (sscanf(at, "sgi_rad1_audio_accepted ch %u voice took "
                   "%llu frames, %llu still queued", &ch, &a, &q) == 3) {
            accepted += a;
            queued = q;
            maxq = MAX(maxq, q);
        } else if (sscanf(at, "sgi_rad1_audio_lead ch %u silence "
                          "lead %llu frames", &ch, &a) == 2) {
            lead = a;
        } else if (sscanf(at, "sgi_rad1_audio_out ch %u pushed "
                          "%llu frames (+%llu) at virtual %llu ns, host "
                          "%llu ns", &ch, &a, &n, &ns, &host) == 5) {
            pushed = a;
        }
    }
    g_assert_cmpuint(lead, >, 0);
    g_assert_cmpuint(lead, <=, 1920);
    g_assert_cmpuint(pushed, >=, 4800);
    g_assert_cmpuint(maxq, >, 0);
    g_assert_cmpuint(accepted + queued, ==, pushed + lead);
    g_unlink(log);
}

/* Sum the queue trace of a log: frames accepted, left queued, pushed, lead. */
static void queue_totals(const char *log, uint64_t *accepted,
                         uint64_t *queued, uint64_t *pushed, uint64_t *lead)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;

    *accepted = *queued = *pushed = *lead = 0;
    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        unsigned ch;
        unsigned long long a, q, n, ns, host;
        const char *at = strstr(lines[i], "sgi_rad1_audio_");

        if (!at) {
            continue;
        }
        if (sscanf(at, "sgi_rad1_audio_accepted ch %u voice took "
                   "%llu frames, %llu still queued", &ch, &a, &q) == 3) {
            *accepted += a;
            *queued = q;
        } else if (sscanf(at, "sgi_rad1_audio_lead ch %u silence "
                          "lead %llu frames", &ch, &a) == 2) {
            *lead = a;
        } else if (sscanf(at, "sgi_rad1_audio_out ch %u pushed "
                          "%llu frames (+%llu) at virtual %llu ns, host "
                          "%llu ns", &ch, &a, &n, &ns, &host) == 5) {
            *pushed = a;
        }
    }
}

/*
 * Frames the model lost in a log: those the queue-overrun event reports when
 * @reason is NULL, else those the discard event reports for @reason.
 */
static uint64_t discard_total(const char *log, const char *reason)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    uint64_t total = 0;

    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        unsigned ch;
        unsigned long long n;
        char why[32];
        const char *at = strstr(lines[i], reason ? "sgi_rad1_audio_discard "
                                                 : "sgi_rad1_audio_dropped ");
        bool hit;

        if (!at) {
            continue;
        }
        if (reason) {
            hit = sscanf(at, "sgi_rad1_audio_discard ch %u discarded %llu "
                         "frames: %31s", &ch, &n, why) == 3 &&
                  !strcmp(why, reason);
        } else {
            hit = sscanf(at, "sgi_rad1_audio_dropped ch %u queue full, %llu "
                         "frames dropped", &ch, &n) == 2;
        }
        if (hit) {
            g_assert_cmpuint(n, >, 0);
            total += n;
        }
    }
    return total;
}

/*
 * Stopping a channel with output still queued keeps its voice open until the
 * queue has drained: every frame pushed, and the lead, reaches the voice.
 * With the voice closed at the stop the tail stays queued for good.
 */
static void test_audio_out_stop_drains(void)
{
    g_autofree char *log = NULL, *extra = NULL;
    uint64_t accepted, queued, pushed, lead;
    int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-audiodev none,id=a -D %s "
                            "-trace sgi_rad1_audio_*", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    chan_start(&r, &ANALOG_OUT, guest_alloc(&alloc, 4096), 4096);
    qtest_clock_step(r.qts, MS(100));
    chan_stop(&r, &ANALOG_OUT);
    for (unsigned i = 0; i < 40; i++) {
        qtest_clock_step(r.qts, MS(10));
    }
    rad_quit(&r);

    queue_totals(log, &accepted, &queued, &pushed, &lead);
    g_assert_cmpuint(pushed, >=, 4800 - 480);
    g_assert_cmpuint(queued, ==, 0);
    g_assert_cmpuint(accepted, ==, pushed + lead);
    g_unlink(log);
}

/* A reset drops what a stopped channel still had queued. */
static void test_audio_out_reset_drops_queue(void)
{
    g_autofree char *log = NULL, *extra = NULL;
    uint64_t accepted, queued, pushed, lead;
    int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-audiodev none,id=a -D %s "
                            "-trace sgi_rad1_audio_*", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    chan_start(&r, &ANALOG_OUT, guest_alloc(&alloc, 4096), 4096);
    qtest_clock_step(r.qts, MS(100));
    chan_stop(&r, &ANALOG_OUT);
    qtest_system_reset(r.qts);
    for (unsigned i = 0; i < 40; i++) {
        qtest_clock_step(r.qts, MS(10));
    }
    rad_quit(&r);

    queue_totals(log, &accepted, &queued, &pushed, &lead);
    g_assert_cmpuint(pushed, >=, 4800 - 480);
    g_assert_cmpuint(accepted, <, pushed + lead);
    /* Every frame that never reached the voice is a reset discard. */
    g_assert_cmpuint(discard_total(log, "reset"), ==,
                     pushed + lead - accepted);
    g_assert_cmpuint(discard_total(log, "restart"), ==, 0);
    g_assert_cmpuint(discard_total(log, NULL), ==, 0);
    g_unlink(log);
}

/*
 * Starting a channel again while its tail is still queued, and a late engine
 * tick that moves more than the queue holds, each trace the frames lost. The
 * first start finds an empty queue and traces nothing.
 */
static void test_audio_out_discard_trace(void)
{
    g_autofree char *log = NULL, *extra = NULL;
    uint64_t accepted, queued, pushed, lead, restart, full;
    uint64_t ring;
    int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-audiodev none,id=a -D %s "
                            "-trace sgi_rad1_audio_*", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a,status-batch-ns=500000000",
                      extra);
    ring = guest_alloc(&alloc, 4096);
    chan_start(&r, &ANALOG_OUT, ring, 4096);
    /* A 500 ms engine tick moves 22050 frames at once, past the queue. */
    qtest_clock_step(r.qts, MS(500));
    chan_stop(&r, &ANALOG_OUT);
    chan_start(&r, &ANALOG_OUT, ring, 4096);
    qtest_clock_step(r.qts, MS(10));
    rad_quit(&r);

    queue_totals(log, &accepted, &queued, &pushed, &lead);
    restart = discard_total(log, "restart");
    full = discard_total(log, NULL);
    g_assert_cmpuint(full, >, 0);
    g_assert_cmpuint(restart, >, 0);
    g_assert_cmpuint(discard_total(log, "reset"), ==, 0);
    g_assert_cmpuint(discard_total(log, "migration"), ==, 0);
    /*
     * The second start's lead is queued too, so the sum covers both leads.
     * What the voice took, still holds or lost is everything fed to it.
     */
    g_assert_cmpuint(accepted + queued + full + restart, ==,
                     pushed + 2 * lead);
    g_unlink(log);
}

/*
 * The output queue is not migrated, so a load that lands on a machine already
 * holding queued output throws that output away. The destination is given its
 * queue before the stream arrives; the source never ran a channel.
 */
static void test_audio_out_migration_discard(void)
{
    g_autofree char *dir = g_dir_make_tmp("rad1-audio-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    g_autofree char *log = NULL, *extra = NULL;
    uint64_t accepted, queued, pushed, lead;
    QTestState *from;
    int fd = g_file_open_tmp("sgi-rad1-trace-XXXXXX", &log, NULL);
    Rad to;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    from = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                       "-audiodev none,id=a "
                       "-device sgi-rad1-audio,audiodev=a,id=rad,addr=2");
    extra = g_strdup_printf("-audiodev none,id=a -D %s "
                            "-trace sgi_rad1_audio_* -incoming defer", log);
    to = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    /* The queued frame is the silence lead: 1025 queued, 1024 taken. */
    chan_start(&to, &ANALOG_OUT, guest_alloc(&alloc, 4096), 4096);

    qtest_qmp_assert_success(to.qts, "{ 'execute': 'migrate-incoming', "
                             "'arguments': { 'uri': %s } }", uri);
    qtest_qmp_assert_success(from, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to.qts);
    qtest_quit(from);
    rad_quit(&to);

    queue_totals(log, &accepted, &queued, &pushed, &lead);
    g_assert_cmpuint(queued, >, 0);
    g_assert_cmpuint(discard_total(log, "migration"), ==, queued);
    g_assert_cmpuint(discard_total(log, "restart"), ==, 0);
    g_assert_cmpuint(discard_total(log, "reset"), ==, 0);
    g_unlink(log);
    g_rmdir(dir);
}

/* The host's wav file as runs of audible (true) and silent frames. */
static unsigned wav_runs(const char *path, bool *audible, size_t *frames,
                         unsigned max_runs)
{
    g_autofree char *data = NULL;
    gsize len;
    unsigned runs = 0;

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, >, 44);
    /* The backend's default format is 16-bit stereo, 4 bytes a frame. */
    for (gsize at = 44; at + 4 <= len; at += 4) {
        bool loud = ldl_le_p(data + at) != 0;

        if (!runs || audible[runs - 1] != loud) {
            g_assert_cmpuint(runs, <, max_runs);
            audible[runs] = loud;
            frames[runs++] = 0;
        }
        frames[runs - 1]++;
    }
    return runs;
}

/* What a looping wav input left in the ring, as frames from its start. */
typedef struct WavInput {
    unsigned lead;      /* silent frames before the first sample */
    unsigned heard;
    unsigned gaps;      /* silent frames after the first sample */
    unsigned longest;   /* and the longest run of them */
} WavInput;

/*
 * Record a steady input for 700 ms. With @late, an output already runs the
 * audio timer and the input opens just before a tick.
 */
static WavInput wav_input_run(const char *props, unsigned period_us, bool late)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-rad1-in-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *extra = g_strdup_printf("-audiodev wav,id=hostaudio,"
                                             "path=%s,input-path=%s,"
                                             "input-loop=on,timer-period=%u",
                                             out, in, period_us);
    g_autofree char *type = g_strdup_printf("sgi-rad1-audio,"
                                            "audiodev=hostaudio%s", props);
    static const uint8_t header[44] = {
        'R', 'I', 'F', 'F', 0x24, 0x10, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0, 0x44, 0xac, 0, 0,
        0x10, 0xb1, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0x10, 0, 0,
    };
    uint8_t wav[44 + 4096], ring[32768];
    unsigned frames = sizeof(ring) / 8, got = 0, run = 0;
    WavInput res = { 0 };
    uint64_t at;
    Rad r;

    memcpy(wav, header, sizeof(header));
    memset(wav + 44, 0x22, 4096);
    g_assert_true(g_file_set_contents(in, (char *)wav, sizeof(wav), NULL));

    r = rad_boot_with(type, extra);
    at = guest_alloc(&alloc, sizeof(ring));
    if (late) {
        chan_start(&r, &ANALOG_OUT, guest_alloc(&alloc, sizeof(ring)),
                   sizeof(ring));
        qtest_clock_step(r.qts, MS(59));
    }
    chan_start(&r, &ANALOG_IN, at, sizeof(ring));
    for (int i = 0; i < 100; i++) {
        unsigned now;

        qtest_clock_step(r.qts, MS(7));
        now = field(rd(&r, ANALOG_IN.pos_a), 18);
        qtest_memread(r.qts, at, ring, sizeof(ring));
        for (; got != now; got = (got + 1) & 0x3fff) {
            if (ldl_le_p(ring + got % frames * 8)) {
                res.heard++;
                run = 0;
            } else if (res.heard) {
                res.gaps++;
                res.longest = MAX(res.longest, ++run);
            } else {
                res.lead++;
            }
        }
    }
    rad_quit(&r);
    unlink(in);
    unlink(out);
    rmdir(dir);
    return res;
}

/*
 * A host input delivers in audio timer periods, behind the sample clock the
 * engine fills the ring at. The ring must still hold the input unbroken.
 */
static void test_wav_input_continuous(void)
{
    WavInput in = wav_input_run("", 20000, true);

    g_assert_cmpuint(in.heard, >, 16000);
    g_assert_cmpuint(in.gaps, ==, 0);
}

/* The same input with no hold has holes: the hold is what closes them. */
static void test_wav_input_hold_off(void)
{
    WavInput in = wav_input_run(",input-hold-ns=0", 20000, true);

    g_assert_cmpuint(in.heard, >, 16000);
    g_assert_cmpuint(in.lead, <, 2205);
    g_assert_cmpuint(in.gaps, >, 0);
}

/* A recording starts with the hold of silence, to a timer period. */
static void test_wav_input_hold_length(void)
{
    WavInput in = wav_input_run("", 10000, false);

    g_assert_cmpuint(in.lead, >=, 2205 - 8);
    g_assert_cmpuint(in.lead, <=, 2205 + 441 + 8);
    g_assert_cmpuint(in.gaps, ==, 0);

    in = wav_input_run(",input-hold-ns=100000000", 10000, false);
    g_assert_cmpuint(in.lead, >=, 4410 - 8);
    g_assert_cmpuint(in.lead, <=, 4410 + 441 + 8);
}

/*
 * A 30 ms timer is too slow for the wav backend's 1024-frame voice, so the
 * input falls steadily behind and the queue runs dry. Each shortfall is
 * padded alone, with no second hold.
 */
static void test_wav_input_slow_host(void)
{
    WavInput in = wav_input_run("", 30000, false);

    g_assert_cmpuint(in.heard, >, 16000);
    g_assert_cmpuint(in.gaps, >, 0);
    g_assert_cmpuint(in.longest, <, 441);
}

/*
 * A restarted input waits out a new hold, and none of the frames the last
 * recording left queued reaches it. The input is a ramp, so age shows.
 */
static void test_wav_input_restart(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-rad1-in-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.wav", NULL);
    g_autofree char *out = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *extra = g_strdup_printf("-audiodev wav,id=hostaudio,"
                                             "path=%s,input-path=%s", out, in);
    static const uint8_t header[44] = {
        'R', 'I', 'F', 'F', 0x24, 0, 1, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0, 0x44, 0xac, 0, 0,
        0x10, 0xb1, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 1, 0,
    };
    g_autofree uint8_t *wav = g_malloc(44 + 65536);
    uint8_t ring[32768];
    unsigned frames = sizeof(ring) / 8, lead = 0, from, to, i;
    uint32_t last, first = 0;
    uint64_t at;
    Rad r;

    memcpy(wav, header, sizeof(header));
    for (i = 0; i < 65536 / 4; i++) {
        stw_le_p(wav + 44 + i * 4, i + 1);
        stw_le_p(wav + 46 + i * 4, i + 1);
    }
    g_assert_true(g_file_set_contents(in, (char *)wav, 44 + 65536, NULL));

    r = rad_boot_with("sgi-rad1-audio,audiodev=hostaudio", extra);
    at = guest_alloc(&alloc, sizeof(ring));
    chan_start(&r, &ANALOG_IN, at, sizeof(ring));
    qtest_clock_step(r.qts, MS(80));
    chan_stop(&r, &ANALOG_IN);
    from = field(rd(&r, ANALOG_IN.pos_a), 18);
    qtest_memread(r.qts, at, ring, sizeof(ring));
    last = ldl_le_p(ring + (from - 1) % frames * 8) >> 8 & 0xffff;
    g_assert_cmpuint(last, >, 0);

    qtest_memset(r.qts, at, 0, sizeof(ring));
    chan_start(&r, &ANALOG_IN, at, sizeof(ring));
    qtest_clock_step(r.qts, MS(80));
    to = field(rd(&r, ANALOG_IN.pos_a), 18);
    qtest_memread(r.qts, at, ring, sizeof(ring));
    /* The restarted ring fills from its base. */
    for (i = 0; i < to - from && !first; i++) {
        first = ldl_le_p(ring + i * 8) >> 8 & 0xffff;
        lead += !first;
    }
    rad_quit(&r);
    unlink(in);
    unlink(out);
    rmdir(dir);

    g_assert_cmpuint(lead, >=, 2205 - 8);
    /* The 50 ms queued at the stop is more than this many frames. */
    g_assert_cmpuint(first, >, last + 1000);
}

/*
 * Muting silences the host's output, however set, and leaves the card
 * consuming at its own rate: its position moves as far in a muted phase.
 */
static void test_wav_mute(bool startup, const char *opts)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-rad1-mute-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.wav", NULL);
    g_autofree char *extra = g_strdup_printf("-audiodev wav,id=hostaudio,"
                                             "path=%s%s%s", path, opts,
                                             startup ? ",muted=on" : "");
    bool audible[8];
    size_t frames[8];
    uint32_t pos[4] = { 0 };
    uint8_t samples[4096];
    unsigned runs;
    uint64_t ring;
    QDict *response;
    Rad r;

    r = rad_boot_with("sgi-rad1-audio,audiodev=hostaudio", extra);
    ring = guest_alloc(&alloc, sizeof(samples));
    memset(samples, 0x5a, sizeof(samples));
    qtest_memwrite(r.qts, ring, samples, sizeof(samples));
    chan_start(&r, &ANALOG_OUT, ring, sizeof(samples));
    for (int phase = 0; phase < 3; phase++) {
        bool muted = startup ? true : phase == 1;

        if (!startup) {
            qtest_qmp_assert_success(r.qts,
                "{'execute':'qom-set','arguments':{'path':'/audiodevs/"
                "hostaudio','property':'muted','value':%i}}", muted);
        }
        response = qtest_qmp(r.qts,
            "{'execute':'qom-get','arguments':{'path':'/audiodevs/hostaudio',"
            "'property':'muted'}}");
        g_assert_true(qdict_get_bool(response, "return") == muted);
        qobject_unref(response);
        for (int i = 0; i < 20; i++) {
            qtest_clock_step(r.qts, MS(10));
        }
        pos[phase + 1] = field(rd(&r, ANALOG_OUT.pos_a), 18);
    }
    rad_quit(&r);

    runs = wav_runs(path, audible, frames, ARRAY_SIZE(audible));
    if (startup) {
        g_assert_cmpuint(runs, ==, 1);
        g_assert_false(audible[0]);
        g_assert_cmpuint(frames[0], >, 3 * 200 * 44100 / 1000 - 4410);
    } else {
        /* A short silent start, sound, the muted 200 ms, then sound. */
        g_assert_cmpuint(runs, ==, 4);
        g_assert_false(audible[0]);
        g_assert_cmpuint(frames[0], <, 100 * 44100 / 1000);
        g_assert_true(audible[1]);
        g_assert_false(audible[2]);
        g_assert_true(audible[3]);
        g_assert_cmpuint(frames[2], >, 100 * 44100 / 1000);
        g_assert_cmpuint(frames[0] + frames[1] + frames[2] + frames[3], >,
                         3 * 200 * 44100 / 1000 - 4410);
    }
    for (int phase = 1; phase < 3; phase++) {
        g_assert_cmpuint((pos[phase + 1] - pos[phase]) & 0x3fff, ==,
                         (pos[1] - pos[0]) & 0x3fff);
    }
    g_unlink(path);
    g_rmdir(dir);
}

static void test_wav_mute_runtime(void)
{
    test_wav_mute(false, "");
}

static void test_wav_mute_startup(void)
{
    test_wav_mute(true, "");
}

static void test_wav_mute_unmixed(void)
{
    test_wav_mute(false, ",out.mixing-engine=off");
}

#ifdef CONFIG_AUDIO_AAUDIO
static void test_aaudio_output_and_mute(void)
{
    g_autofree char *log = NULL, *text = NULL, *extra = NULL;
    g_auto(GStrv) lines = NULL;
    int fd = g_file_open_tmp("sgi-aaudio-trace-XXXXXX", &log, NULL);
    uint8_t samples[4096];
    uint64_t ring;
    unsigned active[3] = { 0, 0, 0 };
    unsigned phase_seen = 0;
    Rad r;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-audiodev aaudio,id=a -D %s "
                            "-trace aaudio_write", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    ring = guest_alloc(&alloc, sizeof(samples));
    memset(samples, 0x5a, sizeof(samples));
    qtest_memwrite(r.qts, ring, samples, sizeof(samples));
    chan_start(&r, &ANALOG_OUT, ring, sizeof(samples));
    for (int phase = 0; phase < 3; phase++) {
        if (phase == 1) {
            qtest_qmp_assert_success(r.qts,
                "{'execute':'qom-set','arguments':{'path':'/audiodevs/a',"
                "'property':'muted','value':true}}");
        } else if (phase == 2) {
            qtest_qmp_assert_success(r.qts,
                "{'execute':'qom-set','arguments':{'path':'/audiodevs/a',"
                "'property':'muted','value':false}}");
        }
        for (int i = 0; i < 20; i++) {
            qtest_clock_step(r.qts, MS(10));
            g_usleep(10000);
        }
    }
    {
        QDict *response = qtest_qmp(r.qts,
            "{'execute':'qom-get','arguments':{'path':'/audiodevs/a',"
            "'property':'output-state'}}");
        const char *state = qdict_get_try_str(response, "return");

        g_assert_nonnull(state);
        g_assert_cmpstr(state, !=, "idle");
        g_assert_cmpstr(state, !=, "unavailable");
        qobject_unref(response);
        response = qtest_qmp(r.qts,
            "{'execute':'qom-get','arguments':{'path':'/audiodevs/a',"
            "'property':'last-error'}}");
        g_assert_cmpstr(qdict_get_try_str(response, "return"), ==, "");
        qobject_unref(response);
    }
    rad_quit(&r);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        const char *at = strstr(lines[i], "aaudio_write ");
        int frames, written, muted, signal;
        unsigned long long underruns;

        if (at && sscanf(at, "aaudio_write frames %d written %d muted %d "
                         "signal %d underruns %llu",
                         &frames, &written, &muted, &signal, &underruns) == 5 &&
            muted >= 0 && muted <= 1 && written > 0) {
            if (muted) {
                g_assert_cmpint(signal, ==, 0);
            } else if (!signal) {
                continue;
            }
            if (phase_seen == 0 && muted) {
                phase_seen = 1;
            } else if (phase_seen == 1 && !muted) {
                phase_seen = 2;
            }
            active[phase_seen] += written;
        }
    }
    g_assert_cmpuint(active[0], >, 0);
    g_assert_cmpuint(active[1], >, 0);
    g_assert_cmpuint(active[2], >, 0);
    g_unlink(log);
}

static void test_aaudio_reconnect(void)
{
    const char *inject = g_getenv("QTEST_AAUDIO_INJECT");
    const char *preload = g_getenv("LD_PRELOAD");
    g_autofree char *saved = preload ? g_strdup(preload) : NULL;
    g_autofree char *combined = saved ? g_strconcat(saved, ":", inject, NULL) :
                                       g_strdup(inject);
    g_autofree char *log = NULL, *text = NULL, *extra = NULL;
    uint8_t samples[4096];
    int fd = g_file_open_tmp("sgi-aaudio-reconnect-XXXXXX", &log, NULL);
    bool disconnected = false, recovered = false;
    uint64_t ring;
    Rad r;

    g_assert_nonnull(inject);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_setenv("LD_PRELOAD", combined, true);
    extra = g_strdup_printf("-audiodev aaudio,id=a -D %s "
                            "-trace aaudio_write", log);
    r = rad_boot_with("sgi-rad1-audio,audiodev=a", extra);
    ring = guest_alloc(&alloc, sizeof(samples));
    memset(samples, 0x5a, sizeof(samples));
    qtest_memwrite(r.qts, ring, samples, sizeof(samples));
    chan_start(&r, &ANALOG_OUT, ring, sizeof(samples));
    for (int i = 0; i < 50 && !disconnected; i++) {
        QDict *response;
        const char *state;

        qtest_clock_step(r.qts, MS(10));
        response = qtest_qmp(r.qts,
            "{'execute':'qom-get','arguments':{'path':'/audiodevs/a',"
            "'property':'output-state'}}");
        state = qdict_get_try_str(response, "return");
        disconnected = state && !strcmp(state, "unavailable");
        qobject_unref(response);
        if (!disconnected) {
            g_usleep(1000);
        }
    }
    g_assert_true(disconnected);
    {
        QDict *response = qtest_qmp(r.qts,
            "{'execute':'qom-get','arguments':{'path':'/audiodevs/a',"
            "'property':'last-error'}}");
        const char *message = qdict_get_try_str(response, "return");
        g_assert_nonnull(message);
        g_assert_cmpstr(message, !=, "");
        qobject_unref(response);
    }
    g_usleep(600000);
    for (int i = 0; i < 50 && !recovered; i++) {
        QDict *response;
        const char *message;

        qtest_clock_step(r.qts, MS(10));
        response = qtest_qmp(r.qts,
            "{'execute':'qom-get','arguments':{'path':'/audiodevs/a',"
            "'property':'last-error'}}");
        message = qdict_get_try_str(response, "return");
        recovered = message && !*message;
        qobject_unref(response);
        if (!recovered) {
            g_usleep(10000);
        }
    }
    g_assert_true(recovered);
    for (int i = 0; i < 20; i++) {
        qtest_clock_step(r.qts, MS(10));
        g_usleep(10000);
    }
    rad_quit(&r);
    if (saved) {
        g_setenv("LD_PRELOAD", saved, true);
    } else {
        g_unsetenv("LD_PRELOAD");
    }
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "muted 0 signal 1"));
    g_unlink(log);
}
#endif

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/sgi-rad1-pci/config-identity", test_config_identity);
    qtest_add_func("/sgi-rad1-pci/bar0", test_bar0);
    qtest_add_func("/sgi-rad1-pci/startup-board13", test_startup_board13);
    qtest_add_func("/sgi-rad1-pci/startup-board12-values",
                   test_startup_board12_values);
    qtest_add_func("/sgi-rad1-pci/digital-only", test_digital_only);
    qtest_add_func("/sgi-rad1-pci/clock-registers", test_clock_registers);
    qtest_add_func("/sgi-rad1-pci/no-mux-word", test_no_mux_word);
    qtest_add_func("/sgi-rad1-pci/ust", test_ust);
    qtest_add_func("/sgi-rad1-pci/status-oneshot", test_status_oneshot);
    qtest_add_func("/sgi-rad1-pci/status-64bit", test_status_64bit);
    qtest_add_func("/sgi-rad1-pci/bus-master-gate", test_bus_master_gate);
    qtest_add_func("/sgi-rad1-pci/status-continuous",
                   test_status_continuous);
    qtest_add_func("/sgi-rad1-pci/status-batched-ust",
                   test_status_batched_ust);
    qtest_add_func("/sgi-rad1-pci/status-batched-tick",
                   test_status_batched_tick);
    qtest_add_func("/sgi-rad1-pci/status-batched-catch-up",
                   test_status_batched_catch_up);
    qtest_add_func("/sgi-rad1-pci/status-stall-within-ring",
                   test_status_stall_within_ring);
    qtest_add_func("/sgi-rad1-pci/status-stall-ring",
                   test_status_stall_ring);
    qtest_add_func("/sgi-rad1-pci/status-stall-rings",
                   test_status_stall_rings);
    qtest_add_func("/sgi-rad1-pci/positions", test_positions);
    qtest_add_func("/sgi-rad1-pci/wav-input-continuous",
                   test_wav_input_continuous);
    qtest_add_func("/sgi-rad1-pci/wav-input-hold-off",
                   test_wav_input_hold_off);
    qtest_add_func("/sgi-rad1-pci/wav-input-hold-length",
                   test_wav_input_hold_length);
    qtest_add_func("/sgi-rad1-pci/wav-input-slow-host",
                   test_wav_input_slow_host);
    qtest_add_func("/sgi-rad1-pci/wav-input-restart",
                   test_wav_input_restart);
    qtest_add_func("/sgi-rad1-pci/subcode-positions", test_subcode_positions);
    qtest_add_func("/sgi-rad1-pci/audio-out-trace", test_audio_out_trace);
    qtest_add_func("/sgi-rad1-pci/ring-stale-trace", test_ring_stale_trace);
    qtest_add_func("/sgi-rad1-pci/audio-out-queue", test_audio_out_queue);
    qtest_add_func("/sgi-rad1-pci/audio-out-stop-drains",
                   test_audio_out_stop_drains);
    qtest_add_func("/sgi-rad1-pci/audio-out-reset-drops-queue",
                   test_audio_out_reset_drops_queue);
    qtest_add_func("/sgi-rad1-pci/audio-out-discard-trace",
                   test_audio_out_discard_trace);
    qtest_add_func("/sgi-rad1-pci/audio-out-migration-discard",
                   test_audio_out_migration_discard);
    qtest_add_func("/sgi-rad1-pci/audio-out-wav-mute",
                   test_wav_mute_runtime);
    qtest_add_func("/sgi-rad1-pci/audio-out-wav-mute-startup",
                   test_wav_mute_startup);
    qtest_add_func("/sgi-rad1-pci/audio-out-wav-mute-unmixed",
                   test_wav_mute_unmixed);
#ifdef CONFIG_AUDIO_AAUDIO
    qtest_add_func("/sgi-rad1-pci/aaudio-output-and-mute",
                   test_aaudio_output_and_mute);
    if (g_getenv("QTEST_AAUDIO_INJECT")) {
        qtest_add_func("/sgi-rad1-pci/aaudio-reconnect",
                       test_aaudio_reconnect);
    }
#endif
    qtest_add_func("/sgi-rad1-pci/reset", test_reset);
    qtest_add_func("/sgi-rad1-pci/migration", test_migration);

    return g_test_run();
}
