/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * OCTANE Digital Video option register-contract tests, on the octane and
 * octane2 machines. Expectations come from
 * docs/system/mips/sgi/hardware/galileo.rst, except the field
 * period and the line-to-pin wiring, which are the page's approximations.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include <glib/gstdio.h>
#include "libqtest.h"
#include "memtx.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

#define XBOW        0x10000000ULL
#define BOARD       (XBOW + (10ULL << 24))
#define GFX         (XBOW + (11ULL << 24))
#define RAM         0x20000000ULL
#define IRQ_SINK    (RAM + 0x110000)

/* "Probe" and "Register blocks". */
#define OPTION_CTRL 0x61000
#define OPTION_ID   0x70008
#define CMAP_RA     0x71708
#define BLEND       0x72800
#define CC1         0x73000
#define CONTROL     0x73400
#define CSC         0x73800
#define DIRECT(blk, n)  ((blk) + (n) * 0x80 + 8)

/* Bridge widget registers, data half of each slot. */
#define W_ID        0x04
#define W_STATUS    0x0c
#define W_DEST_UP   0x34
#define W_DEST_LOW  0x3c
#define B_INT_EN    0x10c
#define B_INT_HOST(pin) (0x134 + 8 * (pin))
#define GIO_SLOT0   0x200004
#define GIO_SLOT1   0x600004

/* An approximation: the NTSC field period. */
#define FIELD_NS    16683333
#define OCTANE2_CPU "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
    "reset-mode=0x1aa683"
#define MACHINE_BRIDGE 0x1f000000ULL

static QTestState *qts;
static QTestState *shared_video_qts[2];
static QTestState *shared_preview_qts;
static bool octane2;
static char *flash_path;

static QTestState *launch(const char *option)
{
    g_autofree char *quoted = g_shell_quote(flash_path);

    return qtest_initf(MEMTX_TEST_DEVICE "-M %s -m %u -cpu %s "
                       "-bios %s -S -display none "
                       "-device sgi-mgras,slot=widget-11,product=mxi %s",
                       octane2 ? "octane2" : "octane",
                       octane2 ? 256 : 128,
                       octane2 ? OCTANE2_CPU : "R10000", quoted, option);
}

static void start(const char *option)
{
    qts = launch(option);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
}

static void start_video_fresh(void)
{
    start("-device sgi-galileo,slot=widget-10,id=galileo");
}

static void start_video(void)
{
    unsigned idx = octane2 ? 1 : 0;

    if (!shared_video_qts[idx]) {
        start_video_fresh();
        shared_video_qts[idx] = qts;
    } else {
        static const uint8_t zero[8];

        qts = shared_video_qts[idx];
        qtest_system_reset(qts);
        qtest_memwrite(qts, IRQ_SINK, zero, sizeof(zero));
        qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    }
}

static void finish(QTestState *s)
{
    if (s != shared_video_qts[0] && s != shared_video_qts[1] &&
        s != shared_preview_qts) {
        qtest_quit(s);
    }
}

static uint8_t rb(uint32_t off)
{
    uint8_t v;

    g_assert_cmpuint(memtx_readb(qts, GFX + off, &v), ==, 0);
    return v;
}

static void wb(uint32_t off, uint8_t v)
{
    g_assert_cmpuint(memtx_writeb(qts, GFX + off, v), ==, 0);
}

static uint32_t bridge_rd(uint32_t off)
{
    uint32_t v;

    g_assert_cmpuint(memtx_readl(qts, BOARD + off, &v), ==, 0);
    return v;
}

static void bridge_wr(uint32_t off, uint32_t v)
{
    g_assert_cmpuint(memtx_writel(qts, BOARD + off, v), ==, 0);
}

/* An indirect register of a block whose index and data are directs i and d. */
static uint8_t ind_rd(uint32_t blk, unsigned i, unsigned d, uint8_t idx)
{
    wb(DIRECT(blk, i), idx);
    return rb(DIRECT(blk, d));
}

static void ind_wr(uint32_t blk, unsigned i, unsigned d, uint8_t idx,
                   uint8_t v)
{
    wb(DIRECT(blk, i), idx);
    wb(DIRECT(blk, d), v);
}

static void blend_addr(uint16_t addr)
{
    wb(DIRECT(BLEND, 3), addr & 0xff);
    wb(DIRECT(BLEND, 4), addr >> 8);
}

/*
 * "Probe": the driver's store, then the byte that must read 0x11. The
 * graphics board's option bit reads clear.
 */
static void test_probe(void)
{
    start_video();
    g_assert_cmpuint(memtx_writel(qts, GFX + OPTION_CTRL, 0x4210), ==, 0);
    g_assert_cmphex(rb(OPTION_ID), ==, 0x11);
    g_assert_cmphex(rb(CMAP_RA) & 0x80, ==, 0);
    finish(qts);
}

/* Not fitted: the probe byte reads all ones and the option bit reads set. */
static void test_absent(void)
{
    start("");
    g_assert_cmpuint(memtx_writel(qts, GFX + OPTION_CTRL, 0x4210), ==, 0);
    g_assert_cmphex(rb(OPTION_ID), ==, 0xff);
    g_assert_cmphex(rb(CMAP_RA) & 0x80, ==, 0x80);
    finish(qts);
}

/* "Identity": the three revision reads of the driver's reset. */
static void test_revisions(void)
{
    start_video();
    wb(DIRECT(CONTROL, 3), 1);
    g_assert_cmphex(rb(DIRECT(CONTROL, 3)), ==, 1);
    g_assert_cmphex(rb(DIRECT(CONTROL, 2)), ==, 0x24);
    g_assert_cmphex(ind_rd(CONTROL, 6, 7, 147), ==, 2);
    g_assert_cmphex(rb(DIRECT(CSC, 3)), ==, 0);
    /* The revisions are not writable. */
    wb(DIRECT(CONTROL, 2), 9);
    ind_wr(CONTROL, 6, 7, 147, 9);
    wb(DIRECT(CSC, 3), 9);
    g_assert_cmphex(rb(DIRECT(CONTROL, 2)), ==, 0x24);
    g_assert_cmphex(ind_rd(CONTROL, 6, 7, 147), ==, 2);
    g_assert_cmphex(rb(DIRECT(CSC, 3)), ==, 0);
    finish(qts);
}

/* "Register blocks": direct storage and each block's indirect pair. */
static void test_indirect(void)
{
    start_video();
    wb(DIRECT(CC1, 0), 0x44);
    g_assert_cmphex(rb(DIRECT(CC1, 0)), ==, 0x44);

    ind_wr(CC1, 1, 2, 80, 0x5a);
    ind_wr(CC1, 1, 2, 3, 0xa5);
    g_assert_cmphex(ind_rd(CC1, 1, 2, 80), ==, 0x5a);
    g_assert_cmphex(ind_rd(CC1, 1, 2, 3), ==, 0xa5);
    /* Past the last register nothing is stored. */
    ind_wr(CC1, 1, 2, 81, 0x77);
    g_assert_cmphex(ind_rd(CC1, 1, 2, 81), ==, 0);

    /* Blender: a 16-bit address in direct 3 (low), 4 (high); data at 1 or 2. */
    blend_addr(38);
    wb(DIRECT(BLEND, 1), 0x11);
    g_assert_cmphex(rb(DIRECT(BLEND, 1)), ==, 0x11);
    blend_addr(0x100 | 38);
    g_assert_cmphex(rb(DIRECT(BLEND, 1)), ==, 0);
    blend_addr(3);
    wb(DIRECT(BLEND, 2), 0x22);
    g_assert_cmphex(rb(DIRECT(BLEND, 2)), ==, 0x22);
    /* The two files are separate, and the second ends at 3. */
    g_assert_cmphex(rb(DIRECT(BLEND, 1)), ==, 0);
    blend_addr(4);
    wb(DIRECT(BLEND, 2), 0x33);
    g_assert_cmphex(rb(DIRECT(BLEND, 2)), ==, 0);

    ind_wr(CSC, 0, 1, 5, 0x33);
    g_assert_cmphex(ind_rd(CSC, 0, 1, 5), ==, 0x33);

    /* Control: direct 0 and 1, 0 to 39 and 240 to 255; the TMI has its own. */
    ind_wr(CONTROL, 0, 1, 39, 0x12);
    ind_wr(CONTROL, 0, 1, 240, 0x34);
    ind_wr(CONTROL, 0, 1, 100, 0x56);
    g_assert_cmphex(ind_rd(CONTROL, 0, 1, 39), ==, 0x12);
    g_assert_cmphex(ind_rd(CONTROL, 0, 1, 240), ==, 0x34);
    g_assert_cmphex(ind_rd(CONTROL, 0, 1, 100), ==, 0);
    ind_wr(CONTROL, 6, 7, 0x80, 0x9c);
    g_assert_cmphex(ind_rd(CONTROL, 6, 7, 0x80), ==, 0x9c);
    g_assert_cmphex(ind_rd(CONTROL, 0, 1, 0x80), ==, 0);
    finish(qts);
}

/* The registers that do not read back what was written. */
static void test_overrides(void)
{
    start_video();
    /* I2C busy (control 37 bit 7) reads clear, the other bits as written. */
    ind_wr(CONTROL, 0, 1, 37, 0xc1);
    g_assert_cmphex(ind_rd(CONTROL, 0, 1, 37), ==, 0x41);
    /* Timer status (control 17 bits 0, 4, 6) reads clear while idle. */
    ind_wr(CONTROL, 0, 1, 17, 0xff);
    g_assert_cmphex(ind_rd(CONTROL, 0, 1, 17), ==, 0xae);
    finish(qts);
}

/* "GIO window": the Bridge's identity, mode and the slot probes. */
static void test_gio_bridge(void)
{
    uint32_t v;

    start_video();
    g_assert_cmphex(bridge_rd(W_ID), ==, (1u << 28) | (0xc002 << 12) |
                                         (0x36 << 1) | 1);
    g_assert_cmphex(bridge_rd(W_STATUS) & 0x20, ==, 0);
    /* The machine's own Bridge keeps its PCI strap. */
    g_assert_cmpuint(memtx_readl(qts, MACHINE_BRIDGE + W_STATUS, &v), ==, 0);
    g_assert_cmphex(v & 0x20, ==, 0x20);
    g_assert_cmpuint(memtx_readl(qts, BOARD + GIO_SLOT0, &v), ==, 0);
    g_assert_cmphex(v & 0x7f, ==, 0x11);
    g_assert_cmpuint(memtx_readl(qts, BOARD + GIO_SLOT1, &v), ==, 0);
    g_assert_cmphex(v & 0x7f, ==, 0);
    finish(qts);
}

/* "GIO window": the driver's VGI1 presence path. */
static void test_vgi1(void)
{
    uint64_t v;

    start_video();
    g_assert_cmpuint(memtx_readq(qts, BOARD + GIO_SLOT0 - 4, &v), ==, 0);
    g_assert_cmphex(v & 0x7f, ==, 0x11);
    /* The slot probe's word at +4 is the same register. */
    g_assert_cmphex(v, ==, 0x11);
    g_assert_cmpuint(memtx_readq(qts, BOARD + GIO_SLOT0 - 4 + 0x20, &v), ==,
                     0);
    g_assert_cmpuint(memtx_writeq(qts, BOARD + GIO_SLOT0 - 4 + 0x10, 0x101),
                     ==, 0);
    g_assert_cmpuint(memtx_writeq(qts, BOARD + GIO_SLOT0 - 4 + 0x1000, 0),
                     ==, 0);
    finish(qts);
}

/* TMI indirect 129 bit 1 pulses, as a texture-transfer start waits for. */
static void test_tmi_status(void)
{
    start_video();
    for (unsigned i = 0; i < 3; i++) {
        g_assert_cmphex(ind_rd(CONTROL, 6, 7, 129) & 2, ==, 2);
        g_assert_cmphex(ind_rd(CONTROL, 6, 7, 129) & 2, ==, 0);
    }
    finish(qts);
}

static bool sink_hit(uint64_t *word)
{
    uint8_t buf[8];
    static const uint8_t zero[8];

    qtest_memread(qts, IRQ_SINK, buf, sizeof(buf));
    qtest_memwrite(qts, IRQ_SINK, zero, sizeof(zero));
    *word = ldq_be_p(buf);
    return *word != 0;
}

/* "Interrupts": CC1 fields on GIO line 6 while CC1 indirect 38 enables them. */
static void test_field_interrupt(void)
{
    uint64_t word;

    start_video();
    bridge_wr(W_DEST_UP, 8u << 16);
    bridge_wr(W_DEST_LOW, IRQ_SINK);
    bridge_wr(B_INT_HOST(6), 0x46);

    /* Attach's last write: bits 7 and 5 set. Pulses before enable are lost. */
    ind_wr(CC1, 1, 2, 38, 0xa2);
    qtest_clock_step(qts, 2 * FIELD_NS + 1000);
    g_assert_false(sink_hit(&word));
    bridge_wr(B_INT_EN, 1u << 6);
    qtest_clock_step(qts, FIELD_NS - 3000);
    g_assert_false(sink_hit(&word));
    for (unsigned i = 0; i < 3; i++) {
        qtest_clock_step(qts, i ? FIELD_NS : 4000);
        g_assert_true(sink_hit(&word));
        g_assert_cmphex(word, ==, 0x146);
    }

    /* Either enable alone keeps it running. */
    ind_wr(CC1, 1, 2, 38, 0x20);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_true(sink_hit(&word));

    /* Both clear stops it. */
    ind_wr(CC1, 1, 2, 38, 0x02);
    qtest_clock_step(qts, 3 * FIELD_NS);
    g_assert_false(sink_hit(&word));
    finish(qts);
}

/*
 * Fields keep their phase: re-enabling between two fields waits for the
 * next field of the original grid, which still holds 600 fields later.
 */
static void test_field_phase(void)
{
    uint64_t word;

    start_video_fresh();
    bridge_wr(W_DEST_UP, 8u << 16);
    bridge_wr(W_DEST_LOW, IRQ_SINK);
    bridge_wr(B_INT_HOST(6), 0x46);
    bridge_wr(B_INT_EN, 1u << 6);
    ind_wr(CC1, 1, 2, 38, 0xa2);
    qtest_clock_step(qts, 3 * FIELD_NS + FIELD_NS / 2);
    g_assert_true(sink_hit(&word));
    ind_wr(CC1, 1, 2, 38, 0x02);
    qtest_clock_step(qts, 2 * FIELD_NS);
    g_assert_false(sink_hit(&word));

    ind_wr(CC1, 1, 2, 38, 0xa2);
    qtest_clock_step(qts, FIELD_NS / 2 - 1000);
    g_assert_false(sink_hit(&word));
    qtest_clock_step(qts, 2000);
    g_assert_true(sink_hit(&word));

    qtest_clock_step(qts, 600LL * FIELD_NS - 2000);
    g_assert_true(sink_hit(&word));
    qtest_clock_step(qts, 500);
    g_assert_false(sink_hit(&word));
    qtest_clock_step(qts, 1000);
    g_assert_true(sink_hit(&word));
    finish(qts);
}

/* A system reset clears the registers and stops the field interrupts. */
static void test_reset(void)
{
    uint64_t word;

    start_video();
    ind_wr(CC1, 1, 2, 3, 0x66);
    ind_wr(CC1, 1, 2, 38, 0xa2);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(ind_rd(CC1, 1, 2, 3), ==, 0);
    g_assert_cmphex(ind_rd(CC1, 1, 2, 38), ==, 0);
    qtest_clock_step(qts, 3 * FIELD_NS);
    g_assert_false(sink_hit(&word));
    g_assert_cmphex(ind_rd(CONTROL, 6, 7, 147), ==, 2);
    finish(qts);
}


/* "DMA channels": the Bridge direct map sends GIO 0x80000000 to RAM. */
#define B_DIRECT    0x84
#define DIRECT_RAM  ((8u << 20) | (1u << 17))
#define LIST        (RAM + 0x120000)
#define DATA        (RAM + 0x200000)
#define GIO_RAM     0x80000000ULL
#define CH1         0x1000
#define CH_SETUP    0x000
#define CH_INT_ENABLE  0x010
#define CH_HORIZONTAL   0x020
#define CH_VERTICAL   0x030
#define CH_STRIDE   0x040
#define CH_TRIGGER     0x200
#define CH_START_OFFSET 0x210
#define CH_PAGE_LIST 0x220
#define CH_STATUS   0x300
#define LINE_BYTES  64
#define LINES       16
#define START       16000

static uint64_t gio_rd(uint32_t off)
{
    uint64_t v;

    g_assert_cmpuint(memtx_readq(qts, BOARD + GIO_SLOT0 - 4 + off, &v), ==, 0);
    return v;
}

static void gio_wr(uint32_t off, uint64_t v)
{
    g_assert_cmpuint(memtx_writeq(qts, BOARD + GIO_SLOT0 - 4 + off, v), ==, 0);
}

static uint64_t sink_get(const char *prop)
{
    QDict *r = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                         "{'path':'/machine/peripheral/rec',"
                         "'property':%s}}", prop);
    uint64_t v = qdict_get_int(r, "return");

    qobject_unref(r);
    return v;
}

/*
 * Two pages of picture, 16 by 16 pixels of B G R packed in three bytes, the
 * first row white, the second row's first pixel red and the rest clear,
 * starting START bytes into the first page; and a page list.
 */
static void dma_prepare(const char *irq)
{
    uint8_t pic[LINES * LINE_BYTES / 4 * 3] = { 0 };
    uint64_t entry[2];

    memset(pic, 0xff, LINE_BYTES / 4 * 3);
    pic[LINE_BYTES / 4 * 3 + 2] = 0xff;
    qtest_memwrite(qts, DATA + START, pic, 16384 - START);
    qtest_memwrite(qts, DATA + 16384, pic + (16384 - START),
                   sizeof(pic) - (16384 - START));
    entry[0] = cpu_to_be64((GIO_RAM + 0x200000) >> 14);
    entry[1] = cpu_to_be64((GIO_RAM + 0x204000) >> 14);
    qtest_memwrite(qts, LIST, entry, sizeof(entry));
    bridge_wr(B_DIRECT, DIRECT_RAM);
    if (irq) {
        bridge_wr(W_DEST_UP, 8u << 16);
        bridge_wr(W_DEST_LOW, IRQ_SINK);
        bridge_wr(B_INT_HOST(4), 0x44);
        bridge_wr(B_INT_EN, 1u << 4);
    }
    gio_wr(CH1 + CH_SETUP, 0x4c);
    gio_wr(CH1 + CH_STRIDE, LINE_BYTES);
    gio_wr(CH1 + CH_HORIZONTAL, 0x00100010);
    gio_wr(CH1 + CH_VERTICAL, ((uint64_t)8 << 48) | (0x11ULL << 32) |
                            (8 << 16) | 0x11);
    gio_wr(CH1 + CH_STATUS, 0x2f0b);
    gio_wr(CH1 + CH_INT_ENABLE, 0x2f1b);
}

/* The status as the guest reads it; the end of DMA never rides a vertical. */
static uint64_t st(void)
{
    uint64_t v = gio_rd(CH1 + CH_STATUS);

    g_assert_cmphex(v & 9, !=, 9);
    return v;
}

#define EVENTS(v)   ((v) & 0xffff)
#define COUNT(v)    ((v) >> 33 & 0x7fff)
#define PARITY(v)   ((v) >> 32 & 1)

#define LIST_FIRST (1ULL << 48)

static void dma_request_with(uint64_t bits)
{
    gio_wr(CH1 + CH_START_OFFSET, START);
    gio_wr(CH1 + CH_PAGE_LIST, (GIO_RAM + 0x120000) | bits);
}

static void dma_request(void)
{
    dma_request_with(0);
}

/* A request's events, the field counter and parity, and its frame. */
static void test_dma_transfer(void)
{
    g_autofree char *dir = g_dir_make_tmp("galileo-dma-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *opt = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s "
        "-device sgi-galileo,slot=widget-10,id=galileo,"
        "out-sink=rec", path);
    g_autofree gchar *data = NULL;
    gsize len = 0;
    const char *head = "YUV4MPEG2 W16 H16 F30000:1001 Ib A0:0 C422\n";
    unsigned hdr = strlen(head);
    uint64_t v, count;

    start(opt);
    dma_prepare(NULL);
    qtest_clock_step(qts, FIELD_NS);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x1);
    count = COUNT(v);
    g_assert_cmpuint(PARITY(v), ==, count & 1);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));
    dma_request();

    /* A vertical marked as the start, then the end alone. */
    qtest_clock_step(qts, FIELD_NS);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x23);
    g_assert_cmpuint(COUNT(v), ==, count + 1);
    g_assert_cmpuint(PARITY(v), ==, (count + 1) & 1);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));
    g_assert_cmpuint(sink_get("frames"), ==, 0);
    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x8);
    g_assert_cmpuint(COUNT(v), ==, count + 1);
    g_assert_cmpuint(v >> 16 & 0x7ff, ==, 8);
    g_assert_cmpuint(sink_get("frames"), ==, 1);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));
    qtest_clock_step(qts, FIELD_NS / 2);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x1);
    g_assert_cmpuint(COUNT(v), ==, count + 2);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

        while (sink_get("written") < hdr + 6 + 16 * 16 * 2 &&
               g_get_monotonic_time() < deadline) {
            g_usleep(500);
        }
    }
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, hdr + 6 + 16 * 16 * 2);
    g_assert_cmpmem(data, hdr, head, hdr);
    /* White is 235, clear is 16, in the first and the last row. */
    g_assert_cmphex((uint8_t)data[hdr + 6], ==, 235);
    g_assert_cmphex((uint8_t)data[hdr + 6 + 15 * 16], ==, 16);
    /* A red pixel in B G R order is 82. */
    g_assert_cmphex((uint8_t)data[hdr + 6 + 16], ==, 82);
    finish(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/* A field with the bit enabled raises GIO line 4 once; writing back clears. */
static void test_dma_interrupt(void)
{
    uint64_t word;

    start_video();
    dma_prepare("irq");
    qtest_clock_step(qts, FIELD_NS - 3000);
    g_assert_false(sink_hit(&word));
    qtest_clock_step(qts, 4000);
    g_assert_true(sink_hit(&word));
    g_assert_cmphex(word, ==, 0x144);

    /* Held high, the line makes no second edge. */
    qtest_clock_step(qts, FIELD_NS);
    g_assert_false(sink_hit(&word));
    g_assert_cmphex(EVENTS(st()), ==, 0x1);
    gio_wr(CH1 + CH_STATUS, 0x1);
    g_assert_cmphex(EVENTS(st()), ==, 0);

    /* Cleared, the next field is a new edge; masked, it raises nothing. */
    qtest_clock_step(qts, FIELD_NS);
    g_assert_true(sink_hit(&word));
    gio_wr(CH1 + CH_STATUS, 0x1);
    gio_wr(CH1 + CH_INT_ENABLE, 0x2f1a);
    qtest_clock_step(qts, 3 * FIELD_NS);
    g_assert_false(sink_hit(&word));
    finish(qts);
}

/* An armed trigger marks the start with the trigger event. */
static void test_dma_trigger(void)
{
    start_video();
    dma_prepare(NULL);
    gio_wr(CH1 + CH_TRIGGER, 1);
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(EVENTS(st()), ==, 0x33);
    finish(qts);
}

/* A transfer to an address the Bridge cannot reach raises an error bit. */
static void test_dma_error(void)
{
    start_video();
    dma_prepare(NULL);
    gio_wr(CH1 + CH_START_OFFSET, 0);
    gio_wr(CH1 + CH_PAGE_LIST, 0x40000000);
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    g_assert_cmphex(EVENTS(st()) & 0xff00, ==, 0x100);
    finish(qts);
}

/* The trigger abort drops a request that has not completed. */
static void test_dma_abort(void)
{
    start_video();
    dma_prepare(NULL);
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(EVENTS(st()), ==, 0x23);
    gio_wr(CH1 + CH_TRIGGER, 2);
    gio_wr(CH1 + CH_TRIGGER, 0);
    gio_wr(CH1 + CH_STATUS, 0x23);
    qtest_clock_step(qts, 4 * FIELD_NS);
    g_assert_cmphex(EVENTS(st()) & 0x28, ==, 0);
    finish(qts);
}

/* A vertical held for the guest waits for the next field of the grid. */
static void test_dma_grid(void)
{
    uint64_t v, count;

    start_video();
    dma_prepare(NULL);
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x8);
    count = COUNT(v);

    /* The end is not cleared at the next field, so no vertical comes. */
    qtest_clock_step(qts, FIELD_NS / 2);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x8);
    g_assert_cmpuint(COUNT(v), ==, count);
    gio_wr(CH1 + CH_STATUS, 0x8);
    qtest_clock_step(qts, FIELD_NS / 4);
    g_assert_cmphex(EVENTS(st()), ==, 0);
    qtest_clock_step(qts, FIELD_NS);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x1);
    g_assert_cmpuint(COUNT(v), ==, count + 1);
    finish(qts);
}

/* Masking the vertical's enable bit does not let the end ride on it. */
static void test_dma_masked_end(void)
{
    start_video();
    dma_prepare(NULL);
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(EVENTS(st()), ==, 0x23);
    gio_wr(CH1 + CH_INT_ENABLE, 0x2f1a);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(EVENTS(st()), ==, 0x23);
    gio_wr(CH1 + CH_STATUS, 0x23);
    qtest_clock_step(qts, FIELD_NS / 8);
    g_assert_cmphex(EVENTS(st()), ==, 0x8);
    finish(qts);
}

/* A migration between the start vertical and its end keeps both. */
static void test_dma_migrate(void)
{
    g_autofree char *dir = g_dir_make_tmp("galileo-migrate-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from, *to;
    uint64_t v, count;

    start_video_fresh();
    from = qts;
    dma_prepare(NULL);
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x23);
    count = COUNT(v);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));

    to = launch("-device sgi-galileo,slot=widget-10,id=galileo "
                "-incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    qts = to;

    g_assert_cmphex(EVENTS(st()), ==, 0);
    /* The end timer and the field timer both resume. */
    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x8);
    g_assert_cmpuint(COUNT(v), ==, count);
    gio_wr(CH1 + CH_STATUS, 0x8);
    qtest_clock_step(qts, FIELD_NS / 2);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x1);
    g_assert_cmpuint(COUNT(v), ==, count + 1);
    qtest_quit(from);
    qtest_quit(to);
    unlink(sock);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * "Video in": a capture channel (setup bit 10 set, status base 0x211) writes
 * the source's frame through the page list. The test pattern is eight bars,
 * white first, B G R, and a grey box of 2 by 2 pixels at this size, which
 * steps right by its width each frame.
 */
#define CAP_SETUP   0x44c
#define CAP_ENABLE  0x211
#define SENTINEL    0xa5
#define FRAME_BYTES (16 * 16 * 3)

static void capture_prepare(const char *irq)
{
    uint8_t fill[0x8000];

    dma_prepare(irq);
    memset(fill, SENTINEL, sizeof(fill));
    qtest_memwrite(qts, DATA, fill, sizeof(fill));
    gio_wr(CH1 + CH_SETUP, CAP_SETUP);
    gio_wr(CH1 + CH_INT_ENABLE, CAP_ENABLE);
}

/* The frame's bytes, which straddle the two pages. */
static void frame_read(uint8_t *out)
{
    qtest_memread(qts, DATA + START, out, 16384 - START);
    qtest_memread(qts, DATA + 16384, out + (16384 - START),
                  FRAME_BYTES - (16384 - START));
}

static void pixel_is(const uint8_t *f, unsigned x, unsigned y,
                     uint8_t b, uint8_t g, uint8_t r)
{
    const uint8_t *p = f + (y * 16 + x) * 3;

    g_assert_cmphex(p[0], ==, b);
    g_assert_cmphex(p[1], ==, g);
    g_assert_cmphex(p[2], ==, r);
}

/* Within a few levels: the YCbCr conversion rounds. */
static void pixel_near(const uint8_t *f, unsigned x, unsigned y,
                       uint8_t b, uint8_t g, uint8_t r)
{
    const uint8_t *p = f + (y * 16 + x) * 3;

    g_assert_cmpint(abs(p[0] - b), <=, 3);
    g_assert_cmpint(abs(p[1] - g), <=, 3);
    g_assert_cmpint(abs(p[2] - r), <=, 3);
}

/* One request to its end of DMA, clearing each event as the driver does. */
static void run_request_with(uint64_t bits)
{
    bool end = false;

    dma_request_with(bits);
    for (int i = 0; i < 24 && !end; i++) {
        uint64_t ev;

        qtest_clock_step(qts, FIELD_NS / 4);
        ev = EVENTS(st());
        end = ev & 8;
        if (ev) {
            gio_wr(CH1 + CH_STATUS, ev);
        }
    }
    g_assert_true(end);
}

static void run_request(void)
{
    run_request_with(0);
}

/* A buffer's two lists, the first with bit 48, play one frame out. */
static void test_dma_frame_pair(void)
{
    g_autofree char *dir = g_dir_make_tmp("galileo-pair-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *opt = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s "
        "-device sgi-galileo,slot=widget-10,id=galileo,"
        "out-sink=rec", path);

    start(opt);
    dma_prepare(NULL);
    run_request_with(LIST_FIRST);
    g_assert_cmpuint(sink_get("frames"), ==, 0);
    run_request();
    g_assert_cmpuint(sink_get("frames"), ==, 1);
    run_request_with(LIST_FIRST);
    run_request();
    g_assert_cmpuint(sink_get("frames"), ==, 2);
    /* A list without the bit is a whole buffer. */
    run_request();
    g_assert_cmpuint(sink_get("frames"), ==, 3);
    finish(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/* The events and counters are playback's; the bytes land at the end. */
static void test_capture_transfer(void)
{
    uint8_t f[FRAME_BYTES], before, after;
    uint64_t v, count;

    start_video();
    capture_prepare(NULL);
    qtest_clock_step(qts, FIELD_NS);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x1);
    count = COUNT(v);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));
    dma_request();

    qtest_clock_step(qts, FIELD_NS);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x23);
    g_assert_cmpuint(COUNT(v), ==, count + 1);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));
    qtest_memread(qts, DATA + START, f, 1);
    g_assert_cmphex(f[0], ==, SENTINEL);
    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    v = st();
    g_assert_cmphex(EVENTS(v), ==, 0x8);
    g_assert_cmpuint(COUNT(v), ==, count + 1);
    gio_wr(CH1 + CH_STATUS, EVENTS(v));

    frame_read(f);
    pixel_is(f, 0, 0, 0xff, 0xff, 0xff);
    pixel_is(f, 2, 0, 0x00, 0xff, 0xff);
    pixel_is(f, 4, 0, 0xff, 0xff, 0x00);
    pixel_is(f, 6, 0, 0x00, 0xff, 0x00);
    pixel_is(f, 8, 0, 0xff, 0x00, 0xff);
    pixel_is(f, 10, 0, 0x00, 0x00, 0xff);
    pixel_is(f, 12, 0, 0xff, 0x00, 0x00);
    pixel_is(f, 14, 0, 0x00, 0x00, 0x00);
    pixel_is(f, 15, 15, 0x00, 0x00, 0x00);
    /* The box, whose first byte is the second page's first. */
    pixel_is(f, 0, 7, 0x80, 0x80, 0x80);
    pixel_is(f, 1, 8, 0x80, 0x80, 0x80);
    pixel_is(f, 2, 7, 0x00, 0xff, 0xff);
    /* Nothing outside the frame is touched. */
    qtest_memread(qts, DATA + START - 1, &before, 1);
    qtest_memread(qts, DATA + 16384 + FRAME_BYTES - (16384 - START), &after,
                  1);
    g_assert_cmphex(before, ==, SENTINEL);
    g_assert_cmphex(after, ==, SENTINEL);
    finish(qts);
}

/*
 * A buffer's pair of requests, the first list marked with bit 48, shows one
 * frame; the next buffer's request shows the next. A lone request with no
 * mark steps the source by itself.
 */
static void test_capture_pair(void)
{
    uint8_t f[FRAME_BYTES];

    start_video();
    capture_prepare(NULL);
    run_request_with(LIST_FIRST);
    frame_read(f);
    pixel_is(f, 2, 7, 0x00, 0xff, 0xff);
    run_request();
    frame_read(f);
    pixel_is(f, 0, 7, 0x80, 0x80, 0x80);
    pixel_is(f, 2, 7, 0x00, 0xff, 0xff);
    run_request();
    frame_read(f);
    pixel_is(f, 2, 7, 0x80, 0x80, 0x80);
    pixel_is(f, 0, 7, 0xff, 0xff, 0xff);
    run_request();
    frame_read(f);
    pixel_is(f, 4, 7, 0x80, 0x80, 0x80);
    finish(qts);
}

/* The next frame differs: the box has stepped right. */
static void test_capture_frames(void)
{
    uint8_t f[FRAME_BYTES];

    start_video();
    capture_prepare(NULL);
    run_request();
    run_request();
    frame_read(f);
    pixel_is(f, 0, 7, 0xff, 0xff, 0xff);
    pixel_is(f, 2, 7, 0x80, 0x80, 0x80);
    pixel_is(f, 3, 8, 0x80, 0x80, 0x80);
    pixel_is(f, 4, 7, 0xff, 0xff, 0x00);
    finish(qts);
}

/* Clearing setup bits 3:2 stops the channel; no event or frame follows. */
static void test_capture_stop(void)
{
    uint8_t f[FRAME_BYTES];

    start_video();
    capture_prepare(NULL);
    run_request();
    gio_wr(CH1 + CH_SETUP, 0x400);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    memset(f, SENTINEL, sizeof(f));
    qtest_memwrite(qts, DATA + START, f, 16384 - START);
    dma_request();
    qtest_clock_step(qts, 4 * FIELD_NS);
    g_assert_cmphex(EVENTS(st()), ==, 0);
    qtest_memread(qts, DATA + START, f, 1);
    g_assert_cmphex(f[0], ==, SENTINEL);
    finish(qts);
}

/* The trigger abort drops a capture that has not written. */
static void test_capture_abort(void)
{
    uint8_t f[FRAME_BYTES];

    start_video();
    capture_prepare(NULL);
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(EVENTS(st()), ==, 0x23);
    gio_wr(CH1 + CH_TRIGGER, 2);
    gio_wr(CH1 + CH_TRIGGER, 0);
    gio_wr(CH1 + CH_STATUS, 0x23);
    qtest_clock_step(qts, 4 * FIELD_NS);
    g_assert_cmphex(EVENTS(st()) & 0x28, ==, 0);
    qtest_memread(qts, DATA + START, f, 1);
    g_assert_cmphex(f[0], ==, SENTINEL);
    finish(qts);
}

/* A page list the Bridge cannot reach raises bit 9, not playback's bit 8. */
static void test_capture_error(void)
{
    start_video();
    capture_prepare(NULL);
    gio_wr(CH1 + CH_START_OFFSET, 0);
    gio_wr(CH1 + CH_PAGE_LIST, 0x40000000);
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    g_assert_cmphex(EVENTS(st()) & 0xff00, ==, 0x200);
    finish(qts);
}

/* A stride below one pixel is a request error, not a divide by zero. */
static void test_capture_stride_small(void)
{
    for (unsigned stride = 0; stride < 4; stride++) {
        start_video();
        capture_prepare(NULL);
        gio_wr(CH1 + CH_STRIDE, stride);
        dma_request();
        qtest_clock_step(qts, FIELD_NS);
        gio_wr(CH1 + CH_STATUS, EVENTS(st()));
        qtest_clock_step(qts, FIELD_NS / 2 + 1000);
        g_assert_cmphex(EVENTS(st()) & 0xff00, ==, 0x200);
        finish(qts);
    }
}

/*
 * Frames from a Y4M file loop: white, red, white. The red frame's chroma
 * planes differ, so a Cb and Cr swap or red and blue exchanged shows.
 */
static void test_capture_y4m(void)
{
    g_autofree char *dir = g_dir_make_tmp("galileo-cap-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree char *opt = g_strdup_printf(
        "-device sgi-galileo,slot=widget-10,id=galileo,capture-y4m=%s", path);
    const char *head = "YUV4MPEG2 W16 H16 F30000:1001 Ip A0:0 C422\n";
    GString *g = g_string_new(head);
    uint8_t f[FRAME_BYTES];

    for (unsigned n = 0; n < 2; n++) {
        g_string_append(g, "FRAME\n");
        for (unsigned i = 0; i < 16 * 16; i++) {
            g_string_append_c(g, n ? 81 : 235);
        }
        /* 4:2:2: a Cb plane then a Cr plane, 8 by 16 each. */
        for (unsigned i = 0; i < 8 * 16; i++) {
            g_string_append_c(g, n ? 90 : 128);
        }
        for (unsigned i = 0; i < 8 * 16; i++) {
            g_string_append_c(g, n ? 240 : 128);
        }
    }
    g_assert_true(g_file_set_contents(path, g->str, g->len, NULL));
    g_string_free(g, true);

    start(opt);
    capture_prepare(NULL);
    run_request();
    frame_read(f);
    pixel_is(f, 0, 0, 0xff, 0xff, 0xff);
    pixel_is(f, 15, 15, 0xff, 0xff, 0xff);
    run_request();
    frame_read(f);
    pixel_near(f, 0, 0, 0x00, 0x00, 0xff);
    pixel_near(f, 15, 15, 0x00, 0x00, 0xff);
    run_request();
    frame_read(f);
    pixel_is(f, 7, 7, 0xff, 0xff, 0xff);
    finish(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/* A reset restarts the frame count: the box is back at the left edge. */
static void test_capture_reset(void)
{
    uint8_t f[FRAME_BYTES];

    start_video();
    capture_prepare(NULL);
    run_request();
    run_request();
    run_request();
    frame_read(f);
    pixel_is(f, 4, 7, 0x80, 0x80, 0x80);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    capture_prepare(NULL);
    run_request();
    frame_read(f);
    pixel_is(f, 0, 7, 0x80, 0x80, 0x80);
    pixel_is(f, 4, 7, 0xff, 0xff, 0x00);
    finish(qts);
}

/*
 * A playback setup word, bit 10 clear, writes nothing into the pages of its
 * list; capture writes (the tests above), so the direction bit is pinned both
 * ways. 0x184c is the low half of Smoke's playback word.
 */
static void test_playback_no_write(void)
{
    static const uint64_t setups[] = { 0x4c, 0x184c };

    for (unsigned i = 0; i < G_N_ELEMENTS(setups); i++) {
        uint8_t fill[0x8000], after[0x8000];

        start_video();
        dma_prepare(NULL);
        memset(fill, SENTINEL, sizeof(fill));
        qtest_memwrite(qts, DATA, fill, sizeof(fill));
        gio_wr(CH1 + CH_SETUP, setups[i]);
        run_request();
        qtest_memread(qts, DATA, after, sizeof(after));
        g_assert_cmpint(memcmp(fill, after, sizeof(fill)), ==, 0);
        finish(qts);
    }
}

/* A migration between the start vertical and the end keeps the frame count. */
static void test_capture_migrate(void)
{
    g_autofree char *dir = g_dir_make_tmp("galileo-capmig-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    QTestState *from, *to;
    uint8_t f[FRAME_BYTES];

    start_video_fresh();
    from = qts;
    capture_prepare(NULL);
    run_request();
    dma_request();
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));

    to = launch("-device sgi-galileo,slot=widget-10,id=galileo "
                "-incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    qts = to;

    qtest_clock_step(qts, FIELD_NS / 2 + 1000);
    g_assert_cmphex(EVENTS(st()), ==, 0x8);
    /* The second frame, as if there had been no migration. */
    frame_read(f);
    pixel_is(f, 2, 7, 0x80, 0x80, 0x80);
    pixel_is(f, 0, 7, 0xff, 0xff, 0xff);
    qtest_quit(from);
    qtest_quit(to);
    unlink(sock);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * The driver's cadence, as the status reads see it: a request is a start
 * vertical (0x23) and its own end of DMA (0x08) half a field later, then the
 * next queued request's start vertical a field after the first. The next
 * request is queued on seeing the start vertical, so the queue is two deep.
 * The driver queues a frame buffer as two requests, one per field, and
 * counts two ends before it completes the buffer. No other vertical comes
 * while a request is in flight, and the end never rides one.
 */
static void cadence(bool capture)
{
    static const uint64_t want[] = { 0x23, 0x08, 0x23, 0x08 };
    uint8_t f[FRAME_BYTES];
    uint64_t v = 0, last_count = 0;
    unsigned n = 0, steps = 0;

    start_video();
    if (capture) {
        capture_prepare(NULL);
    } else {
        dma_prepare(NULL);
    }
    qtest_clock_step(qts, FIELD_NS);
    gio_wr(CH1 + CH_STATUS, EVENTS(st()));
    dma_request();
    for (int i = 0; i < 40 && n < G_N_ELEMENTS(want); i++) {
        uint64_t ev;

        qtest_clock_step(qts, FIELD_NS / 4);
        steps++;
        v = st();
        ev = EVENTS(v);
        if (!ev) {
            continue;
        }
        g_assert_cmphex(ev, ==, want[n]);
        if (want[n] == 0x23) {
            if (n == 0) {
                dma_request();
            } else {
                g_assert_cmpuint(COUNT(v), ==, last_count + 1);
            }
        } else {
            g_assert_cmpuint(COUNT(v), ==, last_count);
        }
        last_count = COUNT(v);
        gio_wr(CH1 + CH_STATUS, ev);
        n++;
    }
    g_assert_cmpuint(n, ==, G_N_ELEMENTS(want));
    /* Start on the next field, end half a field on, one request per field. */
    g_assert_cmpuint(steps, <=, 11);
    if (capture) {
        /* Two requests, two frames: the box has stepped once. */
        frame_read(f);
        pixel_is(f, 2, 7, 0x80, 0x80, 0x80);
    }
    finish(qts);
}

static void test_cadence_playback(void)
{
    cadence(false);
}

static void test_cadence_capture(void)
{
    cadence(true);
}

/* "Live preview": windows on the graphics screen, read back by screendump. */
#define PV_W 720
#define PV_H 486

typedef struct Shot {
    char *data;
    const uint8_t *px;
    unsigned w;
} Shot;

static char *pv0_dir, *pv0_path;
static char *pv_dir, *pv_path;

/*
 * A 720x486 4:2:2 Y4M. Kind 0: white where left and top half agree, else
 * grey. Kind 1: white on even frames, grey on odd.
 */
static void start_preview(unsigned kind)
{
    g_autofree char *opt = NULL;
    GString *g;

    if (kind == 0 && shared_preview_qts) {
        qts = shared_preview_qts;
        qtest_system_reset(qts);
        qtest_qmp_assert_success(qts, "{'execute':'cont'}");
        return;
    }

    g = g_string_new("YUV4MPEG2 W720 H486 F30000:1001 Ip A0:0 C422\n");
    pv_dir = g_dir_make_tmp("galileo-pv-XXXXXX", NULL);
    pv_path = g_build_filename(pv_dir, "in.y4m", NULL);
    for (unsigned n = 0; n < (kind ? 2 : 1); n++) {
        g_string_append(g, "FRAME\n");
        for (unsigned y = 0; y < PV_H; y++) {
            for (unsigned x = 0; x < PV_W; x++) {
                bool white = kind ? !(n & 1) : (x < PV_W / 2) == (y < PV_H / 2);

                g_string_append_c(g, white ? 235 : 126);
            }
        }
        for (unsigned i = 0; i < PV_W * PV_H; i++) {
            g_string_append_c(g, 128);
        }
    }
    g_assert_true(g_file_set_contents(pv_path, g->str, g->len, NULL));
    g_string_free(g, true);
    opt = g_strdup_printf(
        "-device sgi-galileo,slot=widget-10,id=galileo,capture-y4m=%s",
        pv_path);
    start(opt);
    if (kind == 0) {
        shared_preview_qts = qts;
        pv0_dir = g_steal_pointer(&pv_dir);
        pv0_path = g_steal_pointer(&pv_path);
    }
}

static void stop_preview(void)
{
    finish(qts);
    if (pv_path) {
        g_unlink(pv_path);
        g_rmdir(pv_dir);
        g_clear_pointer(&pv_path, g_free);
        g_clear_pointer(&pv_dir, g_free);
    }
}

static Shot shot(void)
{
    g_autofree char *dir = g_dir_make_tmp("galileo-shot-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    unsigned h, n = 0;
    Shot sh = { };
    gsize len;

    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s}}", path);
    g_assert_true(g_file_get_contents(path, &sh.data, &len, NULL));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_assert_cmpint(sscanf(sh.data, "P6\n%u %u\n255\n%n", &sh.w, &h, &n), ==,
                    2);
    sh.px = (const uint8_t *)sh.data + n;
    return sh;
}

/* 'W' for white video, 'G' for grey video, '.' for the black graphics. */
static char look(const Shot *sh, unsigned x, unsigned y)
{
    const uint8_t *p = sh->px + 3 * (y * sh->w + x);

    g_assert_cmpuint(p[0], ==, p[2]);
    if (p[0] > 240) {
        return 'W';
    }
    if (p[0] > 100 && p[0] < 160) {
        return 'G';
    }
    g_assert_cmpuint(p[0], ==, 0);
    return '.';
}

static void bl_wr(uint8_t idx, uint8_t v)
{
    blend_addr(idx);
    wb(DIRECT(BLEND, 1), v);
}

static void cc_wr(uint8_t idx, uint8_t v)
{
    ind_wr(CC1, 1, 2, idx, v);
}

/* Window w's edges, the last pixel and line inclusive, as the page lays out. */
static void win_rect(unsigned w, unsigned l, unsigned r, unsigned t,
                     unsigned b)
{
    unsigned ab = w * 0x10, cc = 8 + w * 8;

    bl_wr(ab + 4, l % 5 | (r % 5) << 3);
    cc_wr(cc, l / 5);
    cc_wr(cc + 1, r / 5);
    cc_wr(cc + 2, t >> 8 | (b >> 8) << 2);
    cc_wr(cc + 3, t & 0xff);
    cc_wr(cc + 4, b & 0xff);
}

/* The edges decode to the rectangle, inclusive, and nothing else is video. */
static void test_preview_window(void)
{
    Shot sh;

    start_preview(0);
    win_rect(0, 103, 199, 300, 540);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 400), ==, '.');
    g_free(sh.data);

    bl_wr(5, 1);
    sh = shot();
    g_assert_cmpint(look(&sh, 103, 300), ==, 'W');
    g_assert_cmpint(look(&sh, 199, 540), ==, 'W');
    g_assert_cmpint(look(&sh, 150, 400), ==, 'W');
    g_assert_cmpint(look(&sh, 102, 300), ==, '.');
    g_assert_cmpint(look(&sh, 200, 540), ==, '.');
    g_assert_cmpint(look(&sh, 103, 299), ==, '.');
    g_assert_cmpint(look(&sh, 199, 541), ==, '.');
    g_free(sh.data);
    stop_preview();
}

/*
 * Bit 0 of the control byte shows the video; clear is the video layer's own
 * flag to show the graphics.
 */
static void test_preview_enable(void)
{
    Shot sh;

    start_preview(0);
    win_rect(0, 100, 199, 300, 399);
    bl_wr(5, 0);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 350), ==, '.');
    g_free(sh.data);
    bl_wr(5, 1);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 350), ==, 'W');
    g_free(sh.data);
    bl_wr(5, 0);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 350), ==, '.');
    g_free(sh.data);
    stop_preview();
}

/* Window B takes its registers at the field boundary after the latch. */
static void test_preview_latch(void)
{
    Shot sh;

    start_preview(0);
    win_rect(1, 100, 199, 300, 399);
    bl_wr(0x15, 1);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 350), ==, '.');
    g_free(sh.data);
    cc_wr(2, 0x19);
    cc_wr(2, 0x99);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 350), ==, '.');
    g_free(sh.data);
    qtest_clock_step(qts, FIELD_NS);
    sh = shot();
    g_assert_cmpint(look(&sh, 150, 350), ==, 'W');
    g_free(sh.data);

    /* An edit waits for the next latch; C is latched by CC1 4. */
    win_rect(1, 100, 249, 300, 399);
    sh = shot();
    g_assert_cmpint(look(&sh, 220, 350), ==, '.');
    g_free(sh.data);
    win_rect(2, 400, 499, 300, 399);
    bl_wr(0x25, 1);
    cc_wr(4, 0x08);
    cc_wr(4, 0x88);
    qtest_clock_step(qts, FIELD_NS);
    sh = shot();
    g_assert_cmpint(look(&sh, 450, 350), ==, 'W');
    g_assert_cmpint(look(&sh, 220, 350), ==, '.');
    g_free(sh.data);
    stop_preview();
}

/* Zoom 2x, decimation 1/2 and both at once (the zoom is used). */
static void test_preview_zoom(void)
{
    Shot sh;

    start_preview(0);
    win_rect(0, 100, 899, 50, 149);
    bl_wr(5, 1);
    sh = shot();
    g_assert_cmpint(look(&sh, 459, 100), ==, 'W');
    g_assert_cmpint(look(&sh, 460, 100), ==, 'G');
    g_free(sh.data);

    bl_wr(5, 1 | 1 << 3);
    sh = shot();
    g_assert_cmpint(look(&sh, 819, 100), ==, 'W');
    g_assert_cmpint(look(&sh, 820, 100), ==, 'G');
    g_free(sh.data);

    /* The window reaches past the frame's edge, where the graphics show. */
    bl_wr(5, 1);
    bl_wr(7, 1);
    sh = shot();
    g_assert_cmpint(look(&sh, 279, 100), ==, 'W');
    g_assert_cmpint(look(&sh, 280, 100), ==, 'G');
    g_assert_cmpint(look(&sh, 459, 100), ==, 'G');
    g_assert_cmpint(look(&sh, 460, 100), ==, '.');
    g_free(sh.data);

    bl_wr(5, 1 | 1 << 3);
    sh = shot();
    g_assert_cmpint(look(&sh, 819, 100), ==, 'W');
    g_assert_cmpint(look(&sh, 820, 100), ==, 'G');
    g_free(sh.data);
    stop_preview();
}

/* The offsets, when enabled, move the source; the vertical start does not. */
static void test_preview_offset(void)
{
    Shot sh;

    start_preview(0);
    win_rect(0, 100, 899, 100, 700);
    bl_wr(5, 1);
    cc_wr(0x0d, 0);
    cc_wr(0x0e, 43);
    sh = shot();
    g_assert_cmpint(look(&sh, 110, 100 + 242), ==, 'W');
    g_assert_cmpint(look(&sh, 110, 100 + 243), ==, 'G');
    g_free(sh.data);

    /* An x offset of 50 and a y offset of -3 apply with bit 2 only. */
    bl_wr(0, 50);
    bl_wr(1, 0);
    bl_wr(2, 0xfd);
    bl_wr(3, 0x01);
    sh = shot();
    g_assert_cmpint(look(&sh, 110, 100 + 243), ==, 'G');
    g_free(sh.data);
    bl_wr(5, 1 | 4);
    sh = shot();
    g_assert_cmpint(look(&sh, 409, 100 + 100), ==, 'W');
    g_assert_cmpint(look(&sh, 410, 100 + 100), ==, 'G');
    g_assert_cmpint(look(&sh, 110, 100 + 245), ==, 'W');
    g_assert_cmpint(look(&sh, 110, 100 + 246), ==, 'G');
    g_assert_cmpint(look(&sh, 409, 100 + 246), ==, 'G');
    g_assert_cmpint(look(&sh, 410, 100 + 246), ==, 'W');
    g_free(sh.data);

    /* A negative x offset leaves the first columns to the graphics. */
    bl_wr(0, 0xce);
    bl_wr(1, 0x03);
    sh = shot();
    g_assert_cmpint(look(&sh, 149, 100 + 100), ==, '.');
    g_assert_cmpint(look(&sh, 150, 100 + 100), ==, 'W');
    g_free(sh.data);
    stop_preview();
}

/* A frozen window keeps its frame while the source moves on. */
static void test_preview_freeze(void)
{
    Shot sh;
    char before, frozen, after;

    start_preview(1);
    win_rect(0, 100, 199, 300, 399);
    bl_wr(5, 1);
    sh = shot();
    before = look(&sh, 150, 350);
    g_free(sh.data);
    g_assert_cmpint(before, !=, '.');

    bl_wr(6, 1);
    qtest_clock_step(qts, 2 * FIELD_NS);
    sh = shot();
    frozen = look(&sh, 150, 350);
    g_free(sh.data);
    g_assert_cmpint(frozen, ==, before);

    /* One frame on, the file's other frame shows. */
    bl_wr(6, 0);
    sh = shot();
    after = look(&sh, 150, 350);
    g_free(sh.data);
    g_assert_cmpint(after, !=, before);
    g_assert_cmpint(after, !=, '.');
    stop_preview();
}

typedef struct Case {
    void (*fn)(void);
    bool octane2;
} Case;

static const struct {
    const char *name;
    void (*fn)(void);
    bool both;
} tests[] = {
    { "probe", test_probe, true },
    { "absent", test_absent, true },
    { "revisions", test_revisions, false },
    { "indirect", test_indirect, false },
    { "overrides", test_overrides, false },
    { "vgi1", test_vgi1, false },
    { "tmi-status", test_tmi_status, false },
    { "gio-bridge", test_gio_bridge, true },
    { "field-interrupt", test_field_interrupt, true },
    { "field-phase", test_field_phase, false },
    { "reset", test_reset, true },
    { "dma-transfer", test_dma_transfer, false },
    { "dma-frame-pair", test_dma_frame_pair, false },
    { "dma-interrupt", test_dma_interrupt, true },
    { "dma-trigger", test_dma_trigger, false },
    { "dma-error", test_dma_error, false },
    { "dma-abort", test_dma_abort, false },
    { "dma-grid", test_dma_grid, false },
    { "dma-masked-end", test_dma_masked_end, false },
    { "dma-migrate", test_dma_migrate, false },
    { "capture-transfer", test_capture_transfer, false },
    { "capture-frames", test_capture_frames, false },
    { "capture-pair", test_capture_pair, false },
    { "capture-stop", test_capture_stop, false },
    { "capture-abort", test_capture_abort, false },
    { "capture-error", test_capture_error, false },
    { "capture-stride-small", test_capture_stride_small, false },
    { "capture-y4m", test_capture_y4m, false },
    { "capture-reset", test_capture_reset, false },
    { "playback-no-write", test_playback_no_write, false },
    { "capture-migrate", test_capture_migrate, false },
    { "cadence-playback", test_cadence_playback, false },
    { "cadence-capture", test_cadence_capture, false },
    { "preview-window", test_preview_window, false },
    { "preview-enable", test_preview_enable, false },
    { "preview-latch", test_preview_latch, false },
    { "preview-zoom", test_preview_zoom, false },
    { "preview-offset", test_preview_offset, false },
    { "preview-freeze", test_preview_freeze, false },
};

static Case cases[2][G_N_ELEMENTS(tests)];

static void run_test(gconstpointer data)
{
    const Case *c = data;

    octane2 = c->octane2;
    c->fn();
}

int main(int argc, char **argv)
{
    const uint8_t erased[] = { 0xff, 0xff, 0xff, 0xff };
    int fd, result;

    g_test_init(&argc, &argv, NULL);
    for (unsigned p = 0; p < 2; p++) {
        for (unsigned i = 0; i < G_N_ELEMENTS(tests); i++) {
            cases[p][i].fn = tests[i].fn;
            cases[p][i].octane2 = p;
        }
    }
    fd = g_file_open_tmp("galileo-prom-XXXXXX", &flash_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, erased, sizeof(erased)), ==, sizeof(erased));
    close(fd);
    for (unsigned p = 0; p < 2; p++) {
        for (unsigned i = 0; i < G_N_ELEMENTS(tests); i++) {
            g_autofree char *path = NULL;

            if (p && !tests[i].both) {
                continue;
            }
            path = g_strdup_printf("/%s/galileo/%s",
                                   p ? "octane2" : "octane", tests[i].name);
            qtest_add_data_func(path, &cases[p][i], run_test);
        }
    }
    result = g_test_run();
    for (unsigned p = 0; p < 2; p++) {
        if (shared_video_qts[p]) {
            qtest_quit(shared_video_qts[p]);
        }
    }
    if (shared_preview_qts) {
        qtest_quit(shared_preview_qts);
        g_unlink(pv0_path);
        g_rmdir(pv0_dir);
        g_free(pv0_path);
        g_free(pv0_dir);
    }
    g_assert_cmpint(unlink(flash_path), ==, 0);
    g_free(flash_path);
    return result;
}
