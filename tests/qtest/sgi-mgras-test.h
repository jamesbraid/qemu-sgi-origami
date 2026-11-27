/*
 * Shared definitions for the MGRAS (SGI Odyssey graphics board) qtests.
 *
 * The qtests that exercise the board are split by area into the
 * sgi-mgras-*-test binaries. Each machine-bringup helper, register address
 * and test pattern that more than one of them uses lives here; anything only
 * one binary uses stays in that binary's source file.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef SGI_MGRAS_TEST_H
#define SGI_MGRAS_TEST_H

#define WIDGET_BASE(w)    (SPACE_IO + ((uint64_t)(w) << 24))
#define SI_WIDGET         0xf
#define MGRAS_BASE           WIDGET_BASE(SI_WIDGET)
#define MGRAS_REG(offset)    (MGRAS_BASE + (offset))

/*
 * The register cases share one machine: nothing they read depends on the
 * CPU count or the memory size, so neither is spelled out here. The
 * migration cases start their own machines and keep the fuller machine,
 * because what they check crosses a whole machine's saved state.
 */
#define MACHINE_ARGS \
    "-M origin2000 -global sgi-mgras.x-engine-inline=on " \
    "-device sgi-mgras,slot=io3"
#define MIGRATION_ARGS \
    "-M origin2000 -smp 8 -m 256M -global sgi-mgras.x-engine-inline=on " \
    "-device sgi-mgras,slot=io3"

/*
 * Shared QTestState, started lazily and reused by shared tests. Released
 * before tests that start their own machines.
 */
static QTestState *qts;

typedef struct {
    bool uses_shared;
    void (*fn)(void);
} MgrasQTestFunc;

typedef struct {
    bool uses_shared;
    const void *data;
    void (*fn)(const void *);
} MgrasQTestDataFunc;

static inline void mgras_qtest_prepare(bool uses_shared)
{
    if (uses_shared) {
        if (!qts) {
            qts = qtest_init(MACHINE_ARGS);
        }
    } else if (qts) {
        qtest_quit(qts);
        qts = NULL;
    }
}

static inline void mgras_qtest_run_func(const void *opaque)
{
    const MgrasQTestFunc *test = opaque;
    mgras_qtest_prepare(test->uses_shared);
    test->fn();
}

static inline void mgras_qtest_run_data_func(const void *opaque)
{
    const MgrasQTestDataFunc *test = opaque;
    mgras_qtest_prepare(test->uses_shared);
    test->fn(test->data);
}

static inline void mgras_qtest_add_func(const char *path, void (*fn)(void),
                                        bool uses_shared)
{
    MgrasQTestFunc *test = g_new(MgrasQTestFunc, 1);
    test->uses_shared = uses_shared;
    test->fn = fn;
    qtest_add_data_func_full(path, test, mgras_qtest_run_func, g_free);
}

static inline void mgras_qtest_add_data_func(const char *path,
                                             const void *data,
                                             void (*fn)(const void *),
                                             bool uses_shared)
{
    MgrasQTestDataFunc *test = g_new(MgrasQTestDataFunc, 1);
    test->uses_shared = uses_shared;
    test->data = data;
    test->fn = fn;
    qtest_add_data_func_full(path, test, mgras_qtest_run_data_func, g_free);
}
#define REG_INT_DEST_UPPER     MGRAS_REG(0x000034)
#define REG_INT_DEST_LOWER     MGRAS_REG(0x00003c)
#define REG_STARTUP_STATUS     MGRAS_REG(0x008000)
#define REG_PREFIX             MGRAS_REG(0x011000)
#define REG_PENDING            MGRAS_REG(0x011020)
#define REG_PENDING_ACK        MGRAS_REG(0x011028)
#define REG_IRQ_MASK           MGRAS_REG(0x011040)
#define REG_HQ_STATUS          MGRAS_REG(0x020000)
#define REG_RESET_CONTROL      MGRAS_REG(0x072408)
#define REG_REPP_STATUS_1      MGRAS_REG(0x071c08)
#define REG_XMAP_INDEX         MGRAS_REG(0x071c88)
#define REG_REPP_STATUS_3      MGRAS_REG(0x071d00)
#define REG_REPP_STATUS_4      MGRAS_REG(0x071d08)
#define REG_DAC_LUT_INDEX      MGRAS_REG(0x071810)
#define REG_DAC_LUT_DATA_2     MGRAS_REG(0x071910)
#define REG_DAC_LUT_INDEX_LOW  MGRAS_REG(0x071811)
#define REG_GE_DATA_A           MGRAS_REG(0x058048)
#define REG_GE_CTRL_A           MGRAS_REG(0x05804c)
#define REG_GE_READ_1           MGRAS_REG(0x05822c)
#define REG_GE_READ_2           MGRAS_REG(0x058230)
#define REG_ENTRY               MGRAS_REG(0x130500)
#define REG_CONTEXT_COMMAND     MGRAS_REG(0x120400)
#define REG_VC3_INDEXDATA       MGRAS_REG(0x072038)
#define REG_VC3_RAM             MGRAS_REG(0x072190)
#define REG_CMAP_WRITE_INDEX    MGRAS_REG(0x070c30)
#define REG_CMAP_DATA           MGRAS_REG(0x070d18)
#define REG_XMAP_MAIN_MODE      MGRAS_REG(0x071e00)
#define REG_XMAP_BUF_SELECT     MGRAS_REG(0x071d80)
#define REG_HQ_ENABLE           MGRAS_REG(0x011050)
#define REG_HQ_ENABLE_CLEAR     MGRAS_REG(0x011058)
#define REG_HQ_VECTOR_DEST_UPPER MGRAS_REG(0x011060)
#define REG_HQ_VECTOR_DEST_LOWER MGRAS_REG(0x011068)
#define REG_HQ_VECTORS           MGRAS_REG(0x011070)
#define REG_HQ_FLAGS            MGRAS_REG(0x020010)
#define REG_HQ_FLAGS_CLEAR      MGRAS_REG(0x020018)

#define MGRAS_ENTRY_WORD           0x000004fc
#define MGRAS_FINAL_TOKEN           0x0000f400
#define MGRAS_PENDING_FLAGS         0x00080000
#define MGRAS_PENDING_CONTEXT       0x10000000
#define MGRAS_CONTEXT_WORDS         63
#define REG_QUERY_ANSWER            MGRAS_REG(0x028004)
#define MGRAS_SWAP_TOKEN            0x00003700
#define MGRAS_QUERY_TOKEN           0x0000a20c
#define MGRAS_HQ_FLAG_QUERY         0x00020000
#define MGRAS_FENCE_TOKEN           0x000e0400
#define MGRAS_HQ_FLAG_FENCE         0x00010000

#define MGRAS_COMMAND(reg, value) \
    ((((uint64_t)(0x60001 | ((reg) << 6))) << 34) | (uint32_t)(value))
#define MGRAS_COMMAND_EXEC(reg, value) \
    ((((uint64_t)(0x70001 | ((reg) << 6))) << 34) | (uint32_t)(value))

#define VC3_INDEXDATA(index, data16) \
    (((uint32_t)(index) << 24) | (((uint32_t)(data16) & 0xffff) << 8))
#define REG_BLOCK_START         0x46
#define REG_BLOCK_END           0x47
#define REG_PACKEDCOLOR         0x05b
#define REG_CHAR_H              0x070
#define REG_CHAR_L              0x071
#define REG_BKGRD_RG            0x140
#define REG_BKGRD_BA            0x141
#define REG_PP1FILLMODE         0x161
#define REG_COLORMASKMSBS       0x162
#define REG_RE_POINT            0x040
#define REG_COLORMASKLSBSA      0x163
#define REG_DRBPOINTERS         0x16d

/*
 * FILLMODE (OpenBSD impact(4) driver name) picks a CHAR_H/CHAR_L execute's
 * paint mode; see hw/misc/sgi-mgras-raster.c.
 */
#define REG_FILLMODE             0x110
#define MGRAS_FILLMODE_BYTE_XFER    0x10c00000
#define MGRAS_FILLMODE_RECT_FILL_VALUE 0x00100000

/*
 * A rect fill's colour comes from these registers, not PACKEDCOLOR: CI8 masks
 * FILLCOLOR_R to a CMAP index byte, RGB packs the low byte of each of the
 * three high nibbles; see mgras_draw_fill() in hw/misc/sgi-mgras-raster.c.
 */
#define REG_FILLCOLOR_R          0x176
#define REG_FILLCOLOR_G          0x177
#define REG_FILLCOLOR_B          0x178

/*
 * Byte-transfer mode's own packing register; see
 * hw/misc/sgi-mgras-raster.c's MGRAS_RSS_BYTE_XFER_PACKING comment.
 */
#define REG_BYTE_XFER_PACKING     0x159
#define MGRAS_BYTE_XFER_PACKING_PAIRS 0x0080
#define MGRAS_LOGIC_OP_COPY          0x3
#define MGRAS_LOGIC_OP_XOR           0x6

/*
 * The X server's whole RGB pixel word, as written to PACKEDCOLOR or a
 * pair-packed CHAR_H/CHAR_L, has red in bits 7:0 (0x00BBGGRR); the model
 * stores 0x00RRGGBB. See mgras_rgb_from_pixel_word() in the raster model.
 * Tests write MGRAS_PIXEL_WORD(rgb) so their expected pixel stays rgb.
 */
#define MGRAS_PIXEL_WORD(rgb) \
    ((((rgb) & 0xffu) << 16) | ((rgb) & 0xff00u) | (((rgb) >> 16) & 0xffu))

/* PP1FILLMODE bit 13; see MGRAS_RSS_FILLCOLOR_R's comment in the raster model. */
#define MGRAS_PP1FILLMODE_RGB      0x2000

/*
 * The raster clip rectangle and its enable; see MGRAS_RSS_CLIP_X in
 * hw/misc/sgi-mgras-raster.c. The X server draws a primitive once per box
 * of its window's clip list, loading the box into 0x147/0x148 and 0x11
 * into 0x14f before each pass and 0 into 0x14f after the last (the IRIX
 * 6.5.30 X server's point routine). 0x147 packs x1 << 16 | (x2 - 1);
 * 0x148 packs the same rows counted from the bottom, (1024 - y2) << 16 |
 * (1024 - y1 - 1).
 */
#define REG_CLIP_X              0x147
#define REG_CLIP_Y              0x148
#define REG_CLIP_MODE           0x14f
#define MGRAS_CLIP_MODE_ON      0x11

/* x-test-format values; see SGI_MGRAS_PIXEL_FORMAT_* in sgi-mgras.h. */
#define MGRAS_PIXEL_FORMAT_CI8     0
#define MGRAS_PIXEL_FORMAT_RGB     1

#define MGRAS_STATE_TOKEN(reg, payload_bytes) \
    ((uint32_t)(((0x18 | (((reg) >> 8) & 1)) << 16) | \
                (((reg) & 0xff) << 8) | (payload_bytes)))
#define MGRAS_EXEC_TOKEN(reg, payload_bytes) \
    ((uint32_t)(((0x1c | (((reg) >> 8) & 1)) << 16) | \
                (((reg) & 0xff) << 8) | (payload_bytes)))

#define MGRAS_QOM_PATH "/machine/module0/io3"

/* The engine runs a store on its worker after the store returns: settle it. */
static inline void mgras_fence(QTestState *qts)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-device-fence', 'value': true}}", MGRAS_QOM_PATH);
}

static inline uint64_t mgras_qom_get_uint(QTestState *qts, const char *property)
{
    QDict *resp = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': {'path': %s, "
        "'property': %s}}", MGRAS_QOM_PATH, property);
    uint64_t value;

    if (!qdict_haskey(resp, "return")) {
        g_autoptr(GString) s = qobject_to_json(QOBJECT(resp));
        g_error("qom-get %s failed: %s", property, s->str);
    }
    value = qdict_get_int(resp, "return");
    qobject_unref(resp);
    return value;
}

/*
 * Open a register case. The model's reset restores every field this file
 * reads, and asserting the settled bring-up status and a clear sticky
 * error here is what proves it: a case cannot silently inherit the
 * register face the previous case left behind.
 */
static inline void mgras_reset_state(QTestState *qts)
{
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, REG_HQ_STATUS), ==, 0x53);
    g_assert_cmphex(mgras_qom_get_uint(qts, "x-test-error"), ==, 0);
}

static inline void mgras_reset(void)
{
    mgras_reset_state(qts);
}

static inline void mgras_assert_width_error(QTestState *qts, uint64_t addr)
{
    g_assert_cmphex(mgras_qom_get_uint(qts, "x-test-error"), ==, 1);
    g_assert_cmphex(mgras_qom_get_uint(qts, "x-test-error-addr"), ==,
                    addr - MGRAS_BASE);
}

static inline uint32_t mgras_test_display_pixel(QTestState *qts, uint32_t x,
                                                uint32_t y)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel-x', 'value': %u}}", MGRAS_QOM_PATH, x);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel-y', 'value': %u}}", MGRAS_QOM_PATH, y);
    return mgras_qom_get_uint(qts, "x-test-display-pixel");
}

static inline void mgras_enter_context(QTestState *qts)
{
    g_assert_cmphex(qtest_readl(qts, REG_STARTUP_STATUS) & 0x1eff, ==, 0);

    qtest_writel(qts, REG_PREFIX, 0);
    qtest_writel(qts, REG_ENTRY, MGRAS_ENTRY_WORD);
    g_assert_cmphex(qtest_readl(qts, REG_PENDING) & MGRAS_PENDING_FLAGS, ==,
                     MGRAS_PENDING_FLAGS);
    qtest_writel(qts, REG_PENDING_ACK, MGRAS_PENDING_FLAGS);
    g_assert_cmphex(qtest_readl(qts, REG_PENDING) & MGRAS_PENDING_FLAGS, ==, 0);

    /*
     * No closing word exists at 0x120400: the image completes as soon as
     * the 63rd word lands.
     */
    for (int i = 0; i < MGRAS_CONTEXT_WORDS; i++) {
        qtest_writel(qts, REG_CONTEXT_COMMAND, i);
    }
    g_assert_cmphex(qtest_readl(qts, REG_PENDING) & MGRAS_PENDING_CONTEXT, ==,
                     MGRAS_PENDING_CONTEXT);
    qtest_writel(qts, REG_PENDING_ACK, MGRAS_PENDING_CONTEXT);
}

/* Address one entry directly: bits 15:8 are the entry, bits 4:0 the map. */
static inline void mgras_write_cmap_entry(QTestState *qts, unsigned int map,
                                          unsigned int entry, uint32_t color)
{
    qtest_writew(qts, REG_CMAP_WRITE_INDEX, (entry << 8) | map);
    qtest_writel(qts, REG_CMAP_DATA, color);
}

/*
 * Show colour-map entry 0 of map 29 in every pixel: window ID 0 in an
 * 8-bit colour-index mode on that map, over pixel memory the engine has not
 * drawn in. What the scan-out makes of the colour map, the gamma table, the
 * pixel mask and the cursor needs no drawing.
 */
static inline void mgras_scanout_show(QTestState *qts, uint32_t rgb00)
{
    qtest_writeb(qts, REG_XMAP_INDEX, 0);
    qtest_writel(qts, REG_XMAP_MAIN_MODE, (29u << 5) | 1);
    mgras_write_cmap_entry(qts, 29, 0, rgb00);
}

/*
 * Give a rectangle a window ID the way the X server does: through the VC3
 * main display-ID table (register 4), a frame table of one SRAM word per
 * scanline pointing at a run list of (column << 5 | WID) entries ended by a
 * column past the screen. Each tagged row is read back from SRAM, the
 * rectangle laid over it, and a fresh run list appended, so earlier tags on
 * the row survive, including ones a migration carried over. An untagged
 * row's frame entry is still its post-reset zero, which points at SRAM word
 * 0 like any other row would: seed a run list there the first time it is
 * read, rather than treating a zero frame entry as a special empty case.
 */
#define MGRAS_DID_FRAME_BASE 0x0500
#define MGRAS_DID_NEXT_ADDR  (MGRAS_DID_FRAME_BASE + 1024)
#define MGRAS_DID_RUNS_BASE  0x2000

/*
 * PP1SELECT (0x071c08) picks which PP1 the XMAP registers reach. The IRIX
 * 6.5.30 kernel writes ((re << 1) | pp) << 1 there before its per-PP1
 * sequences (the RE-to-PP sync routine, the PP1 update routine), so 0 and 2
 * name the two PP1s of RE 0 and 4 and 6 those of RE 1, and it writes 1 before
 * configuring every PP1 at once (the XMAP initialization routine, the PP RDRAM
 * sync routine) and again after each per-PP1 loop. A two-RE board has four
 * PP1s, each with its own XMAP register file; 0x071f00 and 0x071f80 are the
 * exception, kept by no PP1 (test_pp1_select_leaves_sync_registers_shared).
 */
#define REG_PP1_SELECT          REG_REPP_STATUS_1
#define PP1_SELECT(re, pp)      ((((re) << 1) | (pp)) << 1)

#define REG_XMAP_OVERLAY_MODE   MGRAS_REG(0x071e80)
#define MGRAS_TWO_RE_ARGS       ",product=ssi"

#define HUB_WIDGET              9
#define HUB_REG_OFFSET          0x90
#define HQ_WIDGET               11
#define HQ_REG_OFFSET           0xa0

/*
 * The IRIX 6.5.30 kernel connects its retrace handler to the third of the
 * board's crosstalk interrupts, places that vector in bits 23:16 of the HQ
 * vector word, and enables retrace interrupts by setting bit 0 of VC3
 * register 0x1e. It never sets bit 0 of the 0x011040 enable word (it writes
 * 0x3008a200 there), and the handler acknowledges nothing on the board: the
 * Hub's own pending bit is the only latch, which the kernel clears itself.
 * So the retrace interrupt is gated by the VC3 bit and arrives again at every
 * retrace. Aim the vector at the local Hub's interrupt-modify register and
 * watch the Hub's pending bit.
 */
#define HUB_BASE                UINT64_C(0x20001000000)
#define HUB_PI_INT_MODIFY       0x90
#define HUB_PI_INT_PEND0        0x98
/* The destination words the IRIX 6.5.30 kernel programs for node 0's Hub. */
#define KERNEL_HQ_DEST_UPPER    0x29008000
#define KERNEL_HQ_DEST_LOWER    0x01800090
#define KERNEL_IRQ_MASK         0x3008a200
#define VC3_CONTROL             0x1e
#define VC3_CONTROL_VINTR       0x1
#define VC3_CONTROL_DISPLAY     0x4

/*
 * A retrace period as frame clocks of a clock, and when retrace k falls
 * after the phase starts: exactly k frames, truncated to the nanosecond.
 * The default is the IRIX 6.5.30 1280x1024 60 Hz table (1065 lines of 840
 * VC3 clocks) at half its 107.25 MHz PLL output, about 59.943 Hz: the
 * timing the IRIX kernel's table gives.
 */
typedef struct MgrasFrameTime {
    uint64_t clocks;
    uint64_t hz;
} MgrasFrameTime;

static const MgrasFrameTime mgras_stock_frame = { 1065 * 840, 53625000 };

static inline int64_t mgras_retrace_at(const MgrasFrameTime *t, uint64_t k)
{
    return k * t->clocks * NANOSECONDS_PER_SECOND / t->hz;
}

/* From retrace k - 1 to retrace k. */
static inline int64_t mgras_retrace_gap(const MgrasFrameTime *t, uint64_t k)
{
    return mgras_retrace_at(t, k) - mgras_retrace_at(t, k - 1);
}

static inline uint64_t mgras_hub_pending(QTestState *q)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(q, 0, HUB_BASE + HUB_PI_INT_PEND0, bytes,
                                    sizeof(bytes)));
    return ldq_be_p(bytes);
}

static inline void mgras_hub_clear(QTestState *q, unsigned int vector)
{
    uint8_t bytes[8];

    stq_be_p(bytes, vector);
    g_assert_true(qtest_memwrite_cpu(q, 0, HUB_BASE + HUB_PI_INT_MODIFY,
                                     bytes, sizeof(bytes)));
}

/*
 * Step to one nanosecond before the next retrace, see none, then step onto
 * it and see exactly one.
 */
static inline void mgras_expect_retrace_in(QTestState *q, int64_t ns,
                                           unsigned int vector)
{
    const uint64_t bit = UINT64_C(1) << vector;
    uint64_t before = mgras_qom_get_uint(q, "x-test-retraces");

    mgras_hub_clear(q, vector);
    qtest_clock_step(q, ns - 1);
    g_assert_cmphex(mgras_hub_pending(q) & bit, ==, 0);
    g_assert_cmpuint(mgras_qom_get_uint(q, "x-test-retraces"), ==, before);
    qtest_clock_step(q, 1);
    g_assert_cmphex(mgras_hub_pending(q) & bit, ==, bit);
    g_assert_cmpuint(mgras_qom_get_uint(q, "x-test-retraces"), ==,
                     before + 1);
}

static inline void mgras_retrace_to_hub_on(QTestState *q, unsigned int vector)
{
    qtest_writel(q, REG_HQ_VECTOR_DEST_UPPER, KERNEL_HQ_DEST_UPPER);
    qtest_writel(q, REG_HQ_VECTOR_DEST_LOWER, KERNEL_HQ_DEST_LOWER);
    qtest_writel(q, REG_HQ_VECTORS, vector << 16);
    qtest_writel(q, REG_IRQ_MASK, KERNEL_IRQ_MASK);
    qtest_writel(q, REG_VC3_INDEXDATA,
                 VC3_INDEXDATA(VC3_CONTROL,
                               VC3_CONTROL_DISPLAY | VC3_CONTROL_VINTR));
}

/* Retraces first .. last of t fall where t puts them, one at a time. */
static inline void mgras_expect_retraces(QTestState *q, const MgrasFrameTime *t,
                                         uint64_t first, uint64_t last,
                                         unsigned int vector)
{
    for (uint64_t k = first; k <= last; k++) {
        mgras_expect_retrace_in(q, mgras_retrace_gap(t, k), vector);
    }
}

static inline void mgras_vc3_sram_load(QTestState *q, uint16_t addr,
                                       const uint16_t *words, size_t n)
{
    qtest_writel(q, REG_VC3_INDEXDATA, VC3_INDEXDATA(0x07, addr));
    for (size_t i = 0; i < n; i++) {
        qtest_writew(q, REG_VC3_RAM, words[i]);
    }
}

/* One DAC register, as the kernel writes the PLL: number byte, data byte. */
static inline void mgras_dac_reg_write(QTestState *q, uint8_t reg,
                                       uint8_t value)
{
    qtest_writeb(q, REG_DAC_LUT_INDEX_LOW, reg);
    qtest_writeb(q, REG_DAC_LUT_DATA_2, value);
}

/*
 * A 640x480-shaped mode, 525 lines of 400 VC3 clocks, in a frame table at
 * 0x380 and two line sequences. The first mixes one- and two-halfword
 * entries and has an entry whose first halfword alone has bit 15 set,
 * which does not end the line; the second ends on a one-halfword entry.
 * Each sequence closes with its own address. Bit 5 of a run's state bits
 * (0x20) puts its line in the picture, which a frame needs to have a mode.
 */
static const uint16_t mgras_vt_line_a[] = {
    (100 << 8) | 0x25, 0x0003,          /* two halfwords, 100 clocks */
    0x0080 | (100 << 8),                /* one halfword, 100 clocks */
    0x8000 | (100 << 8) | 0x01, 0x0000, /* bit 15 on the first only */
    0x8080 | (100 << 8),                /* ends the line: 400 clocks */
    0x0000,
};
static const uint16_t mgras_vt_line_b[] = {
    0x00a0 | (127 << 8), 0x0080 | (127 << 8), 0x0080 | (127 << 8),
    0x8080 | (19 << 8),                 /* 3 x 127 + 19 = 400 clocks */
    0x0010,
};
static const uint16_t mgras_vt_frame[] = {
    0x0000, 25, 0x0010, 500, 0x0000, 0,
};

/*
 * DAC r = 3, v = 13, cntl = 0x75, the IRIX 6.5.30 640x480 60 Hz setting:
 * 33 MHz x 61 / (5 x 8 x 2) = 25.1625 MHz, so the VC3 runs at 12.58125
 * MHz and the frame takes 210,000 of its clocks, about 59.911 Hz.
 */
static const MgrasFrameTime mgras_vga_frame = { 525 * 400, 12581250 };

static inline void mgras_load_vga_timing(QTestState *q)
{
    mgras_vc3_sram_load(q, 0x0000, mgras_vt_line_a,
                        ARRAY_SIZE(mgras_vt_line_a));
    mgras_vc3_sram_load(q, 0x0010, mgras_vt_line_b,
                        ARRAY_SIZE(mgras_vt_line_b));
    mgras_vc3_sram_load(q, 0x0380, mgras_vt_frame,
                        ARRAY_SIZE(mgras_vt_frame));
    qtest_writel(q, REG_VC3_INDEXDATA, VC3_INDEXDATA(0x00, 0x0380));
    mgras_dac_reg_write(q, 0x0c, 3);
    mgras_dac_reg_write(q, 0x0f, 13);
    mgras_dac_reg_write(q, 0x09, 0x75);
    qtest_writel(q, REG_RESET_CONTROL, 0xe8000000);
}
#define REG_GE_REVISION        MGRAS_REG(0x028004)

/*
 * The OpenGL client's own words on the main port, as the IRIX 6.5.30
 * the GL client library frames them: glViewport 0x3310,
 * glClearColor 0xba10, glClear's colour token 0x1500,
 * glShadeModel 0x4704, glColor3f 0x2000020c, glBegin and
 * glEnd for GL_TRIANGLES 0x1a00 and 0x2400, glVertex2f 0x40000008 and
 * glFlush 0x3600.
 */
#define GL_VIEWPORT_HDR       0x00003310
#define GL_CLEAR_COLOR_HDR    0x0000ba10
#define GL_CLEAR_COLOR_BUFFER 0x00001500
#define GL_SHADE_MODEL_HDR    0x00004704
#define GL_COLOR3F_HDR        0x2000020c
#define GL_BEGIN_TRIANGLES    0x00001a00
#define GL_END_TRIANGLES      0x00002400
#define GL_VERTEX2F_HDR       0x40000008
#define GL_FLUSH              0x00003600
#define GL_FLAT               0x1d00

/*
 * The 63-word context image the IRIX kernel wrote for the probe's GL
 * context, a 128x128 window whose top-left pixel is at screen (256, 256)
 * (a captured run, seq 3959112). Word 2 is the window's
 * lower-left corner as (y << 16) | x with y counted up from the bottom of
 * the screen, word 3 is 0x11, and words 11 and 12 are the window's column
 * and row ranges in the 0x147/0x148 layout. The other words are carried
 * over unchanged.
 */
static const uint32_t gl_context_image[MGRAS_CONTEXT_WORDS] = {
    0x39e9, 0x2c000000, 0x2800100, 0x11, 0, 0x124f8, 0xfb50414, 0, 0,
    0xffa3, 0, 0x100017f, 0x28002ff, 0x90240, 0x2800100, 0x90240, 1, 1,
    0x1000100, 0x17f017f, 0x800080, 0x11400000, 8, 0, 0xcac, 0xc004504, 0,
    0xff, 0xff, 0x10, 0, 0, 0, 0, 0, 0, 0x4ff, 0x3ff, 0xffffff, 0xffffff,
};

/*
 * Switch to the GL context whose image word 0 is slot and word 1 status,
 * and whose window has its lower-left pixel at column x and at row y
 * counted from the bottom of the screen.
 */
static inline void mgras_enter_gl_image(QTestState *qts, uint32_t slot,
                                        uint32_t status, uint32_t x, uint32_t y,
                                        uint32_t w, uint32_t h, uint32_t clip)
{
    uint32_t image[MGRAS_CONTEXT_WORDS];

    memcpy(image, gl_context_image, sizeof(image));
    image[0] = slot;
    image[1] = status;
    image[2] = image[14] = (y << 16) | x;
    image[3] = clip;
    image[11] = (x << 16) | (x + w - 1);
    image[12] = (y << 16) | (y + h - 1);

    qtest_writel(qts, REG_PREFIX, 0);
    qtest_writel(qts, REG_ENTRY, MGRAS_ENTRY_WORD);
    qtest_writel(qts, REG_PENDING_ACK, MGRAS_PENDING_FLAGS);
    for (int i = 0; i < MGRAS_CONTEXT_WORDS; i++) {
        qtest_writel(qts, REG_CONTEXT_COMMAND, image[i]);
    }
    g_assert_cmphex(qtest_readl(qts, REG_PENDING) & MGRAS_PENDING_CONTEXT, ==,
                    MGRAS_PENDING_CONTEXT);
    qtest_writel(qts, REG_PENDING_ACK, MGRAS_PENDING_CONTEXT);
}

static inline void mgras_enter_gl_slot(QTestState *qts, uint32_t slot,
                                       uint32_t x, uint32_t y, uint32_t w,
                                       uint32_t h, uint32_t clip)
{
    mgras_enter_gl_image(qts, slot, gl_context_image[1], x, y, w, h, clip);
}

static inline void gl_word(QTestState *qts, uint32_t word)
{
    qtest_writel(qts, REG_CONTEXT_COMMAND, word);
}

static inline void gl_float(QTestState *qts, float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    gl_word(qts, bits);
}

static inline void gl_color3f(QTestState *qts, float r, float g, float b)
{
    gl_word(qts, GL_COLOR3F_HDR);
    gl_float(qts, r);
    gl_float(qts, g);
    gl_float(qts, b);
}

/*
 * Expected yellow spans for the triangle test cases in a 128x128 window.
 * Every other window pixel is the clear color.
 */
typedef struct GlSpan {
    uint8_t row;
    uint8_t left;
    uint8_t right;
} GlSpan;

static const GlSpan gl_triangle_spans[] = {
    {18, 55, 56}, {19, 55, 57}, {20, 55, 57}, {21, 54, 58}, {22, 54, 59},
    {23, 53, 59}, {24, 53, 60}, {25, 52, 60}, {26, 52, 61}, {27, 52, 62},
    {28, 51, 62}, {29, 51, 63}, {30, 50, 64}, {31, 50, 64}, {32, 49, 65},
    {33, 49, 66}, {34, 49, 66}, {35, 48, 67}, {36, 48, 68}, {37, 47, 68},
    {38, 47, 69}, {39, 47, 69}, {40, 46, 70}, {41, 46, 71}, {42, 45, 71},
    {43, 45, 72}, {44, 44, 73}, {45, 44, 73}, {46, 44, 74}, {47, 43, 75},
    {48, 43, 75}, {49, 42, 76}, {50, 42, 77}, {51, 41, 77}, {52, 41, 78},
    {53, 41, 78}, {54, 40, 79}, {55, 40, 80}, {56, 39, 80}, {57, 39, 81},
    {58, 39, 82}, {59, 38, 82}, {60, 38, 83}, {61, 37, 84}, {62, 37, 84},
    {63, 36, 85}, {64, 36, 86}, {65, 36, 86}, {66, 35, 87}, {67, 35, 88},
    {68, 34, 88}, {69, 34, 89}, {70, 33, 89}, {71, 33, 90}, {72, 33, 91},
    {73, 32, 91}, {74, 32, 92}, {75, 31, 93}, {76, 31, 93}, {77, 31, 94},
    {78, 30, 95}, {79, 30, 95}, {80, 29, 96}, {81, 29, 97}, {82, 28, 97},
    {83, 28, 98}, {84, 28, 98}, {85, 27, 99}, {86, 27, 100}, {87, 26, 100},
    {88, 26, 101}, {89, 25, 102}, {90, 25, 102}, {91, 25, 103}, {92, 24, 104},
    {93, 24, 104}, {94, 23, 105}, {95, 23, 106}, {96, 23, 106}, {97, 22, 107},
    {98, 22, 107}, {99, 21, 108}, {100, 21, 109}, {101, 20, 109},
    {102, 20, 110}, {103, 20, 111}, {104, 19, 105}, {105, 19, 93},
    {106, 18, 81}, {107, 18, 69}, {108, 17, 57}, {109, 17, 45}, {110, 17, 33},
    {111, 16, 21},
};

/*
 * The GL client's matrix, depth and buffer words as the recorded probe
 * streams of a captured run carry them (glMatrixMode
 * 0x2a04, glLoadIdentity 0x2c00, glLoadMatrixf 0x2b40 with 16 floats in
 * memory order, glMultMatrixf 0x2d40, glFrustum 0x3418 and glOrtho 0x3518
 * with the six arguments as floats, glEnable(GL_DEPTH_TEST) 0x6604 with 1,
 * glDepthFunc 0x4304 with func - 0x200, glClearDepth 0xbc04 with the
 * 24-bit value, glClear's depth token 0x4a00, glDepthMask 0x3c04, the
 * draw-buffer triple 0x490c and the kernel's bank token 0x9808).
 */
#define GL_MATRIX_MODE_HDR    0x00002a04
#define GL_LOAD_MATRIX_HDR    0x00002b40
#define GL_LOAD_IDENTITY      0x00002c00
#define GL_ORTHO_HDR          0x00003518
#define GL_DEPTH_TEST_HDR     0x00006604
#define GL_DEPTH_FUNC_HDR     0x00004304
#define GL_DEPTH_MASK_HDR     0x00003c04
#define GL_CLEAR_DEPTH_HDR    0x0000bc04
#define GL_CLEAR_DEPTH_BUFFER 0x00004a00
#define GL_DRAW_BUFFER_HDR    0x0000490c
#define GL_VERTEX3F_HDR       0x2000000c
#define GL_MODELVIEW          0x1700
#define GL_PROJECTION         0x1701
#define GL_TEXTURE            0x1702
#define GL_DEPTH_LESS         1
#define GL_DEPTH_NEVER        0
#define GL_DEPTH_ALWAYS       7

static inline void gl_vertex3f(QTestState *qts, float x, float y, float z)
{
    gl_word(qts, GL_VERTEX3F_HDR);
    gl_float(qts, x);
    gl_float(qts, y);
    gl_float(qts, z);
}

/*
 * Context image word 0 names the context's GL state: 0x3bcd and 0x5420
 * for the two probe clients of a captured run, which
 * never re-send their state after a switch. The tests give both contexts
 * the same window, so a model that keyed state by the window, or kept one
 * state for the board, fails them.
 */
#define GL_SLOT_A             0x3bcd
#define GL_SLOT_B             0x5420
#define GL_SLOT_DEFAULT       0xb27
#define GL_CONTEXT_OPENER     0x00000600

static inline void gl_enter_slot(QTestState *qts, uint32_t slot)
{
    mgras_enter_gl_slot(qts, slot, 256, 640, 128, 128, 0x11);
}

/*
 * The matrix stack and transform commands, named by the client's own
 * display-list decoder: glPushMatrix 0x2f00, glPopMatrix 0x2e00,
 * glRotatef 0x3010 (angle in degrees, x, y, z), glScalef 0x310c and
 * glTranslatef 0x320c.
 */
#define GL_PUSH_MATRIX        0x00002f00
#define GL_POP_MATRIX         0x00002e00
#define GL_ROTATE_HDR         0x00003010
#define GL_SCALE_HDR          0x0000310c
#define GL_TRANSLATE_HDR      0x0000320c

#define GL_DITHER_HDR         0x00006704
#define GL_BEGIN_LINES        0x00001700
#define GL_BEGIN_LINE_STRIP   0x00001800
#define GL_BEGIN_LINE_LOOP    0x00001900
#define GL_BEGIN_TRI_STRIP    0x00001b00
#define GL_BEGIN_QUADS        0x00001d00
#define GL_BEGIN_POLYGON      0x00001f00
#define GL_END_OF(begin)      ((begin) + 0x0a00)

/*
 * The state-query routine's 0xa20c query: an index, then a1 and a2, answered at
 * 0x028004 once flag bit 17 is set. The indices are the ones the
 * hq3_revB_HQ4.u symbol table gives, which the library loads for a board
 * reporting GE revision 2 with one GE: GL_MODELVIEW_MATRIX 0x3a + i and
 * GL_PROJECTION_MATRIX 0x4a + i with a1 0, read as floats into the
 * result's element i; GL_MATRIX_MODE 0x29, read as answer + 0x1701;
 * GL_VIEWPORT 0xc1d to 0xc20 and GL_SHADE_MODEL 0xc19 as integers;
 * GL_COLOR_CLEAR_VALUE 0xc0a to 0xc0d as floats.
 */
#define GL_Q_MODELVIEW        0x3a

/*
 * glRasterPos2f and 3f are 0x40003808 and 0x2000380c with their floats. The
 * raster-position queries in the hq3_revB_HQ4.u column: x, y, z and w at
 * 0x359, 0x35a, 0x35b and 0x350, the valid bit at 0x35c, the colour at 0x351
 * to 0x354, the texture coordinates at 0x355 to 0x358 and the distance at
 * 0x34b. The client adds the double -49151.5 to the x and y words before
 * returning them, and ANDs the valid word with a mask from the microcode's
 * symbol table whose value is not recorded.
 */
#define GL_RASTER_POS2F_HDR   0x40003808
#define GL_RASTER_POS3F_HDR   0x2000380c
#define GL_Q_RASTER_X         0x359
#define GL_Q_RASTER_Y         0x35a
#define GL_Q_RASTER_Z         0x35b
#define GL_Q_RASTER_VALID     0x35c
#define GL_Q_RASTER_COLOR     0x351
#define GL_Q_RASTER_TEXCOORD  0x355
#define GL_Q_RASTER_DISTANCE  0x34b
#define GL_RASTER_BIAS        49151.5

#define GL_TEX_COORD3I_HDR    0x3800080c
#define GL_TEX_COORD2F_HDR    0x40000808
#define GL_TEX_COORD4F_HDR    0x00000810

static inline void gl_migrate(void (*setup)(QTestState *),
                              void (*check)(QTestState *));

/*
 * glBitmap, as the IRIX 6.5.30 GL client's bitmap routine forms
 * it for a small image: 0x9420, a flags word, the width and height, xorig,
 * yorig, xmove and ymove as floats and the image's length in words; then
 * an inline data block of the image's bytes in memory order, its offset
 * in the first word in bits 23:22 when the image is not word aligned, and
 * a zero word when the number of words sent is odd. The flags word is
 * ((8 - ceil(width / 8) % 8) % 8) << 14 | 0xf, 0x1800f for gr_osview's
 * 16-pixel images. The raster-position update routine sends 0xd608 with xmove
 * and ymove for an empty image.
 */
#define GL_BITMAP_HDR         0x00009420
#define GL_INLINE_BLOCK       0x80000000

/*
 * The colour-index client's words (the IRIX 6.5.30 GL client
 * library): the colour-index initializer sends 0x0a04 with the visual's index
 * bits, 8 in gr_osview's context setup, and the RGB initializer 0x0900.
 * glIndexs is 0x19000202 with the short in bits 31:16, glIndexi 0x18000204,
 * glIndexf 0x00000204, glIndexMask 0x3d04 and glClearIndex 0xbd04 with the
 * index as a float.
 */
#define GL_INIT_CI_HDR        0x00000a04
#define GL_INIT_RGB           0x00000900
#define GL_INDEXS_HDR         0x19000202
#define GL_INDEX_MASK_HDR     0x00003d04
#define GL_CLEAR_INDEX_HDR    0x0000bd04
#define GL_BEGIN_POLYGON      0x00001f00
#define GL_END_POLYGON        0x00002900
#define GL_Q_RASTER_INDEX     0x351

/*
 * Pixel image transfers as the IRIX 6.5.30 GL client sends them
 * (hw/misc/sgi-mgras-gl.c, mgras_gl_pixels_start()): GE parameter loads,
 * header 0x8000 or 0xcd00 with the byte length 0x20 + 4 * (a + b) and a
 * seven-word head before two lists; the program at 0x13b, the unpack
 * routine's word in its parameters, the zoom at 0x191 and the window
 * rectangle at 0xe34; then 0x8d20 and eight words, the first the image's
 * words a row; then the image, inline one block a row, or by a DMA
 * transfer kicked with 0xa7. The values are the ones a captured run took from
 * ipaste, imgview and mandel.
 */
#define GL_GE_CRAM            0x80
#define GL_GE_ERAM            0xcd
#define GL_PIXELS_HDR         0x00008d20
#define GL_GE_PROGRAM         0x13b
#define GL_GE_UNPACK          0xd91
#define GL_GE_ZOOM            0x191
#define GL_GE_BOX             0xe34

enum {
    GL_PIX_4UB, GL_PIX_3UB, GL_PIX_INDEX, GL_PIX_SCALED, GL_PIX_4UB_AS_3,
};

/* 0x8d20's last word: 0x18 before inline rows, 0x99 before a DMA. */
#define GL_PIXELS_INLINE      0x18
#define GL_PIXELS_BY_DMA      0x99

/*
 * The DMA form, as ipaste sends it: a node-local page list beginning at
 * page 7, an image at page 7 of rows pitch bytes apart, and a kick of slot
 * 3 with bit 4 clear.
 */
#define GL_PIX_DMA_LIST       0x2000u
#define GL_PIX_DMA_SRC        0x7000u
#define GL_PIX_DMA_WIDGET     9u

static inline void gl_color4f(QTestState *qts, float r, float g, float b,
                              float a);
#define TEX_RECORDS           0x00007c08
#define TEX_ON                0x00000b00
#define TEX_OFF               0x00000c00
#define TEX_T_OFFSET          0x00005f04
#define TEX_LOAD_OPEN         0x00009b00
#define TEX_LOAD_CLOSE        0x00009c00
#define TEX_TABLE             0x0000ec10
#define TEX_SAVE_RSS          0x0000d214
#define TEX_RESTORE_RSS       0x0000d300
#define TEX_PAIRS             0x00007f08
#define TEX_TEXMODE1          0x111
#define TEX_TEXMODE2          0x180
#define TEX_TXSIZE            0x181
#define TEX_TXLOD             0x183
#define TEX_TXCLAMPSIZE       0x18c
#define TEX_TXADDR            0x190
#define TEX_TXMIPMAP          0x191
#define TEX_TL_MODE           0x1a1
#define TEX_TL_SPEC           0x1a2
/* The traced values: TEXMODE1 with texturing on, and the RGBA4 load. */
#define TEX_TEXMODE1_ON       0x40859
#define TEX_TL_MODE_RGBA4     0x34006
#define TEX_TL_MODE_RGBA8     0x34026
#define TEX_TEXMODE2_RGBA4    0x10000
#define TEX_TEXMODE2_RGBA8    0x10004
/* A 4-by-2 level 0, and TXSIZE's two copies of its log2 size. */
#define TEX_SPEC_4X2          0x120
#define TEX_TXSIZE_4X2        0x1212

#define GL_CLIP_SPAN(first, last) (((first) << 16) | (last))

/*
 * Migrate a guest that setup has driven to a fresh destination, and hand
 * the destination to check.
 */
static inline void gl_migrate(void (*setup)(QTestState *),
                              void (*check)(QTestState *))
{
    g_autofree char *tmpfs = NULL;
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_cmdline = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-mgras-gl-state-XXXXXX", &err);
    g_assert_no_error(err);
    path = g_build_filename(tmpfs, "migrate.bin", NULL);
    uri = g_strdup_printf("file:%s", path);
    from = qtest_init(MIGRATION_ARGS);

    setup(from);
    sgi_migrate_stopped(from, uri);
    qtest_quit(from);

    dest_cmdline = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_cmdline);
    sgi_wait_migration_status(to, "completed", 30);
    check(to);
    g_assert_cmphex(mgras_qom_get_uint(to, "x-test-error"), ==, 0);

    qtest_quit(to);
    g_remove(path);
    g_rmdir(tmpfs);
}

/*
 * glDepthRange is 0x4808 and near and far as floats, which the client does not
 * clamp; GL_DEPTH_RANGE is queried at
 * 0xc21 and 0xc22 and read as floats. OpenGL 1.2.1 (2.10.1) starts the range at
 * [0, 1] and clamps each value to [0, 1].
 */
#define GL_DEPTH_RANGE_HDR    0x00004808
#define GL_Q_DEPTH_RANGE      0xc21

/*
 * The raster-state queries: 0x2ca holds
 * the depth function in bits 2:0, read as GL_NEVER + (answer & 7), and
 * the write mask, true when bits 27:4 are all set; 0x288 holds dither in
 * bit 0, stencil and alpha test in bits 4 and 6 and the logic op in bits
 * 29:26, read as GL_CLEAR + op. glEnable and glDisable of GL_DITHER send
 * 0x6704 with 3 and 0; glDepthFunc 0x4304 the function less GL_NEVER;
 * glDepthMask 0x3c04 the flag. Stencil, alpha and logic op are not
 * tracked and answer OpenGL's initial state; so do 0x286, 0x2c6, 0x2c8
 * and 0x2cc, packed as the context setup's 0x7c08 block gives them.
 */
#define GL_DITHER_HDR         0x00006704
#define GL_Q_FILL_ENABLES     0x286
#define GL_Q_PIXEL_ENABLES    0x288
#define GL_Q_STENCIL          0x2c6
#define GL_Q_STENCIL_MASKS    0x2c8
#define GL_Q_ALPHA            0x2cc

/*
 * Lighting as the client sends it:
 * glLightfv one header per parameter with the light's number and floats,
 * glMaterialfv 0x1118 with face, parameter and four floats,
 * glLightModelfv(GL_LIGHT_MODEL_AMBIENT) 0x570c with three floats,
 * GL_LIGHT_MODEL_TWO_SIDE 0x5904 with an integer, glColorMaterial on the
 * front face 0xbf04 with the parameter, glEnable(GL_COLOR_MATERIAL)
 * 0xc200. glGetLightfv sends 0xef08 with the light's number and the
 * parameter, glGetMaterialfv 0xee08 with the face and the parameter, and
 * both then query 0x3ba to 0x3bd, reading four floats.
 */
#define GL_LIGHT_DIFFUSE_HDR  0x00001314
#define GL_MATERIAL_HDR       0x00001118
#define GL_LIGHT_MODEL_AMBIENT_HDR 0x0000570c
#define GL_LIGHT_MODEL_TWO_SIDE_HDR 0x00005904
#define GL_COLOR_MATERIAL_ON  0x0000c200
#define GL_GET_LIGHT_HDR      0x0000ef08
#define GL_Q_READBACK         0x3ba
#define GL_FRONT_FACE         0x404
#define GL_BACK_FACE          0x405
#define GL_DIFFUSE            0x1201

/*
 * The lighting enables and normals as the client sends them:
 * glEnable and glDisable(GL_LIGHTING) 0x0d00 and 0x0e00 alone,
 * glEnable(GL_LIGHTi) 0x7104 and i, glDisable 0xa004 and i,
 * glEnable/glDisable(GL_NORMALIZE) 0xa304 with 1 or 0, glNormal3f 0x070c,
 * glNormal3d 0x12000718 with three doubles high word first, glNormal3i
 * 0x1c00070c, glNormal3s 0x1d000706 with x and y in one word and z in the
 * high half of a second, glNormal3b 0x1c800703 with x, y and z from bit
 * 31 down, and glLightModel(GL_LIGHT_MODEL_TWO_SIDE) 0x5904.
 */
#define GL_LIGHTING_ON        0x00000d00
#define GL_LIGHT_ON_HDR       0x00007104
#define GL_NORMALIZE_HDR      0x0000a304
#define GL_NORMAL3F_HDR       0x0000070c

/*
 * IRIS GL's colour and normal rule as the client sends it for
 * glIglooInterfaceSGIX: 0x0000dd00 then 0x00010200 turn it on in
 * LMC_COLOR mode, 0x0000df00 and 0x0000de00 turn it off.
 */
#define GL_IRIS_LMC_COLOR     0x0000dd00
#define GL_IRIS_LMC_OTHER     0x0000de00
#define GL_IRIS_RULE_OFF      0x0000df00
#define GL_IRIS_RULE_ON       0x00010200

/*
 * Polygon culling as the client sends it (the cull-face routine, the
 * front-face routine, and the enable and disable routines for
 * GL_CULL_FACE): 0x7404 and the face, 0x5604 and the direction,
 * 0x7200 and 0x7300 alone.
 */
#define GL_CULL_ON            0x00007200
#define GL_CULL_FACE_HDR      0x00007404
#define GL_FRONT_FACE_HDR     0x00005604
#define GL_FRONT_AND_BACK     0x408
#define GL_CW                 0x900

/*
 * The per-fragment operations as the client sends them. Each scene draws
 * over the probe window's 128x128 viewport; gl_fill_window() covers all
 * of it in one colour at normalized-device depth z.
 */
static inline void gl_fill_window_at(QTestState *qts, float r, float g, float b,
                                     float z)
{
    gl_color3f(qts, r, g, b);
    gl_word(qts, GL_BEGIN_QUADS);
    gl_vertex3f(qts, -1, -1, z);
    gl_vertex3f(qts, 1, -1, z);
    gl_vertex3f(qts, 1, 1, z);
    gl_vertex3f(qts, -1, 1, z);
    gl_word(qts, GL_END_OF(GL_BEGIN_QUADS));
}

static inline void gl_fill_window(QTestState *qts, float r, float g, float b)
{
    gl_fill_window_at(qts, r, g, b, 0);
}

/*
 * glScissor (the scissor routine): 0x3910 and x, width - 1, y,
 * height - 1; glEnable and glDisable of GL_SCISSOR_TEST: 0x6e04 and 1 or
 * 0. GL_SCISSOR_BOX is queried at 0xc24 to 0xc27 as x, y and the last
 * column and row, and GL_SCISSOR_TEST at 0xc28.
 */
#define GL_SCISSOR_HDR        0x00003910
#define GL_SCISSOR_TEST_HDR   0x00006e04
#define GL_Q_SCISSOR_BOX      0xc24
#define GL_Q_SCISSOR_TEST     0xc28

/*
 * glAlphaFunc (the alpha-function routine): 0x3e08, the function less
 * GL_NEVER and the reference as a 12-bit fraction; glEnable and glDisable
 * of GL_ALPHA_TEST: 0x6404 and 1 or 0. GL_ALPHA_TEST is bit 6 of query
 * 0x288, and GL_ALPHA_TEST_FUNC and _REF bits 2:0 and 14:3 of 0x2cc.
 */
#define GL_ALPHA_FUNC_HDR     0x00003e08
#define GL_ALPHA_TEST_HDR     0x00006404
#define GL_COLOR4F_HDR        0x00000210
#define GL_GREATER            4

static inline void gl_color4f(QTestState *qts, float r, float g, float b,
                              float a)
{
    gl_word(qts, GL_COLOR4F_HDR);
    gl_float(qts, r);
    gl_float(qts, g);
    gl_float(qts, b);
    gl_float(qts, a);
}

/*
 * The stencil test as the client sends it: glStencilFunc 0x410c with the
 * function less GL_NEVER, the reference and the mask; glStencilOp 0x420c
 * with GL_KEEP 0, GL_ZERO 1, GL_REPLACE 2, GL_INCR 3, GL_DECR 4 and
 * GL_INVERT 5; glStencilMask 0x3a04; glClearStencil 0xbe04; glClear's
 * stencil buffer 0x4c00; GL_STENCIL_TEST 0x6f04 and 1 or 0. Query 0x288
 * bit 4 is the enable, 0x2c6 holds the function in bits 2:0, the
 * operations in 5:3, 8:6 and 11:9 and the reference in 19:12, 0x2c8 the
 * value and write masks in bits 7:0 and 15:8, and 0xc14 the clear value.
 */
#define GL_STENCIL_FUNC_HDR   0x0000410c
#define GL_STENCIL_OP_HDR     0x0000420c
#define GL_STENCIL_MASK_HDR   0x00003a04
#define GL_CLEAR_STENCIL_HDR  0x0000be04
#define GL_CLEAR_STENCIL_BUFFER 0x00004c00
#define GL_STENCIL_TEST_HDR   0x00006f04
#define GL_CLEAR_DEPTH_BUFFER 0x00004a00
#define GL_STENCIL_EQUAL      2
#define GL_STENCIL_ALWAYS     7
#define GL_OP_KEEP            0
#define GL_OP_REPLACE         2
#define GL_OP_INCR            3

/*
 * Blending as the client sends it: glBlendFunc 0x3f08 and the two
 * factors' enumerants, glBlendEquationEXT 0x6004 and the equation's,
 * glBlendColorEXT 0xd910 and four floats, GL_BLEND 0x6504 and 1 or 0.
 * GL_BLEND is query 0xc4a and GL_BLEND_SRC, _DST and _EQUATION 0xc4b to
 * 0xc4d.
 */
#define GL_BLEND_FUNC_HDR     0x00003f08
#define GL_BLEND_EQUATION_HDR 0x00006004
#define GL_BLEND_COLOR_HDR    0x0000d910
#define GL_BLEND_HDR          0x00006504
#define GL_SRC_ALPHA          0x302
#define GL_FUNC_ADD           0x8006

/*
 * The logical operation as the client sends it: glLogicOp 0x4004 and the
 * operation less GL_CLEAR, 0x6b04 and 1 or 0 to enable it; query 0x288
 * holds the operation in bits 29:26.
 */
#define GL_LOGIC_OP_HDR       0x00004004
#define GL_LOGIC_OP_ENABLE_HDR 0x00006b04
#define GL_LOGIC_XOR          6

/*
 * glColorMask as the client sends it: 0x3b04 and red in bit 0, green 1,
 * blue 2, alpha 3, the bits the write-mask query 0x32b answers in an RGBA
 * context.
 */
#define GL_COLOR_MASK_HDR     0x00003b04

/*
 * Fog as the client sends it: GL_FOG_COLOR 0xb410 and four floats,
 * GL_FOG_START 0xb504, GL_FOG_END 0xb604 and GL_FOG_DENSITY 0xb704 and a
 * float, GL_FOG_INDEX 0xb804 and GL_FOG_MODE 0xb904 and an integer,
 * GL_FOG 0x6804 and 1 or 0. Query 0x286 holds the enable in bit 17, 0xbce
 * the mode, 0xbcf to 0xbd1 density, start and end, 0xbd2 to 0xbd5 the
 * colour and 0xbd6 the index.
 */
#define GL_FOG_COLOR_HDR      0x0000b410
#define GL_FOG_START_HDR      0x0000b504
#define GL_FOG_END_HDR        0x0000b604
#define GL_FOG_MODE_HDR       0x0000b904
#define GL_FOG_HDR            0x00006804
#define GL_LINEAR             0x2601

/*
 * Polygon offset as the client sends it: 0xe70c, the factor, the bias
 * and 1.0 for glPolygonOffsetEXT, or the factor, the units and 1.1 for
 * glPolygonOffset; 0xe804 and the fill, line and point enables in bits 0
 * to 2. GL_POLYGON_OFFSET_FACTOR, _BIAS_EXT and _UNITS are queries 0xca2
 * to 0xca4.
 */
#define GL_POLYGON_OFFSET_HDR 0x0000e70c
#define GL_OFFSET_ENABLES_HDR 0x0000e804

/*
 * Client clip planes as the client sends them: glClipPlane 0xa514, the
 * plane's enumerant and four floats in object coordinates; 0xa604 and
 * 0xa704 and the enumerant to enable and disable one. Query 0xb87 + i's
 * sign bit is GL_CLIP_PLANEi's enable, and 0xb8d + 4i + k coefficient k.
 */
#define GL_CLIP_PLANE_HDR     0x0000a514
#define GL_CLIP_PLANE_ON_HDR  0x0000a604
#define GL_CLIP_PLANE_OFF_HDR 0x0000a704
#define GL_CLIP_PLANE0        0x3000

/*
 * Point, line and polygon state as the client sends it: glLineWidth
 * 0x4504 and glPointSize 0x4d04 and a float; glLineStipple 0x4608, the
 * repeat less 1 and the pattern bit-reversed; glPolygonMode 0xa808, face
 * and mode; GL_LINE_SMOOTH 0x6904, GL_LINE_STIPPLE 0x6a04,
 * GL_POINT_SMOOTH 0x6c04 and GL_POLYGON_STIPPLE 0x6d04 and 1 or 0. The
 * queries: 0xc3d and 0xc3e the size and width, 0xc3f and 0xc40 the cull
 * face and front face, 0xc17 and 0xc18 the polygon modes, 0xc30 the line
 * smoothing, 0xc46 and 0xc47 the stipple as it was sent, and bits 0 and 5
 * of 0x286 the polygon and line stipple enables.
 */
#define GL_LINE_WIDTH_HDR     0x00004504
#define GL_POINT_SIZE_HDR     0x00004d04
#define GL_LINE_STIPPLE_HDR   0x00004608
#define GL_POLYGON_MODE_HDR   0x0000a808
#define GL_LINE_SMOOTH_HDR    0x00006904
#define GL_LINE_STIPPLE_ON_HDR 0x00006a04
#define GL_POLYGON_STIPPLE_HDR 0x00006d04
#define GL_Q_POINT_SIZE       0xc3d
#define GL_Q_LINE_SMOOTH      0xc30
#define GL_LINE_MODE          0x1b01

/*
 * GL_TEXTURE_MATRIX is queried at 0x6a + i, column-major like the other
 * matrices, and GL_TEXTURE_STACK_DEPTH at 0x923, returned as
 * ((answer - 0xb45) >> 4) + 1 with 0xb45 a hq3_revB_HQ4.u symbol-table
 * word. glMatrixMode(GL_TEXTURE) sends 0x2a04 with
 * 0x1702.
 */
#define GL_Q_TEXTURE          0x06a
#define GL_Q_TEXTURE_DEPTH    0x923

/*
 * The kernel's context eviction (sgi-mgras-gl.c, "Context eviction") as
 * a captured run captured it from i3dm: context 0x9d19's
 * 0x1854 ERAM words read out by a DMA read kicked 0xbd from DMA-map slot
 * 2, then that host image written back into 0x5420 in chunks of 0x384
 * words kicked 0xa5. Here node 0's page list maps pages 7 to 14.
 */
#define GL_EVICT_LIST         0x2000u
#define GL_EVICT_FROM         0x9d19
#define GL_EVICT_TO           0x5420
#define GL_EVICT_WORDS        0x1854
#define GL_EVICT_CHUNK        0x384
#define GL_ERAM_READ_HDR      0x0000fc08
#define GL_ERAM_COUNT_HDR     0x0000fd04
#define GL_ERAM_WRITE_HDR     0x0000fb08
#define GL_ERAM_END           0x0000fa00
#define GL_ERAM_READ_KICK     0xbd
#define GL_ERAM_WRITE_KICK    0xa5

#endif /* SGI_MGRAS_TEST_H */
