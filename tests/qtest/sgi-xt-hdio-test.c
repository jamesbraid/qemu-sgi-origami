/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * HD I/O board (XT-HDIO) on an Origin 2000: its identity, the register offsets
 * that differ from the DM3, FPGA loading, one transfer on each pipe, interrupts
 * and the picture. Expectations come from
 * docs/system/mips/sgi/hardware/xt-hdio.rst; octane-xt-digvid-test.c covers
 * the code this board shares with the DM2.
 */

#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-test.h"

#define WINDOW(w)       (SPACE_IO + (uint64_t)(w) * 0x1000000)
#define HUB_WIDGET      9
#define HUB_INT_UPPER   0x8000
#define HUB_INT_LOWER   0x01800090

#define XG_ID           0x04
#define XG_CONTROL      0x24
#define XG_DEST_UPPER   0x34
#define XG_DEST_LOWER   0x3c
#define XG_VECTORS      0x5c
#define XG_CONFIG       0x64
#define XG_ERROR        0x6c
#define XG_NIC_PROM     0x98
#define MAP(addr)       (0x100000 + 4 * ((addr) >> 14))
#define MAP_VALID(host) ((1u << 29) | (uint32_t)((host) >> 14) << 2)
#define FPGA            0x120000
#define GIF_RESET       0x800004
#define GIF_SELECT      0x80000c
#define GIF_ID          0x800064
#define GIF_COUNTER     0x80006c
#define OUT_ENABLE      0x80200c
#define IN_ENABLE       0x80180c
#define OUT_RASTER      0x802014

/* By pipe: 0 the output, 1 the input. */
static const uint32_t ctl[] = { 0x800014, 0x80002c };
static const uint32_t first[] = { 0x80001c, 0x800034 };
static const uint32_t raster[] = { 0x800024, 0x80003c };
static const uint32_t ring_ptr[] = { 0x800054, 0x800044 };
static const uint32_t start_word[] = { 0x80005c, 0x80004c };
static const uint32_t shadow[] = { 0xea040, 0xa040 };
static const uint32_t slots[] = { 0x4000000, 0 };
static const uint32_t rings[] = { 0x8000000, 0x9000000 };
static const unsigned vectors[] = { 42, 41 };

#define CTL_RUN         0x10000
#define CTL_INTERLEAVED (1u << 9)
#define RASTER_PROG     (1u << 25)

#define RING_HOST(p)    (UINT64_C(0x4000000) + (p) * 0x4000)
#define DATA_HOST(p)    (UINT64_C(0x5000000) + (p) * UINT64_C(0x1000000))

static QTestState *qts;
static unsigned widget;

static uint32_t rd(uint32_t off)
{
    return qtest_readl(qts, WINDOW(widget) + off);
}

static void wr(uint32_t off, uint32_t value)
{
    qtest_writel(qts, WINDOW(widget) + off, value);
}

static uint32_t ram_l(uint64_t addr)
{
    uint8_t b[4];

    qtest_memread(qts, addr, b, sizeof(b));
    return ldl_be_p(b);
}

static void ram_set_l(uint64_t addr, uint32_t value)
{
    uint8_t b[4];

    stl_be_p(b, value);
    qtest_memwrite(qts, addr, b, sizeof(b));
}

static bool pending(unsigned vector)
{
    uint8_t b[8];

    g_assert_true(qtest_memread_cpu(qts, 0, HUB_LOCAL + PI_INT_PEND0, b,
                                    sizeof(b)));
    return ldq_be_p(b) & (UINT64_C(1) << vector);
}

static void clear_pending(unsigned vector)
{
    uint8_t b[8];

    stq_be_p(b, vector);
    g_assert_true(qtest_memwrite_cpu(qts, 0, HUB_LOCAL + 0x90, b, sizeof(b)));
}

static void start_args(const char *args)
{
    qts = qtest_initf("-M origin2000 -display none %s", args);
    for (widget = 8; widget < 16; widget++) {
        /* A graphics pipe has the same part and subsystem 0. */
        if (((rd(XG_ID) >> 12) & 0xffff) == 0xc102 &&
            (rd(XG_CONFIG) & 7) == 1) {
            return;
        }
    }
    g_assert_not_reached();
}

static void start(const char *extra)
{
    g_autofree char *args = g_strdup_printf(
        "%s -device sgi-xt-hdio,id=hdio,slot=io2%s",
        *extra == ',' ? "" : extra, *extra == ',' ? extra : "");

    start_args(args);
}

/* Skip the two million stores of the GIF's own load. */
static void load_gif(void)
{
    wr(FPGA, 0x100);
    g_assert_cmphex(rd(FPGA) & 3, ==, 2);
    qtest_qmp_assert_success(qts, "{'execute':'qom-set','arguments':{"
                             "'path':'/machine/module0/hdio','property':"
                             "'x-test-gif-loaded','value':true}}");
    g_assert_cmphex(rd(FPGA) & 1, ==, 1);
}

/* A byte of the GIF's image is eight clocks, its bit 8. */
static void clock_gif(unsigned bytes)
{
    for (unsigned i = 0; i < bytes * 8; i++) {
        wr(FPGA, 0x200);
        wr(FPGA, 0x300);
    }
}

/* XG initialisation and GIF initialisation, as the driver does them. */
static void bring_up(void)
{
    wr(XG_CONTROL, 0x3200 | widget | (HUB_WIDGET << 22));
    wr(XG_DEST_UPPER, (HUB_WIDGET << 16) | HUB_INT_UPPER);
    wr(XG_DEST_LOWER, HUB_INT_LOWER);
    wr(XG_VECTORS, 0x20100 | vectors[1] | (vectors[0] << 9) | (40 << 18));
    load_gif();
    wr(XG_CONTROL, rd(XG_CONTROL) | (1u << 17));
    for (unsigned p = 0; p < 2; p++) {
        wr(ctl[p], 0);
        wr(MAP(rings[p]), MAP_VALID(RING_HOST(p)));
        wr(ring_ptr[p], 0);
        for (unsigned i = 0; i < 16; i++) {
            ram_set_l(RING_HOST(p) + i * 0x80 + 4, 0);
        }
        wr(ctl[p], shadow[p]);
    }
    wr(GIF_COUNTER, 0);
    wr(GIF_RESET, 0);
}

static void map_slot(unsigned p, unsigned slot, unsigned pages)
{
    for (unsigned i = 0; i < pages; i++) {
        wr(MAP(slots[p] + slot * 0x1000000 + i * 0x4000),
           MAP_VALID(DATA_HOST(p) + i * 0x4000));
    }
}

static uint32_t flags(unsigned p, unsigned entry)
{
    return ram_l(RING_HOST(p) + entry * 0x80 + 4);
}

static bool nic_slot(unsigned pulse, unsigned sample)
{
    wr(XG_NIC_PROM, (pulse << 10) | (sample << 2));
    return rd(XG_NIC_PROM) & 1;
}

static void nic_write(uint8_t byte)
{
    for (unsigned i = 0; i < 8; i++) {
        if (byte & (1 << i)) {
            nic_slot(6, 13);
        } else {
            nic_slot(80, 30);
        }
    }
}

/* One walk of the ROM search, taking the 1 branch at bit @turn. */
static uint64_t nic_search(int turn)
{
    uint64_t rom = 0;

    g_assert_false(nic_slot(520, 65));
    nic_write(0xf0);
    for (int bit = 0; bit < 64; bit++) {
        bool one = nic_slot(6, 13), zero = nic_slot(6, 13);
        bool take = one == zero ? bit == turn : one;

        g_assert_false(one && zero);
        if (take) {
            rom |= UINT64_C(1) << bit;
            nic_slot(6, 13);
        } else {
            nic_slot(80, 30);
        }
    }
    return rom;
}

static void nic_record(uint64_t rom, uint8_t rec[64])
{
    static const uint8_t read_from_0[] = { 0xf0, 0, 0 };

    memset(rec, 0, 64);
    g_assert_false(nic_slot(520, 65));
    nic_write(0x55);
    for (unsigned i = 0; i < 8; i++) {
        nic_write(rom >> (8 * i));
    }
    for (unsigned i = 0; i < sizeof(read_from_0); i++) {
        nic_write(read_from_0[i]);
    }
    for (unsigned i = 0; i < 64 * 8; i++) {
        rec[i / 8] |= nic_slot(6, 13) << (i % 8);
    }
}

/* "The identity a board must present": the board and its daughtercard. */
static void test_identity(void)
{
    uint64_t rom[2];
    uint8_t rec[64];
    unsigned main_part;

    start("");
    g_assert_cmpuint((rd(XG_ID) >> 1) & 0x7ff, ==, 0x2aa);
    g_assert_cmphex(rd(XG_ERROR), ==, 0);
    rom[0] = rom[1] = nic_search(-1);
    for (int bit = 0; bit < 64 && rom[1] == rom[0]; bit++) {
        rom[1] = nic_search(bit);
    }
    g_assert_cmphex(rom[0], !=, rom[1]);
    nic_record(rom[0], rec);
    main_part = memcmp(rec + 21, "030-1282-", 9) ? 1 : 0;
    nic_record(rom[main_part], rec);
    g_assert_cmpmem(rec + 21, 9, "030-1282-", 9);
    g_assert_cmpmem(rec + 48, 5, "HDTV1", 5);
    nic_record(rom[!main_part], rec);
    g_assert_cmpmem(rec + 21, 9, "030-1382-", 9);
    g_assert_cmpmem(rec + 35, 3, "004", 3);
    g_assert_cmpmem(rec + 48, 12, "HDTV_GENLOCK", 12);
    qtest_quit(qts);
}

#define GENLOCK_DATA    0x803804
#define GENLOCK_INDEX   0x80380c

static uint8_t genlock_rd(uint8_t index)
{
    wr(GENLOCK_INDEX, index);
    rd(GENLOCK_DATA);           /* the first read only starts the cycle */
    g_assert_cmphex(rd(GENLOCK_INDEX) & 1, ==, 1);
    return rd(GENLOCK_DATA);
}

static void genlock_wr(uint8_t index, uint8_t value)
{
    wr(GENLOCK_INDEX, index);
    wr(GENLOCK_DATA, value);
}

/* A byte is done when bit 7 falls. */
static void i2c_done(void)
{
    g_assert_cmphex(genlock_rd(129) & 0x80, ==, 0);
}

static uint16_t i2c_word(uint8_t part, uint8_t at)
{
    uint8_t hi, lo;

    g_assert_cmphex(genlock_rd(129) & 1, ==, 1);        /* bus free */
    genlock_wr(128, part << 1);
    genlock_wr(129, 0xc5);
    i2c_done();
    genlock_wr(128, at);
    i2c_done();
    genlock_wr(129, 0xc3);
    genlock_wr(128, part << 1 | 1);
    genlock_wr(129, 0xc5);
    i2c_done();
    genlock_rd(128);            /* the address byte */
    i2c_done();
    genlock_wr(129, 0x40);      /* no acknowledge after the next one */
    hi = genlock_rd(128);
    i2c_done();
    genlock_wr(129, 0xc3);
    lo = genlock_rd(128);
    return hi << 8 | lo;
}

/* "The genlock daughtercard". */
static void test_genlock(void)
{
    static const uint8_t set_up[][2] = {
        { 129, 0x80 }, { 128, 0x55 }, { 129, 0xa0 }, { 128, 0x14 },
        { 129, 0xc1 },
    };

    start("");
    bring_up();
    genlock_wr(1, 0x0a);
    genlock_wr(19, 0x28);
    g_assert_cmphex(genlock_rd(1), ==, 0x0a);
    g_assert_cmphex(genlock_rd(19), ==, 0x28);
    /* The phase difference is 0, and index 12 has a locked reference. */
    for (unsigned i = 12; i < 15; i++) {
        genlock_wr(i, 0xa0);
    }
    wr(GENLOCK_INDEX, 13);
    g_assert_cmphex(rd(GENLOCK_INDEX) & 2, ==, 2);
    g_assert_cmphex(rd(GENLOCK_DATA), ==, 0);
    g_assert_cmphex(genlock_rd(14), ==, 0);
    g_assert_cmphex(genlock_rd(12) & 0xc, ==, 0xc);

    for (unsigned i = 0; i < ARRAY_SIZE(set_up); i++) {
        genlock_wr(set_up[i][0], set_up[i][1]);
    }
    for (unsigned i = 0; i < 3; i++) {
        uint8_t at = 0x40 + 0x20 * i;

        g_assert_cmphex(i2c_word(0x50, 8 + 2 * i), ==, at << 8 | at);
        g_assert_cmphex(i2c_word(0x50, at), ==, 0xf7cc);
    }
    /* The clock chip takes its nine registers. */
    genlock_wr(128, 0x26 << 1);
    genlock_wr(129, 0xc5);
    i2c_done();
    for (unsigned i = 0; i < 10; i++) {
        genlock_wr(128, i);
        i2c_done();
        g_assert_cmphex(genlock_rd(129) & 8, ==, 0);    /* acknowledged */
    }
    genlock_wr(129, 0xc3);
    g_assert_cmphex(i2c_word(0x26, 7), ==, 0x0809);
    qtest_quit(qts);
}

/* A write to a sync register ends in one sync gained entry for the output. */
static void test_sync_gained(void)
{
    start("");
    bring_up();
    genlock_wr(1, 0x0a);
    genlock_wr(19, 0x28);
    qtest_clock_step(qts, 5 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    genlock_wr(7, 1);
    qtest_clock_step(qts, 1500 * 1000);
    genlock_wr(18, 1);
    qtest_clock_step(qts, 1500 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0xd);
    g_assert_true(pending(vectors[0]));
    qtest_clock_step(qts, 20 * 1000 * 1000);
    g_assert_cmphex(flags(0, 1), ==, 0);
    g_assert_cmphex(flags(1, 0), ==, 0);
    /* Each later run of writes ends in another, unless a reset stops it. */
    genlock_wr(12, 1);
    qtest_clock_step(qts, 3 * 1000 * 1000);
    g_assert_cmphex(flags(0, 1), ==, 0xd);
    genlock_wr(15, 1);
    qtest_system_reset(qts);
    bring_up();
    qtest_clock_step(qts, 5 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    qtest_quit(qts);
}

/* Without the card: one part on the wire, and its registers read 0. */
static void test_no_genlock(void)
{
    uint64_t rom;

    start_args("-device '{\"driver\":\"sgi-xt-hdio\",\"id\":\"hdio\","
               "\"slot\":\"io2\",\"other-identity-parts\":[]}'");
    bring_up();
    rom = nic_search(-1);
    for (int bit = 0; bit < 64; bit++) {
        g_assert_cmphex(nic_search(bit), ==, rom);
    }
    genlock_wr(7, 0x0a);
    qtest_clock_step(qts, 5 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    g_assert_cmphex(rd(GENLOCK_INDEX), ==, 0);
    g_assert_cmphex(rd(GENLOCK_DATA), ==, 0);
    qtest_quit(qts);
}

/* "FPGA loading": DONE comes with the last byte, then the registers work. */
static void test_fpga_load(void)
{
    static const struct {
        uint8_t select, done;
        uint32_t port, bytes;
    } fpgas[] = {
        { 0x40, 14, 0x883804, 35428 }, { 0x08, 12, 0x882004, 104066 },
        { 0x20, 8, 0x803004, 218976 }, { 0x02, 4, 0x881004, 104066 },
        { 0x04, 10, 0x881804, 104066 }, { 0x01, 2, 0x880804, 104066 },
        { 0x10, 6, 0x802804, 218976 },
    };

    start("");
    if (g_test_thorough()) {
        wr(FPGA, 0x100);
        clock_gif(126865);
        g_assert_cmphex(rd(FPGA) & 3, ==, 2);
        clock_gif(1);
        g_assert_cmphex(rd(FPGA) & 3, ==, 3);
    }
    load_gif();
    g_assert_cmphex(rd(GIF_ID) >> 8, ==, 0x474946);
    for (unsigned i = 0; i < ARRAY_SIZE(fpgas); i++) {
        uint32_t ready = fpgas[i].port & ~0x80000;

        wr(GIF_SELECT, fpgas[i].select | 0x80);
        wr(GIF_SELECT, fpgas[i].select);
        wr(GIF_SELECT, fpgas[i].select | 0x80);
        g_assert_cmphex((rd(FPGA) >> fpgas[i].done) & 3, ==, 2);
        g_assert_cmphex(rd(ready) & 0x80, ==, 0x80);
        /* The long images take too many stores for a quick run. */
        if (fpgas[i].bytes > 40000 && !g_test_thorough()) {
            continue;
        }
        for (unsigned n = 1; n < fpgas[i].bytes; n++) {
            wr(fpgas[i].port, n & 0xff);
        }
        g_assert_cmphex((rd(FPGA) >> fpgas[i].done) & 3, ==, 2);
        wr(fpgas[i].port, 0xff);
        g_assert_cmphex((rd(FPGA) >> fpgas[i].done) & 3, ==, 3);
    }
    if (g_test_thorough()) {
        g_assert_cmphex(rd(FPGA), ==, 0xffff);
        wr(GIF_SELECT, 0);
        wr(0x801804, 0x1234);
        g_assert_cmphex(rd(0x801804), ==, 0x1234);
        wr(0x802804, 0x55);
        g_assert_cmphex(rd(0x802804), ==, 0x55);
    }
    qtest_quit(qts);
}

/* "GIF DMA block": the offsets that are not the DM3's. */
static void test_registers(void)
{
    start("");
    /* The IP35 PROM stores a control word here before any load. */
    wr(raster[0], 0x0f00320d);
    bring_up();
    g_assert_cmphex(rd(raster[0]), ==, 0);
    for (unsigned p = 0; p < 2; p++) {
        g_assert_cmphex(rd(ctl[p]), ==, shadow[p]);
        wr(first[p], 0x123458);
        g_assert_cmphex(rd(first[p]), ==, 0x123458);
        wr(raster[p], 0x21c3c0 | RASTER_PROG);
        g_assert_cmphex(rd(raster[p]), ==, 0x21c3c0 | RASTER_PROG);
    }
    wr(GIF_COUNTER, 0x100);
    g_assert_cmphex(rd(GIF_COUNTER), >=, 0x100);
    qtest_quit(qts);
}

/*
 * 1080i at 59.94 fields a second in interleaved frames, over a cable: one
 * entry and one interrupt a frame on each pipe, and the output's bytes in the
 * input's buffer.
 */
static void test_loopback(void)
{
    uint8_t sent[256], got[256];

    for (unsigned i = 0; i < sizeof(sent); i++) {
        sent[i] = i * 7 + 3;
    }
    start(",x-loopback=on");
    bring_up();
    wr(OUT_RASTER, (1124 << 12) | 2199);
    for (unsigned p = 0; p < 2; p++) {
        wr(raster[p], (540 << 12) | 960);
        wr(first[p], 0);
        wr(start_word[p], 0);
        map_slot(p, 0, 2);
    }
    qtest_memwrite(qts, DATA_HOST(0), sent, sizeof(sent));
    for (unsigned p = 0; p < 2; p++) {
        uint32_t c = shadow[p] | CTL_RUN | CTL_INTERLEAVED;

        wr(ctl[p], c);
        wr(ctl[p], c | 1);
        g_assert_cmphex(rd(ctl[p]), ==, c | 1);
        wr(p ? IN_ENABLE : OUT_ENABLE, 1);
    }
    /* The cable brings the input its signal: bit 5 with bit 2 clear. */
    g_assert_cmphex(flags(1, 0), ==, 0x21);
    clear_pending(vectors[1]);
    qtest_clock_step(qts, 33 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0x183);
    g_assert_cmphex(flags(0, 1), ==, 0);
    g_assert_cmphex(flags(1, 1), ==, 0x183);
    g_assert_true(pending(vectors[0]));
    g_assert_true(pending(vectors[1]));
    g_assert_cmphex(rd(ctl[0]) & 0xf, ==, 0);
    qtest_memread(qts, DATA_HOST(1), got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), sent, sizeof(sent));
    /* The cable loses its signal when the output stops. */
    wr(OUT_ENABLE, 0);
    g_assert_cmphex(flags(1, 2), ==, 0x25);
    g_assert_cmphex(rd(XG_ERROR), ==, 0);
    qtest_quit(qts);
}

/* Separate fields: an entry each, bit 1 naming the first of a frame. */
static void test_fields(void)
{
    start("");
    bring_up();
    wr(OUT_RASTER, (1124 << 12) | 2199);
    wr(raster[0], (540 << 12) | 960);
    map_slot(0, 0, 1);
    map_slot(0, 1, 1);
    wr(ctl[0], shadow[0] | CTL_RUN | 1);
    wr(ctl[0], shadow[0] | CTL_RUN | 2);
    wr(OUT_ENABLE, 1);
    qtest_clock_step(qts, 17 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0x183);
    g_assert_true(pending(vectors[0]));
    g_assert_false(pending(vectors[1]));
    qtest_clock_step(qts, 17 * 1000 * 1000);
    g_assert_cmphex(flags(0, 1), ==, 0x281);
    /* The third is a first field; the two words start ring and count again. */
    qtest_clock_step(qts, 17 * 1000 * 1000);
    g_assert_cmphex(flags(0, 2), ==, 0x83);
    ram_set_l(RING_HOST(0) + 4, 0);
    wr(ring_ptr[0], 0);
    wr(start_word[0], 0);
    qtest_clock_step(qts, 17 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0x83);
    g_assert_cmphex(flags(0, 3), ==, 0);
    qtest_quit(qts);
}

/*
 * Fields that fall due while the host is busy all come once it is not, half a
 * period apart, so that a capture misses none.
 */
static void test_late_fields(void)
{
    unsigned n = 0;

    start("");
    bring_up();
    wr(OUT_RASTER, (1124 << 12) | 2199);
    wr(raster[0], (540 << 12) | 960);
    wr(OUT_ENABLE, 1);
    qtest_clock_step(qts, 17 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), !=, 0);
    qtest_clock_timers(qts, false);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmphex(flags(0, 1), ==, 0);
    qtest_clock_timers(qts, true);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(flags(0, 1), !=, 0);
    g_assert_cmphex(flags(0, 2), ==, 0);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    for (unsigned i = 1; i < 16; i++) {
        n += flags(0, i) != 0;
    }
    g_assert_cmpuint(n, ==, 12);        /* of 16.7 ms, in 217 ms */
    qtest_quit(qts);
}

/* After a longer stall the schedule moves on, to 250 ms before the present. */
static void test_long_stall(void)
{
    uint32_t stamp[4], field;

    start("");
    bring_up();
    wr(OUT_RASTER, (1124 << 12) | 2199);
    wr(raster[0], (540 << 12) | 960);
    wr(OUT_ENABLE, 1);
    qtest_clock_step(qts, 34 * 1000 * 1000);
    qtest_clock_timers(qts, false);
    qtest_clock_step(qts, 1000 * 1000 * 1000);
    qtest_clock_timers(qts, true);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex(flags(0, i), !=, 0);
        stamp[i] = ram_l(RING_HOST(0) + i * 0x80) & 0xffffff;
    }
    field = stamp[1] - stamp[0];
    g_assert_cmpuint(stamp[2] - stamp[1], <=, field + 1);
    /* From 50 ms to 784 ms is 44 fields. */
    g_assert_cmpuint((stamp[3] - stamp[2]) / field, >=, 43);
    g_assert_cmpuint((stamp[3] - stamp[2]) / field, <=, 45);
    qtest_quit(qts);
}

/* A store to the counter gives up late fields: all would read its base. */
static void test_late_counter(void)
{
    uint32_t stamp[3];

    start("");
    bring_up();
    wr(OUT_RASTER, (1124 << 12) | 2199);
    wr(raster[0], (540 << 12) | 960);
    wr(OUT_ENABLE, 1);
    qtest_clock_timers(qts, false);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    qtest_clock_timers(qts, true);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(flags(0, 0), !=, 0);
    wr(GIF_COUNTER, 0);
    qtest_clock_step(qts, 60 * 1000 * 1000);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_cmphex(flags(0, i + 1), !=, 0);
        stamp[i] = ram_l(RING_HOST(0) + (i + 1) * 0x80) & 0xffffff;
    }
    g_assert_cmphex(stamp[0], ==, 0);
    g_assert_cmpuint(stamp[1], >, 0);
    g_assert_cmpint(abs((int)(stamp[2] - 2 * stamp[1])), <=, 1);
    qtest_quit(qts);
}

/* A raster no format has must not make the field timer run without pause. */
static void test_short_raster(void)
{
    start("");
    bring_up();
    wr(OUT_RASTER, 0x1001);
    wr(raster[0], (540 << 12) | 960);
    wr(OUT_ENABLE, 1);
    qtest_clock_step(qts, 16 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0x83);
    qtest_quit(qts);
}

/*
 * Four lines over the cable. A start at the last line, or at the last but one
 * of two woven fields, sends or stores the buffer upwards; any other start
 * moves it.
 */
static void check_lines(bool weave, uint32_t out_start, uint32_t in_start,
                        bool turned)
{
    const uint32_t line = 16, lines = 4, last = (lines - 1) * line;
    bool out_up = out_start == last || (weave && out_start == last - line);
    bool in_up = in_start == last || (weave && in_start == last - line);
    uint32_t from = out_up ? 0 : out_start;
    uint32_t to = in_up ? 0 : in_start;
    uint8_t sent[64], got[64];

    for (unsigned i = 0; i < sizeof(sent); i++) {
        sent[i] = i;
    }
    start(",x-loopback=on");
    bring_up();
    wr(first[0], out_start);
    wr(first[1], in_start);
    for (unsigned p = 0; p < 2; p++) {
        wr(raster[p], weave ? (lines / 2 << 12) | (line / 4) :
                              (lines << 12) | (line / 4) | RASTER_PROG);
        map_slot(p, 0, 1);
    }
    qtest_memwrite(qts, DATA_HOST(0) + from, sent, sizeof(sent));
    for (unsigned p = 0; p < 2; p++) {
        wr(ctl[p], shadow[p] | CTL_RUN | CTL_INTERLEAVED | 1);
    }
    wr(OUT_ENABLE, 1);
    wr(IN_ENABLE, 1);
    qtest_clock_step(qts, 70 * 1000 * 1000);
    qtest_memread(qts, DATA_HOST(1) + to, got, sizeof(got));
    for (unsigned y = 0; y < lines; y++) {
        unsigned src = turned ? lines - 1 - y : y;

        g_assert_cmpmem(got + y * line, line, sent + src * line, line);
    }
    qtest_quit(qts);
}

static void test_starts(void)
{
    check_lines(false, 48, 0, true);
    check_lines(false, 0, 48, true);
    check_lines(false, 48, 48, false);
    check_lines(false, 64, 0, false);
    /* Inferno captures 1920x1080 interlaced to line 1078. */
    check_lines(true, 48, 0, true);
    check_lines(true, 32, 0, true);
    check_lines(true, 0, 32, true);
    check_lines(true, 32, 32, false);
}

/* A source's interlaced picture goes upwards to the last line but one. */
static void test_source_flip(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-xt-hdio-XXXXXX", NULL);
    g_autofree char *path = g_strdup_printf("%s/in.y4m", dir);
    g_autofree char *args = g_strdup_printf(
        "-device sgi-video-file-source,id=in,path=%s,lockstep=on,loop=on "
        "-global sgi-xt-hdio.in-source=in "
        "-global sgi-xt-hdio.x-packing=444_8", path);
    const uint32_t line = 1280 * 3;
    GString *file = g_string_new("YUV4MPEG2 W1280 H4 F30000:1001 It A1:1 C422\n"
                                 "FRAME\n");
    uint8_t got[4];

    for (unsigned y = 0; y < 4; y++) {
        for (unsigned x = 0; x < 1280; x++) {
            g_string_append_c(file, 40 + y * 40);
        }
    }
    for (unsigned i = 0; i < 1280 * 4; i++) {
        g_string_append_c(file, (char)128);
    }
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    start(args);
    bring_up();
    wr(first[1], 2 * line);
    wr(raster[1], (2 << 12) | (line / 4));
    map_slot(1, 0, 1);
    wr(ctl[1], shadow[1] | CTL_RUN | CTL_INTERLEAVED | 1);
    wr(IN_ENABLE, 1);
    qtest_clock_step(qts, 70 * 1000 * 1000);
    for (unsigned y = 0; y < 4; y++) {
        qtest_memread(qts, DATA_HOST(1) + y * line, &got[y], 1);
    }
    g_assert_cmpuint(got[0], >, got[1]);
    g_assert_cmpuint(got[1], >, got[2]);
    g_assert_cmpuint(got[2], >, got[3]);
    g_assert_cmpuint(got[3], >, 0);
    qtest_quit(qts);
    unlink(path);
    rmdir(dir);
    g_string_free(file, true);
}

/* The first field ends within the 20 us after @before_us. */
static void check_rate(const char *extra, uint32_t samples, unsigned before_us)
{
    start(extra);
    bring_up();
    wr(OUT_RASTER, (1124 << 12) | (samples - 1));
    wr(raster[0], (1080 << 12) | 960 | RASTER_PROG);
    wr(OUT_ENABLE, 1);
    qtest_clock_step(qts, before_us * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    qtest_clock_step(qts, 20 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0x83);
    qtest_quit(qts);
}

/* 25p from 2640 samples, then 24p at both pixel clocks. */
static void test_rates(void)
{
    check_rate("", 2640, 39990);
    check_rate("", 2750, 41700);
    check_rate(",x-integer-rate=on", 2750, 41660);
}

/* An invalid entry is error cause bit 13, and the slot is aborted. */
static void test_invalid_map(void)
{
    start("");
    bring_up();
    wr(raster[0], (540 << 12) | 960);
    wr(MAP(slots[0]), 1u << 28);
    wr(ctl[0], shadow[0] | CTL_RUN | 1);
    qtest_clock_step(qts, 40 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0) & 0x1100, ==, 0x1000);
    g_assert_cmphex(rd(XG_ERROR), ==, 1u << 13);
    g_assert_true(pending(40));
    /* The error handler resets the widget before it reads the cause. */
    qtest_set_irq_in(qts, "/machine/module0/hdio", "link-reset", 0, 1);
    g_assert_cmphex(rd(XG_ERROR), ==, 1u << 13);
    g_assert_cmphex(rd(0x94), ==, (slots[0] >> 14) * 4);
    wr(XG_ERROR, 1u << 13);
    g_assert_cmphex(rd(XG_ERROR), ==, 0);
    qtest_quit(qts);
}

/* The sink converts and writes on its own thread. */
static void sink_wait(int64_t written)
{
    for (int i = 0; i < 50000; i++) {
        QDict *r = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                             "{'path':'/machine/peripheral/rec',"
                             "'property':'written'}}");
        int64_t v = qdict_get_int(r, "return");

        qobject_unref(r);
        if (v >= written) {
            return;
        }
        g_usleep(200);
    }
    g_assert_not_reached();
}

/* The raster word and the output raster give the picture its size and rate. */
static void test_picture(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-xt-hdio-XXXXXX", NULL);
    g_autofree char *path = g_strdup_printf("%s/out.y4m", dir);
    g_autofree char *args = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s "
        "-global sgi-xt-hdio.out-sink=rec", path);
    g_autofree char *text = NULL;

    start(args);
    bring_up();
    wr(OUT_RASTER, (749 << 12) | 1649);
    wr(raster[0], (720 << 12) | 640 | RASTER_PROG);
    map_slot(0, 0, 113);
    wr(ctl[0], shadow[0] | CTL_RUN | CTL_INTERLEAVED | 1);
    wr(OUT_ENABLE, 1);
    qtest_clock_step(qts, 16 * 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0);
    qtest_clock_step(qts, 1000 * 1000);
    g_assert_cmphex(flags(0, 0), ==, 0x183);
    sink_wait(1);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_assert_true(g_str_has_prefix(text,
                                   "YUV4MPEG2 W1280 H720 F60000:1001 Ip"));
    g_remove(path);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sgi-xt-hdio/identity", test_identity);
    qtest_add_func("sgi-xt-hdio/fpga-load", test_fpga_load);
    qtest_add_func("sgi-xt-hdio/genlock", test_genlock);
    qtest_add_func("sgi-xt-hdio/sync-gained", test_sync_gained);
    qtest_add_func("sgi-xt-hdio/no-genlock", test_no_genlock);
    qtest_add_func("sgi-xt-hdio/registers", test_registers);
    qtest_add_func("sgi-xt-hdio/loopback", test_loopback);
    qtest_add_func("sgi-xt-hdio/fields", test_fields);
    qtest_add_func("sgi-xt-hdio/late-fields", test_late_fields);
    qtest_add_func("sgi-xt-hdio/long-stall", test_long_stall);
    qtest_add_func("sgi-xt-hdio/late-counter", test_late_counter);
    qtest_add_func("sgi-xt-hdio/short-raster", test_short_raster);
    qtest_add_func("sgi-xt-hdio/starts", test_starts);
    qtest_add_func("sgi-xt-hdio/source-flip", test_source_flip);
    qtest_add_func("sgi-xt-hdio/rates", test_rates);
    qtest_add_func("sgi-xt-hdio/invalid-map", test_invalid_map);
    qtest_add_func("sgi-xt-hdio/picture", test_picture);
    return g_test_run();
}
