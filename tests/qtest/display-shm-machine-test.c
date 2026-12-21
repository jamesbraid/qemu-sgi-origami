/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The display protocol version 4 producer on real sources: the SGI scanout,
 * which resolves its lines into the console surface, and a 2D PCI device,
 * which owns a surface of its own. Each frame is checked against what
 * QMP screendump reads from the same console, and consoles the producer
 * cannot publish are announced as unsupported. POSIX hosts only.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "display-shm-viewer.h"

#define OCTANE2_CPU "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
    "reset-mode=0x1aa683"
#define VPRO_SHORT 0x1b000000ULL
#define VPRO_PATH "/machine/module0/widget-11"
#define ODSY_BACKEND_SELECT 0x400000
#define VPRO_CMD_FIFO 0x110000
#define VPRO_FIFO_EMPTY (1u << 16)
#define ODSY_BACKEND_HDR(index, count) \
    (0x30000000u | ((uint32_t)(index) << 14) | (count))
#define ODSY_DISPMODE_RGB 0x009655a6u
#define ODSY_CURSOR_POSITION 0x2580
#define ODSY_CURSOR_CONTROL 0x2581
#define ODSY_SWAP_ARM 0x10b4
#define ODSY_SWAP_ARM_BIT 0x01000000
#define ODSY_FIFO 0x110000
#define ODSY_ROUTE_DEST_UPPER 0x1044
#define ODSY_ROUTE_DEST_LOWER 0x104c
#define ODSY_ROUTE_VECTORS 0x1054
#define VPRO_RETRACE_VECTOR 10
#define VPRO_DMA_VECTOR 11
#define HEART_CLEAR 0x0ff10028ULL
#define HEART_PENDING 0x0ff10030ULL

#define MGRAS_VC3_INDEXDATA     (0x1b000000ULL + 0x072038)
#define MGRAS_VC3_WORD(index, data) \
    (((uint32_t)(index) << 24) | ((uint32_t)(data) << 8))
#define MGRAS_CURSOR_ORIGIN     31
#define MGRAS_DCB               (0x1b000000ULL + 0x070000)
#define MGRAS_CMAP_ADDRESS      0xc30
#define MGRAS_CMAP_DATA         0xd18
#define MGRAS_VC3_RAM           (0x1b000000ULL + 0x072190)
#define GBE_BASE                0x16000000ULL
#define GBE_CTRLSTAT            (GBE_BASE + 0)
#define GBE_DOTCLOCK            (GBE_BASE + 4)
#define GBE_VT(n)               (GBE_BASE + 0x10000 + (n) * 4)
#define GBE_CRS_0               (GBE_BASE + 0x70000)
#define GBE_CRS_CTL             (GBE_BASE + 0x70004)

/* The test head is head 0; the first head of the machine follows it. */
#define SGI_HEAD 1

static char *sock_dir;
static char *sock_path;
static char *prom_path;

typedef enum SharedKind {
    SHARED_NONE,
    SHARED_SGI,
    SHARED_SGI_VSYNC,
    SHARED_IMPACT,
    SHARED_KONA,
    SHARED_MALTA,
} SharedKind;

static QTestState *shared_qts;
static SharedKind shared_kind;

static void shared_finish(void)
{
    if (shared_qts) {
        qtest_quit(shared_qts);
        shared_qts = NULL;
    }
    shared_kind = SHARED_NONE;
}

static void qom_set_bool(QTestState *qts, const char *path, const char *prop,
                         bool value)
{
    qtest_qmp_assert_success(qts,
        value ? "{'execute': 'qom-set', 'arguments': {'path': %s, "
                "'property': %s, 'value': true}}" :
                "{'execute': 'qom-set', 'arguments': {'path': %s, "
                "'property': %s, 'value': false}}",
        path, prop);
}

static void qom_set_path_u32(QTestState *qts, const char *path,
                             const char *prop, uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': %s, 'value': %u}}", path, prop, value);
}

static uint64_t qom_u64(QTestState *qts, const char *prop);
static uint64_t cpu_frames(QTestState *qts);
static uint64_t impact_composed_rows(QTestState *qts);

static void backend_push(QTestState *qts, uint32_t word)
{
    qtest_writel(qts, VPRO_SHORT + ODSY_BACKEND_SELECT, word);
}

/* An RGB screen with an identity colour table: a written pixel shows as is. */
static void display_identity(QTestState *qts)
{
    /* The screen the X server programs: 1280 by 1024 of 16-byte pixels. */
    static const uint32_t pbj[] = {
        0x142000, 0x2000, 1280, 1024, 0, 0, 0, 80, 0, 3,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(pbj); i++) {
        if (pbj[i]) {
            backend_push(qts, ODSY_BACKEND_HDR(0x2800 + i, 1));
            backend_push(qts, pbj[i]);
        }
    }
    backend_push(qts, ODSY_BACKEND_HDR(0x2900, 1));
    backend_push(qts, ODSY_DISPMODE_RGB);
    backend_push(qts, ODSY_BACKEND_HDR(0x1a00, 0x600));
    for (uint32_t i = 0; i < 0x600; i++) {
        uint32_t v = i < 0x200 ? i >> 2 :
                     i < 0x400 ? ((i - 0x200) >> 1) + 0x80 :
                     (i - 0x300) + 0x100;

        backend_push(qts, v << 20 | v << 10 | v);
    }
}

static void set_test_pixel(QTestState *qts, uint32_t x, uint32_t y,
                           uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel-x', 'value': %u}}", VPRO_PATH, x);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel-y', 'value': %u}}", VPRO_PATH, y);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel', 'value': %u}}", VPRO_PATH, value);
}

/* ---- screendump -------------------------------------------------------- */

typedef struct Dump {
    unsigned w, h;
    uint8_t *rgb;
} Dump;

static void dump_take(QTestState *qts, Dump *d)
{
    g_autofree char *path = NULL;
    g_autofree char *data = NULL;
    gsize len;
    int fd = g_file_open_tmp("display-shm-dump-XXXXXX.ppm", &path, NULL);
    unsigned maxv, off;

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s}}", path);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    unlink(path);
    g_assert_cmpint(sscanf(data, "P6\n%u %u\n%u\n%n", &d->w, &d->h, &maxv,
                           (int *)&off), ==, 3);
    g_assert_cmpuint(maxv, ==, 255);
    g_assert_cmpuint(len - off, ==, (gsize)d->w * d->h * 3);
    d->rgb = g_memdup2(data + off, len - off);
}

static uint32_t dump_px(const Dump *d, unsigned x, unsigned y)
{
    const uint8_t *p = d->rgb + ((size_t)y * d->w + x) * 3;

    return p[0] << 16 | p[1] << 8 | p[2];
}

/* The frame is the console's picture, X bytes aside. */
static void check_against_dump(Viewer *v, const VFrame *f, const Dump *d)
{
    const VHead *h = &v->head[f->head];

    g_assert_cmpuint(h->width, ==, d->w);
    g_assert_cmpuint(h->height, ==, d->h);
    for (unsigned y = 0; y < h->height; y++) {
        for (unsigned x = 0; x < h->width; x++) {
            g_assert_cmphex(v_px(v, f, x, y), ==, dump_px(d, x, y));
        }
    }
}

static bool fresh(Viewer *v, unsigned head, uint64_t seen, VFrame *f)
{
    v_request(v, head, DSHM_REQ_FRAME, seen, 0, DSHM_REQ_SAMPLE_NOW);
    return v_frame(v, f, V_WAIT_MS);
}

/*
 * The producer paces a source's late marks by a retrace, which needs the
 * clock to move, so a frame that follows them takes some steps.
 */
static bool frame_stepping(QTestState *qts, Viewer *v, VFrame *f)
{
    for (int i = 0; i < 400; i++) {
        qtest_clock_step(qts, 5000000);
        if (v_frame(v, f, 50)) {
            return true;
        }
    }
    return false;
}

/* ---- The SGI scanout ---------------------------------------------------- */

static QTestState *start_sgi(void)
{
    shared_finish();
    return qtest_initf("-M octane2 -m 256M -cpu %s -bios %s -S -display none "
                       "-serial none -monitor none "
                       "-device display-shm,path=%s,x-test=on",
                       OCTANE2_CPU, prom_path, sock_path);
}

static QTestState *shared_sgi(void)
{
    if (shared_kind != SHARED_SGI) {
        shared_qts = start_sgi();
        shared_kind = SHARED_SGI;
    } else {
        qtest_qmp_assert_success(shared_qts, "{'execute': 'stop'}");
        qom_set_bool(shared_qts, VPRO_PATH, "x-test-tap", false);
        qom_set_path_u32(shared_qts, VPRO_PATH, "x-test-compose-delay-ms", 0);
        qom_set_path_u32(shared_qts, VPRO_PATH, "x-test-mark-in-compose", 0);
        qom_set_path_u32(shared_qts, VPRO_PATH, "x-test-compose-fault", 0);
        qom_set_path_u32(shared_qts, VPRO_PATH, "x-test-pixel-x", 0);
        qom_set_path_u32(shared_qts, VPRO_PATH, "x-test-pixel-y", 0);
        qtest_system_reset(shared_qts);
    }
    return shared_qts;
}

static QTestState *shared_sgi_vsync(void)
{
    if (shared_kind != SHARED_SGI_VSYNC) {
        shared_qts = start_sgi();
        qtest_irq_intercept_out_named(shared_qts, VPRO_PATH, "sgi-vsync");
        shared_kind = SHARED_SGI_VSYNC;
    } else {
        qtest_qmp_assert_success(shared_qts, "{'execute': 'stop'}");
        qtest_system_reset(shared_qts);
    }
    return shared_qts;
}

static Viewer *open_sgi(void)
{
    return v_open(sock_path, (VOpts) { .credit = 1, .test = true,
                                       .steer = true,
                                       .features = DSHM_FEAT_INPUT });
}

/* One changed pixel is one line of damage, and the frame is the screendump. */
static void test_sgi_resolve(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    VFrame f, g;
    Dump d;
    uint64_t n, produced, resolved;

    g_assert_true(v->head[SGI_HEAD].present);
    g_assert_cmpuint(v->head[SGI_HEAD].pointer_mode, ==, DSHM_POINTER_STEERED);
    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    g_assert_cmpuint(f.damage_kind, ==, DSHM_DAMAGE_WHOLE);
    g_assert_cmpuint(v->head[SGI_HEAD].width, >, 0);
    g_assert_cmpuint(v_px(v, &f, 5, 100), ==, 0);
    n = f.serial;
    v_release(v, &f);

    produced = v_stats(v).lines_produced;
    resolved = qom_u64(qts, "x-test-resolved-lines");
    set_test_pixel(qts, 5, 100, 0x11223300);
    g_assert_true(fresh(v, SGI_HEAD, n, &g));
    /* the VPro resolved its whole screen for the one pixel... */
    g_assert_cmpuint(qom_u64(qts, "x-test-resolved-lines") - resolved, >=,
                     v->head[SGI_HEAD].height);
    /* ...and the producer was handed the one line that changed */
    g_assert_cmpuint(v_stats(v).lines_produced - produced, >=, 1);
    g_assert_cmpuint(g.serial, >, n);
    g_assert_cmphex(v_px(v, &g, 5, 100), ==, 0x112233);
    g_assert_cmpuint(g.damage_kind, ==, DSHM_DAMAGE_RECTS);
    g_assert_cmpuint(g.damage_count, ==, 1);
    g_assert_cmpuint(le32(g.damage + 4), ==, 100);
    g_assert_cmpuint(le32(g.damage + 12), ==, 1);
    n = g.serial;
    v_release(v, &g);

    /* the same pixel again re-resolves every line and changes none */
    set_test_pixel(qts, 5, 100, 0x11223300);
    g_usleep(100000);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, n, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_false(v_frame(v, &g, V_QUIET_MS));

    set_test_pixel(qts, 5, 100, 0x44556600);
    g_assert_true(fresh(v, SGI_HEAD, n, &g));
    dump_take(qts, &d);
    check_against_dump(v, &g, &d);
    g_assert_cmphex(v_px(v, &g, 5, 100), !=, 0x112233);
    g_free(d.rgb);
    v_close(v);
}

/*
 * One RGB QUADS fill of [x0, x1) x [y0, y1) into the 1280 by 1024 screen of
 * 16-byte pixels at base 0x2000, pushed on the command FIFO: the destination
 * select, then the primitive.
 */
static void vpro_fill(QTestState *qts, uint32_t rgb, unsigned x0, unsigned y0,
                      unsigned x1, unsigned y1)
{
    const unsigned xs[] = { x0, x1, x1, x0 }, ys[] = { y0, y0, y1, y1 };
    const uint32_t words[] = {
        0x00011017, 0x2000, 80, 0x00406d50, 0,
        0x00014400, 0x7, 0xc580cc08, rgb >> 16, (rgb >> 8) & 0xff, rgb & 0xff,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(words); i++) {
        qtest_writel(qts, VPRO_SHORT + VPRO_CMD_FIFO, words[i]);
    }
    for (unsigned i = 0; i < 4; i++) {
        qtest_writel(qts, VPRO_SHORT + VPRO_CMD_FIFO, 0x8080c800);
        qtest_writel(qts, VPRO_SHORT + VPRO_CMD_FIFO, xs[i]);
        qtest_writel(qts, VPRO_SHORT + VPRO_CMD_FIFO, ys[i]);
    }
    qtest_writel(qts, VPRO_SHORT + VPRO_CMD_FIFO, 0x00014001);
}

/* A draw marks the lines it stored, and the frame is a whole compose's. */
static void test_sgi_vpro_draw_marks_its_rows(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    VFrame f, g;
    Dump d;
    uint64_t n, produced;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    n = f.serial;
    v_release(v, &f);

    produced = v_stats(v).lines_produced;
    vpro_fill(qts, 0x4080c0, 300, 500, 310, 510);
    g_assert_true(fresh(v, SGI_HEAD, n, &g));
    produced = v_stats(v).lines_produced - produced;
    g_assert_cmphex(v_px(v, &g, 305, 505), ==, 0x4080c0);
    g_assert_cmphex(v_px(v, &g, 305, 400), ==, 0);
    /* The rows it reached, one or two 16-line bands, not 1,024 lines. */
    g_assert_cmpuint(produced, >, 0);
    g_assert_cmpuint(produced, <=, 32);

    /* A whole compose of the same board draws the same picture. */
    g_free(qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': {'path': %s, "
                     "'property': 'x-test-display-pixel'}}", VPRO_PATH));
    dump_take(qts, &d);
    check_against_dump(v, &g, &d);
    g_free(d.rgb);
    v_release(v, &g);
    v_close(v);
}

/* The VPro reports its glyph's top-left; steering reads it from the block. */
static void test_sgi_cursor_block(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    const uint8_t *blk = v->state + v->steer_block_off + 32 * SGI_HEAD;

    g_assert_cmpuint(le32(blk + 4), ==, 0);
    /* A position with the cursor off reports nothing. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_POSITION, 1));
    backend_push(qts, 380u << 16 | 372);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* Enabling the cursor reports it where it was put. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_CONTROL, 1));
    backend_push(qts, 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 380);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 372);

    /* Each coordinate is a signed 16-bit value. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_POSITION, 1));
    backend_push(qts, ((uint32_t)(uint16_t)-5) << 16 | 1023);
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, -5);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 1023);

    /* Hiding the cursor tells the viewer there is none. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_CONTROL, 1));
    backend_push(qts, 0);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    v_close(v);
}

/* An identical report while the cursor is shown does not reach the viewer. */
static void test_sgi_cursor_repeat(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    const uint8_t *blk = v->state + v->steer_block_off + 32 * SGI_HEAD;
    uint32_t seq;

    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_POSITION, 1));
    backend_push(qts, 380u << 16 | 372);
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_CONTROL, 1));
    backend_push(qts, 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    seq = le32(blk);

    /* The same position again is not a second report. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_POSITION, 1));
    backend_push(qts, 380u << 16 | 372);
    v_stats(v);
    g_assert_cmpuint(le32(blk), ==, seq);
    v_close(v);
}

static const uint8_t *steer_block(Viewer *v, unsigned head)
{
    return v->state + v->steer_block_off + 32 * head;
}

/* The guest's cursor position as the steering block holds it. */
static void assert_cursor_reported(Viewer *v, unsigned head, int x, int y)
{
    const uint8_t *blk = steer_block(v, head);

    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, x);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, y);
}

static QTestState *shared_impact(uint32_t delay_ms, bool mark_after_wait)
{
    if (shared_kind != SHARED_IMPACT) {
        shared_finish();
        shared_qts = qtest_initf(
            "-M octane -m 128M -cpu R10000 -bios %s -S "
            "-display none -serial none -monitor none "
            "-device sgi-mgras,slot=widget-11,product=si "
            "-device display-shm,path=%s,x-test=on",
            prom_path, sock_path);
        shared_kind = SHARED_IMPACT;
    } else {
        qtest_qmp_assert_success(shared_qts, "{'execute': 'stop'}");
        qtest_system_reset(shared_qts);
    }
    qom_set_path_u32(shared_qts, VPRO_PATH, "x-test-compose-delay-ms",
                     delay_ms);
    qom_set_bool(shared_qts, VPRO_PATH, "x-test-mark-after-wait",
                 mark_after_wait);
    return shared_qts;
}

/*
 * The IMPACT's VC3 registers 2 and 3 are the glyph's top-left pixel plus
 * 31. They are separate writes, so the position is reported at the next
 * retrace, once, not as an x with the old y.
 */
static void test_sgi_impact_cursor_position(void)
{
    QTestState *qts = shared_impact(0, false);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, SGI_HEAD);

    g_assert_true(v->head[SGI_HEAD].present);
    /* The retrace timer is on the virtual clock, which only runs when going. */
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* The cursor shows when control bits 0 and 1 are set. */
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(0x1d, 3));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA,
                 MGRAS_VC3_WORD(2, 380 + MGRAS_CURSOR_ORIGIN));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA,
                 MGRAS_VC3_WORD(3, 372 + MGRAS_CURSOR_ORIGIN));
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, SGI_HEAD, 380, 372);

    /* Near the top left the glyph's corner is off the screen. */
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(2, 10));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(3, 0));
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, SGI_HEAD, 10 - MGRAS_CURSOR_ORIGIN,
                           -MGRAS_CURSOR_ORIGIN);

    /* Hiding the cursor tells the viewer there is none. */
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(0x1d, 0));
    qtest_clock_step(qts, 100 * 1000 * 1000);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* A reset tells the viewer at once, and the same report goes out again. */
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(0x1d, 3));
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, SGI_HEAD, 10 - MGRAS_CURSOR_ORIGIN,
                           -MGRAS_CURSOR_ORIGIN);
    qtest_system_reset(qts);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(0x1d, 3));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(2, 10));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(3, 0));
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, SGI_HEAD, 10 - MGRAS_CURSOR_ORIGIN,
                           -MGRAS_CURSOR_ORIGIN);
    v_close(v);
}

/*
 * The IMPACT's compose, made slow, runs off the main loop: a qtest round
 * trip returns while the sample is out, and the frame then shows the
 * colour map entry the pixels are drawn through.
 */
static void test_sgi_impact_sample_leaves_main_loop(void)
{
    QTestState *qts = shared_impact(2000, false);
    Viewer *v = open_sgi();
    VFrame f;
    int64_t t0;

    g_assert_true(v->head[SGI_HEAD].present);
    qtest_writew(qts, MGRAS_DCB + MGRAS_CMAP_ADDRESS, 0);
    qtest_writel(qts, MGRAS_DCB + MGRAS_CMAP_DATA, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    t0 = g_get_monotonic_time();
    qtest_readl(qts, MGRAS_DCB);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 1000000);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    v_close(v);
}

static void impact_colour(QTestState *qts, uint32_t rgb00)
{
    qtest_writew(qts, MGRAS_DCB + MGRAS_CMAP_ADDRESS, 0);
    qtest_writel(qts, MGRAS_DCB + MGRAS_CMAP_DATA, rgb00);
}

static uint64_t impact_composed_rows(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'x-test-composed-rows'}}",
                           VPRO_PATH);
    uint64_t n = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return n;
}

/* A sample shows the display bus as of its start, however late it reads. */
static void test_sgi_impact_sample_bus_at_start(void)
{
    QTestState *qts = shared_impact(800, false);
    Viewer *v = open_sgi();
    VFrame f;
    uint64_t seen;

    g_assert_true(v->head[SGI_HEAD].present);
    impact_colour(qts, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(200000);
    impact_colour(qts, 0x44556600);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    seen = f.serial;
    v_release(v, &f);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x445566);
    v_close(v);
}

/*
 * A screendump takes the compose a sample waits on and shows the same
 * picture. Rows a processor marks before the sample's completion, which
 * the dump's update did not see, are composed then, not resolved stale.
 */
static void test_sgi_impact_waiter_takes_compose(void)
{
    QTestState *qts = shared_impact(800, true);
    uint64_t rows0 = impact_composed_rows(qts);
    Viewer *v = open_sgi();
    VFrame f;
    Dump d;

    g_assert_true(v->head[SGI_HEAD].present);
    impact_colour(qts, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(200000);
    dump_take(qts, &d);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    check_against_dump(v, &f, &d);
    g_free(d.rgb);
    /* The pool compose, the dump's own, and the ten rows marked after. */
    g_assert_cmpuint(impact_composed_rows(qts) - rows0, ==, 1024 + 1024 + 10);
    v_close(v);
}

/* A mode change while a compose is out: the next frame is the new size. */
static void test_sgi_impact_resize_with_compose_out(void)
{
    QTestState *qts = shared_impact(800, false);
    Viewer *v = open_sgi();
    VFrame f;
    uint64_t seen = 0;

    g_assert_true(v->head[SGI_HEAD].present);
    impact_colour(qts, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(200000);
    /* 480 lines of window-ID table: 640x480. */
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(7, 0x1000));
    for (int i = 0; i < 480; i++) {
        qtest_writew(qts, MGRAS_VC3_RAM, 0);
    }
    qtest_writew(qts, MGRAS_VC3_RAM, 0xffff);
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(4, 0x1000));
    /* The first frame of the new mode may be all there is to see. */
    for (int i = 0; i < 10; i++) {
        g_assert_true(v_frame(v, &f, V_WAIT_MS));
        seen = f.serial;
        if (v->head[SGI_HEAD].width == 640 && v_px(v, &f, 5, 100) == 0x112233) {
            break;
        }
        v_release(v, &f);
        v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen, 0, DSHM_REQ_SAMPLE_NOW);
    }
    g_assert_cmpuint(v->head[SGI_HEAD].width, ==, 640);
    g_assert_cmpuint(v->head[SGI_HEAD].height, ==, 480);
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    v_close(v);
}

/* A reset, and then the machine's end, with a compose out. */
static void test_sgi_impact_reset_with_compose_out(void)
{
    QTestState *qts = shared_impact(800, false);
    Viewer *v = open_sgi();
    VFrame f;

    g_assert_true(v->head[SGI_HEAD].present);
    impact_colour(qts, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(200000);
    qtest_system_reset(qts);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    v_release(v, &f);
    impact_colour(qts, 0x44556600);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, f.serial, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(200000);
    v_close(v);
    shared_finish();
}

/*
 * The O2's GBE places CRS_0's position by the timing registers: less the
 * 54-dot lead taken from VT_18, plus VT_18's signed Y start.
 */
static void test_sgi_gbe_cursor_position(void)
{
    QTestState *qts;

    shared_finish();
    qts = qtest_initf(
        "-M o2,register-test-profile=on,bank-profile=8x128m-synthetic,"
        "crime-profile=1.5,reset-low-ram-approx=on,"
        "functional-memory-transfer=on,prom-private-window=on,"
        "prom-sb64-reset=on,gbe11-registers=on,prom-id-word=on,"
        "password-clear-input=0,rom-image=%s,rom-size=524288,"
        "rom-offset=0,rom-pad-byte=238 -cpu R10000 -m 1G -display none "
        "-serial none -monitor none -S "
        "-device display-shm,path=%s,x-test=on", prom_path, sock_path);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, SGI_HEAD);

    g_assert_true(v->head[SGI_HEAD].present);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* No line period yet: nothing to place the cursor in. */
    qtest_writel(qts, GBE_CRS_0, 7u << 16 | 9);
    qtest_writel(qts, GBE_CRS_CTL, 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* 1344 dots by 806 lines, the cursor lead 54 dots before the start. */
    qtest_writel(qts, GBE_VT(1), 806u << 12 | 1344);
    qtest_writel(qts, GBE_VT(18), (1344 - 54));
    qtest_writel(qts, GBE_CRS_CTL, 0);
    qtest_writel(qts, GBE_CRS_0, 100u << 16 | 200);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    qtest_writel(qts, GBE_CRS_CTL, 1);
    assert_cursor_reported(v, SGI_HEAD, 200, 100);

    /* A negative position is signed, and VT_18's Y start moves it. */
    qtest_writel(qts, GBE_VT(18), 3u << 12 | (1344 - 54));
    qtest_writel(qts, GBE_CRS_0, ((uint32_t)(uint16_t)-4) << 16 |
                                 (uint16_t)-31);
    assert_cursor_reported(v, SGI_HEAD, -31, -1);

    /* IRIX packs x and y less the hot spot as 12-bit fields: x 0 and hot 5. */
    qtest_writel(qts, GBE_VT(18), (1344 - 54));
    qtest_writel(qts, GBE_CRS_0, 0xffbu << 16 | 0xffb);
    assert_cursor_reported(v, SGI_HEAD, -5, -5);

    /* IRIX moves the cursor with CRS_CTL clear; the viewer never sees none. */
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_writel(qts, GBE_CRS_CTL, 0);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    qtest_writel(qts, GBE_CRS_0, 100u << 16 | 200);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    qtest_writel(qts, GBE_CRS_CTL, 1);
    assert_cursor_reported(v, SGI_HEAD, 200, 100);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, SGI_HEAD, 200, 100);

    /* Left clear across a frame, the cursor is gone and the viewer is told. */
    qtest_writel(qts, GBE_CRS_CTL, 0);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* A reset clears the registers, and the viewer is told at once. */
    qtest_writel(qts, GBE_CRS_CTL, 1);
    assert_cursor_reported(v, SGI_HEAD, 200, 100);
    qtest_system_reset(qts);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    v_close(v);
    qtest_quit(qts);
}

/*
 * A cursor left disabled is reported gone after one frame and not before, and
 * re-enabling it inside the frame cancels that.
 */
static void test_sgi_gbe_cursor_hide_waits_a_frame(void)
{
    QTestState *qts;

    shared_finish();
    qts = qtest_initf(
        "-M o2,register-test-profile=on,bank-profile=8x128m-synthetic,"
        "crime-profile=1.5,reset-low-ram-approx=on,"
        "functional-memory-transfer=on,prom-private-window=on,"
        "prom-sb64-reset=on,gbe11-registers=on,prom-id-word=on,"
        "password-clear-input=0,rom-image=%s,rom-size=524288,"
        "rom-offset=0,rom-pad-byte=238 -cpu R10000 -m 1G -display none "
        "-serial none -monitor none -S "
        "-device display-shm,path=%s,x-test=on", prom_path, sock_path);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, SGI_HEAD);

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_writel(qts, GBE_VT(1), 806u << 12 | 1344);
    qtest_writel(qts, GBE_VT(18), (1344 - 54));
    qtest_writel(qts, GBE_CRS_0, 100u << 16 | 200);
    qtest_writel(qts, GBE_CRS_CTL, 1);
    assert_cursor_reported(v, SGI_HEAD, 200, 100);

    /* Disabled, enabled and disabled again inside the frame: still shown. */
    qtest_writel(qts, GBE_CRS_CTL, 0);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    qtest_writel(qts, GBE_CRS_CTL, 1);
    qtest_writel(qts, GBE_CRS_CTL, 0);
    qtest_clock_step(qts, 10 * 1000 * 1000);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);

    /* Without a dot clock the frame is 1/60 s, 16666666 ns, from the disable. */
    qtest_writel(qts, GBE_CRS_CTL, 1);
    qtest_writel(qts, GBE_CRS_CTL, 0);
    qtest_clock_step(qts, 16666666 - 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    qtest_clock_step(qts, 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* 20 MHz times 4 over 8 is a 10 MHz dot clock: 1344 by 806 dots. */
    qtest_writel(qts, GBE_CRS_CTL, 1);
    assert_cursor_reported(v, SGI_HEAD, 200, 100);
    qtest_writel(qts, GBE_CTRLSTAT, 3u << 28);
    qtest_writel(qts, GBE_DOTCLOCK, 3 | 3u << 14 | 1u << 20);
    qtest_writel(qts, GBE_CRS_CTL, 0);
    qtest_clock_step(qts, 1344ull * 806 * 100 - 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    qtest_clock_step(qts, 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    v_close(v);
    qtest_quit(qts);
}

/*
 * On a running machine a sample waits for the head's next retrace; when the
 * machine stops it runs at once.
 */
static void test_sgi_retrace_pacing(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    VFrame f, g;
    uint64_t n;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    n = f.serial;
    v_release(v, &f);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* the retrace timer runs on guest time, which only the test advances */
    qtest_clock_step(qts, 100000000);

    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, n, 0, 0);
    set_test_pixel(qts, 5, 100, 0x11223300);
    g_assert_false(v_frame(v, &g, V_QUIET_MS));
    qtest_clock_step(qts, 20000000);
    g_assert_true(v_frame(v, &g, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &g, 5, 100), ==, 0x112233);
    n = g.serial;
    v_release(v, &g);

    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, n, 0, 0);
    set_test_pixel(qts, 6, 101, 0x44556600);
    g_assert_false(v_frame(v, &g, V_QUIET_MS));
    qtest_qmp_assert_success(qts, "{'execute': 'stop'}");
    g_assert_true(v_frame(v, &g, V_WAIT_MS));
    g_assert_cmpuint(g.serial, >, n);
    v_close(v);
}

static uint64_t cpu_frames(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'x-test-cpu-frames'}}",
                           VPRO_PATH);
    uint64_t n = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return n;
}

/*
 * The scan-out's retrace follows the mode the guest loads: a blank and a
 * picture line type of 200 clocks and 1045 lines a frame, at the engine's
 * default pixel clock, is a 1.936 ms frame, 51 retraces in 100 ms where the
 * fixed 60 Hz it replaced gives 6.
 */
static void test_sgi_retrace_follows_the_loaded_mode(void)
{
    QTestState *qts = shared_sgi_vsync();
    unsigned base_vsyncs = qtest_get_irq_raise_count(qts, 0);

    display_identity(qts);
    backend_push(qts, ODSY_BACKEND_HDR(0x2003, 2));
    backend_push(qts, 0x3c086488);
    backend_push(qts, 0xa88845cf);
    backend_push(qts, ODSY_BACKEND_HDR(0x2006, 2));
    backend_push(qts, 0x3c4864c8);
    backend_push(qts, 0xa8c845cf);
    backend_push(qts, ODSY_BACKEND_HDR(0x2400, 3));
    backend_push(qts, 20u << 16 | 3);
    backend_push(qts, 1000u << 16 | 6);
    backend_push(qts, 25u << 16 | 3);
    backend_push(qts, ODSY_BACKEND_HDR(0x2481, 1));
    backend_push(qts, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* The pump that carries the mode to the scan-out runs in the first step. */
    qtest_clock_step(qts, 1000);
    qtest_clock_step(qts, 100000000 - 1000);
    g_assert_cmpuint(qtest_get_irq_raise_count(qts, 0) - base_vsyncs, ==, 51);
}

/* A swap latching at a retrace with the engine idle is sampled for a viewer. */
static void test_sgi_swap_on_idle_engine(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    VFrame f;
    uint64_t composed;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    v_release(v, &f);
    qtest_writel(qts, VPRO_SHORT + ODSY_SWAP_ARM, ODSY_SWAP_ARM_BIT);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, f.serial, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));
    composed = cpu_frames(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* the swap latches at one retrace and the sample follows at the next */
    for (unsigned i = 0; i < 10 && cpu_frames(qts) == composed; i++) {
        qtest_clock_step(qts, 20000000);
    }
    /* The compose runs on a pool thread. */
    for (unsigned i = 0; i < 500 && cpu_frames(qts) == composed; i++) {
        g_usleep(10000);
    }
    g_assert_cmpuint(cpu_frames(qts), >, composed);
    v_close(v);
}

static uint64_t qom_u64(QTestState *qts, const char *prop)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': %s}}", VPRO_PATH, prop);
    uint64_t n = qdict_get_uint(rsp, "return");

    qobject_unref(rsp);
    return n;
}

/* FNV-1a 64 over a frame's 0x00RRGGBB words: the tap's hash. */
static uint64_t frame_hash(Viewer *v, const VFrame *f)
{
    uint64_t h = 0xcbf29ce484222325ull;

    for (unsigned y = 0; y < v->head[SGI_HEAD].height; y++) {
        for (unsigned x = 0; x < v->head[SGI_HEAD].width; x++) {
            h = (h ^ v_px(v, f, x, y)) * 0x100000001b3ull;
        }
    }
    return h;
}

static void tap_on(QTestState *qts)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-tap', 'value': true}}", VPRO_PATH);
}

/*
 * Seven retraces of the VPro's 16.67 ms frame fall inside 120 ms. With
 * nothing attached they pulse sgi-vsync and resolve no picture. With a tap
 * each hands one over, composed once for the board's drawing and not again
 * while it idles.
 */
static void test_sgi_tap_without_viewer(void)
{
    g_autofree char *dir = g_dir_make_tmp("display-shm-tap-XXXXXX", NULL);
    g_autofree char *log = g_build_filename(dir, "trace", NULL);
    g_autofree char *text = NULL;
    QTestState *qts;
    uint64_t composed, hash, wide, retraces = 0;

    shared_finish();
    qts = qtest_initf("-M octane2 -m 256M -cpu %s -bios %s -S "
                      "-display none -serial none -monitor none "
                      "-trace enable=sgi_scanout_retrace -D %s",
                      OCTANE2_CPU, prom_path, log);

    qtest_irq_intercept_out_named(qts, VPRO_PATH, "sgi-vsync");
    display_identity(qts);
    set_test_pixel(qts, 5, 100, 0x11223300);
    composed = cpu_frames(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_clock_step(qts, 120000000);
    g_assert_cmpuint(cpu_frames(qts), ==, composed);
    g_assert_cmpuint(qtest_get_irq_raise_count(qts, 0), ==, 7);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames"), ==, 0);

    tap_on(qts);
    qtest_clock_step(qts, 120000000);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames"), ==, 7);
    g_assert_cmpuint(cpu_frames(qts), >, composed);
    hash = qom_u64(qts, "x-test-tap-hash");
    g_assert_cmpuint(hash, !=, 0);
    /* The engine's 10-bit scan-out reaches the tap: eight bits, widened. */
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-hash10"), !=, 0);
    /* The wide frame is composed for the board's drawing, not again idle. */
    wide = qom_u64(qts, "x-test-wide-frames");
    g_assert_cmpuint(wide, >=, 1);
    composed = cpu_frames(qts);
    qtest_clock_step(qts, 120000000);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames"), ==, 14);
    g_assert_cmpuint(cpu_frames(qts), ==, composed);
    g_assert_cmpuint(qom_u64(qts, "x-test-wide-frames"), ==, wide);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-hash"), ==, hash);
    qtest_quit(qts);

    /* The retrace ran throughout: 360 ms of 16.67 ms frames. */
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    for (char *p = text; (p = strstr(p, "sgi_scanout_retrace ")); p++) {
        retraces++;
    }
    g_assert_cmpuint(retraces, ==, 21);
    g_assert_cmpint(g_unlink(log), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void set_board_pixel(QTestState *qts, uint32_t x, uint32_t y,
                            uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel-x', 'value': %u}}", VPRO_PATH, x);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-pixel-y', 'value': %u}}", VPRO_PATH, y);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-board-pixel', 'value': %u}}", VPRO_PATH, value);
}

static void hold_slice(QTestState *qts, uint32_t ms)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-hold-slice-ms', 'value': %u}}", VPRO_PATH, ms);
}

/* What the viewer last saw: its serial, the pixel at (5, 100), lit pixels. */
typedef struct Seen {
    uint64_t serial;
    uint32_t px;
    uint32_t lit;
} Seen;

/*
 * One retrace per step with a request standing; true if a frame came. The
 * machine runs, so the retrace and the busy timer follow the clock stepped.
 */
static bool retrace_frames(QTestState *qts, Viewer *v, Seen *seen, unsigned n)
{
    bool got = false;

    for (unsigned i = 0; i < n; i++) {
        VFrame f;

        v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen->serial, 0, 0);
        qtest_clock_step(qts, 17000000);
        if (v_frame(v, &f, 20)) {
            seen->serial = f.serial;
            seen->px = v_px(v, &f, 5, 100);
            seen->lit = 0;
            for (unsigned y = 0; y < v->head[SGI_HEAD].height; y++) {
                for (unsigned x = 0; x < v->head[SGI_HEAD].width; x++) {
                    seen->lit += v_px(v, &f, x, y) != 0;
                }
            }
            v_release(v, &f);
            got = true;
        }
    }
    return got;
}

/* A running board with a viewer, its first frame taken, and a slice held. */
static Viewer *start_busy(QTestState *qts, Seen *seen)
{
    Viewer *v = open_sgi();
    VFrame f;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    seen->serial = f.serial;
    v_release(v, &f);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    hold_slice(qts, 600000);
    qtest_writel(qts, VPRO_SHORT + ODSY_FIFO, 0);
    g_usleep(300000);
    return v;
}

/* A viewer waiting on every retrace of an untouched board makes no frame. */
static void test_sgi_vpro_idle_composes_nothing(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    Seen seen = { 0 };
    VFrame f;
    uint64_t composed;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    seen.serial = f.serial;
    v_release(v, &f);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* The setup's last stores mark the picture once more: let that settle. */
    retrace_frames(qts, v, &seen, 10);
    composed = cpu_frames(qts);
    g_assert_false(retrace_frames(qts, v, &seen, 30));
    g_assert_cmpuint(cpu_frames(qts), ==, composed);
    v_close(v);
}

/* A board kept busy that draws nothing is composed once, not per retrace. */
static void test_sgi_vpro_busy_board_composes_once(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_busy(qts, &seen);
    uint64_t composed;

    set_test_pixel(qts, 5, 100, 0x11223300);
    retrace_frames(qts, v, &seen, 5);
    composed = cpu_frames(qts);
    g_assert_false(retrace_frames(qts, v, &seen, 30));
    g_assert_cmpuint(cpu_frames(qts), ==, composed);

    /* The slice ends: the finished picture is composed once more. */
    hold_slice(qts, 0);
    for (unsigned i = 0; i < 100 && cpu_frames(qts) == composed; i++) {
        g_usleep(10000);
        retrace_frames(qts, v, &seen, 1);
    }
    g_assert_cmpuint(cpu_frames(qts), >, composed);
    v_close(v);
}

/* The board writes its memory with no store: the busy picture follows it. */
static void test_sgi_vpro_busy_board_progress_is_shown(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_busy(qts, &seen);

    retrace_frames(qts, v, &seen, 5);
    set_board_pixel(qts, 5, 100, 0x11223300);
    for (unsigned i = 0; i < 20 && seen.px != 0x112233; i++) {
        retrace_frames(qts, v, &seen, 1);
    }
    /* The slice is still held: the write was shown, not the end of the work. */
    g_assert_cmphex(seen.px, ==, 0x112233);
    hold_slice(qts, 0);
    v_close(v);
}

/* A compose that finds the board idle ends the busy timer's polling. */
static void test_sgi_vpro_busy_timer_stops(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_busy(qts, &seen);
    uint64_t composed, polls;
    VFrame f;

    retrace_frames(qts, v, &seen, 5);
    composed = cpu_frames(qts);
    /* The slice ends with the clock still, so the timer is yet to fire. */
    hold_slice(qts, 0);
    g_usleep(200000);
    set_test_pixel(qts, 5, 100, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    v_release(v, &f);
    g_assert_cmpuint(cpu_frames(qts), >, composed);
    polls = qom_u64(qts, "x-test-busy-polls");
    seen.serial = f.serial;
    retrace_frames(qts, v, &seen, 30);
    g_assert_cmpuint(qom_u64(qts, "x-test-busy-polls"), ==, polls);
    v_close(v);
}

static void qom_set_u32(QTestState *qts, const char *prop, uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': %s, 'value': %u}}", VPRO_PATH, prop, value);
}

static bool qom_bool(QTestState *qts, const char *prop)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': %s}}", VPRO_PATH, prop);
    bool value = qdict_get_bool(rsp, "return");

    qobject_unref(rsp);
    return value;
}

/* A running board with a viewer that has its first frame, nothing held. */
static Viewer *start_running(QTestState *qts, Seen *seen)
{
    Viewer *v = open_sgi();
    VFrame f;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    seen->serial = f.serial;
    v_release(v, &f);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return v;
}

/* A slow compose runs off the main loop: a read answers while it is out. */
static void test_sgi_vpro_sample_leaves_main_loop(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    VFrame f;
    int64_t t0;

    set_test_pixel(qts, 5, 100, 0x11223300);
    qom_set_u32(qts, "x-test-compose-delay-ms", 2000);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    t0 = g_get_monotonic_time();
    qtest_readl(qts, VPRO_SHORT + 0x1064);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 1000000);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    v_release(v, &f);
    v_close(v);
}

/*
 * A store during a compose marks the picture, and the compose's own resolve
 * clears the marks: the picture must not be left stale with nothing to wake it.
 */
static void test_sgi_vpro_store_during_compose_wakes(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    VFrame f;
    uint64_t composed;

    set_test_pixel(qts, 5, 100, 0x11223300);
    composed = cpu_frames(qts);
    qom_set_u32(qts, "x-test-mark-in-compose", 1);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    seen.serial = f.serial;
    v_release(v, &f);
    g_assert_false(qom_bool(qts, "x-test-lost-wake"));
    /* And the store's picture is composed too. */
    for (unsigned i = 0; i < 20 && cpu_frames(qts) < composed + 2; i++) {
        retrace_frames(qts, v, &seen, 1);
    }
    g_assert_cmpuint(cpu_frames(qts), >=, composed + 2);
    v_close(v);
}

/* A board busy as the compose began and idle by its end is still watched. */
static void test_sgi_vpro_idle_during_compose_is_watched(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    uint64_t composed, polls0;

    polls0 = qom_u64(qts, "x-test-busy-polls");
    hold_slice(qts, 500);
    qtest_writel(qts, VPRO_SHORT + ODSY_FIFO, 0);
    g_usleep(100000);
    qom_set_u32(qts, "x-test-compose-delay-ms", 1500);
    composed = cpu_frames(qts);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    /* The compose ends with the board idle; the store drew nothing to show. */
    for (unsigned i = 0; i < 500 && cpu_frames(qts) == composed; i++) {
        g_usleep(10000);
    }
    g_assert_cmpuint(cpu_frames(qts), >, composed);
    qom_set_u32(qts, "x-test-compose-delay-ms", 0);
    qtest_clock_step(qts, 20000000);
    qtest_clock_step(qts, 20000000);
    g_assert_cmpuint(qom_u64(qts, "x-test-busy-polls"), >, polls0);
    v_close(v);
}

/* A tap's update takes the compose in flight: done when the step returns. */
static void test_sgi_vpro_tap_takes_compose(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    uint64_t composed, tap0;
    VFrame f;

    tap0 = qom_u64(qts, "x-test-tap-frames");
    /* The delay first: the mark of the pixel may start the compose itself. */
    qom_set_u32(qts, "x-test-compose-delay-ms", 800);
    set_test_pixel(qts, 5, 100, 0x11223300);
    tap_on(qts);
    composed = cpu_frames(qts);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_usleep(200000);
    g_assert_cmpuint(cpu_frames(qts), ==, composed);
    qtest_clock_step(qts, 20000000);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames"), >=, tap0 + 1);
    g_assert_cmpuint(cpu_frames(qts), >, composed);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    v_release(v, &f);
    v_close(v);
}

/* The display pixel getter waits for the compose it asks for. */
static void test_sgi_vpro_display_pixel(void)
{
    QTestState *qts = shared_sgi();
    QDict *rsp;

    display_identity(qts);
    set_test_pixel(qts, 5, 100, 0x11223300);
    rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                    "{'path': %s, 'property': 'x-test-display-pixel'}}",
                    VPRO_PATH);
    g_assert_cmphex(qdict_get_uint(rsp, "return"), ==, 0x112233);
    qobject_unref(rsp);
}

/* The destination 0x2000 is the screen display_identity() programs. */
static void dma_to_screen(QTestState *qts, uint32_t x, uint32_t y, bool irq)
{
    const uint64_t ram = 0x20000000, table = ram + 0xb80000;
    const uint64_t source = ram + 0xb84000;
    uint8_t pixels[32], tbl[0x20 + 8] = { 0 };

    memset(pixels, 0x5a, sizeof(pixels));
    stl_be_p(&tbl[0x00], 0x2000);
    stl_be_p(&tbl[0x04], y << 16 | x);
    stl_be_p(&tbl[0x08], 2);
    stl_be_p(&tbl[0x0c], 2u << 16 | 4);
    stl_be_p(&tbl[0x10], 0x8263305a);
    stl_be_p(&tbl[0x18], 16);
    stl_be_p(&tbl[0x1c], 0x32010000 | (irq ? 0x80000000u : 0));
    stq_be_p(&tbl[0x20], source << 16 | sizeof(pixels));
    qtest_memwrite(qts, table, tbl, sizeof(tbl));
    qtest_memwrite(qts, source, pixels, sizeof(pixels));
    /* Select the screen, then the descriptor with its table address packed. */
    for (unsigned i = 0; i < 5; i++) {
        static const uint32_t dest[] = {
            0x00011017, 0x2000, 80, 0x00406d50, 0,
        };

        qtest_writel(qts, VPRO_SHORT + 0x100000, dest[i]);
    }
    for (unsigned i = 0; i < 2; i++) {
        uint64_t half = i ? table & 0xffffff : table >> 24;
        uint32_t packed = (half & 0x1ffff) | (half >> 17) << 23;

        qtest_writeq(qts, VPRO_SHORT + ODSY_FIFO,
                     i ? (uint64_t)packed << 32 : 0x00000e01ull << 32 | packed);
    }
}

/* A DMA upload to a held board is reported as board writes, then shown. */
static void test_sgi_vpro_dma_upload_is_shown(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_busy(qts, &seen);
    uint64_t before;
    uint32_t base_lit;

    retrace_frames(qts, v, &seen, 5);
    base_lit = seen.lit;
    before = qom_u64(qts, "x-test-board-writes");
    dma_to_screen(qts, 5, 100, false);
    retrace_frames(qts, v, &seen, 5);
    hold_slice(qts, 0);
    for (unsigned i = 0; i < 100 && seen.lit <= base_lit; i++) {
        g_usleep(10000);
        retrace_frames(qts, v, &seen, 1);
    }
    g_assert_cmpuint(qom_u64(qts, "x-test-board-writes"), >, before);
    g_assert_cmpuint(seen.lit, >, base_lit);
    v_close(v);
}

/* A stop with a compose out waits for it and drains the board's writes. */
static void test_sgi_vpro_stop_takes_compose(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_busy(qts, &seen);
    uint64_t before, frames;

    /* The upload waits behind the held slice; the compose starts meanwhile. */
    dma_to_screen(qts, 5, 100, false);
    qom_set_u32(qts, "x-test-compose-delay-ms", 2000);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    /* The upload runs while the compose is out. */
    hold_slice(qts, 0);
    g_usleep(500000);
    before = qom_u64(qts, "x-test-board-writes");
    frames = cpu_frames(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'stop'}");
    g_assert_cmpuint(qom_u64(qts, "x-test-board-writes"), >, before);
    g_assert_cmpuint(cpu_frames(qts), >, frames);
    v_close(v);
}

/* Route the retrace and DMA-done sources to Heart's packet address. */
static void route_to_heart(QTestState *qts)
{
    qtest_writel(qts, VPRO_SHORT + ODSY_ROUTE_VECTORS,
                 VPRO_RETRACE_VECTOR << 16 | VPRO_DMA_VECTOR << 8);
    qtest_writel(qts, VPRO_SHORT + ODSY_ROUTE_DEST_LOWER, 0x80);
    qtest_writel(qts, VPRO_SHORT + ODSY_ROUTE_DEST_UPPER, 8u << 25);
}

static bool heart_pending(QTestState *qts, unsigned vector)
{
    return qtest_readq(qts, HEART_PENDING) & (1ULL << vector);
}

/* A running board with a slow compose out. */
static Viewer *start_compose_out(QTestState *qts, Seen *seen)
{
    Viewer *v = start_running(qts, seen);

    route_to_heart(qts);
    set_test_pixel(qts, 5, 100, 0x11223300);
    qom_set_u32(qts, "x-test-compose-delay-ms", 2000);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen->serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    return v;
}

static void finish_compose(Viewer *v)
{
    VFrame f;

    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    v_release(v, &f);
    v_close(v);
}

/* Each retrace raises its interrupt while a compose is out. */
static void test_sgi_vpro_retrace_during_compose(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_compose_out(qts, &seen);
    int64_t t0 = g_get_monotonic_time();

    for (unsigned i = 0; i < 4; i++) {
        qtest_writeq(qts, HEART_CLEAR, (1ULL << VPRO_RETRACE_VECTOR));
        qtest_clock_step(qts, 17000000);
        g_assert_true(heart_pending(qts, VPRO_RETRACE_VECTOR));
    }
    /* The main loop never waited for the compose. */
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 1000000);
    finish_compose(v);
}

/* A DMA's done interrupt arrives while a compose is out, with no retrace. */
static void test_sgi_vpro_dma_done_during_compose(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_compose_out(qts, &seen);
    int64_t t0;

    qtest_writeq(qts, HEART_CLEAR, (1ULL << VPRO_DMA_VECTOR));
    t0 = g_get_monotonic_time();
    dma_to_screen(qts, 5, 100, true);
    while (!heart_pending(qts, VPRO_DMA_VECTOR)) {
        g_usleep(1000);
    }
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 500000);
    finish_compose(v);
}

/*
 * A fill at (x, y), waited for until the command FIFO reads empty: the
 * engine runs behind the stores, so one status read can see words queued.
 */
static void vpro_fill_settled(QTestState *qts, uint32_t rgb, unsigned x,
                              unsigned y)
{
    int64_t end = g_get_monotonic_time() + V_WAIT_MS * 1000;

    vpro_fill(qts, rgb, x, y, x + 10, y + 10);
    while (!(qtest_readl(qts, VPRO_SHORT + 0x1064) & VPRO_FIFO_EMPTY)) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
}

/* A late engine does not make the settled fill miss its frame. */
static void test_sgi_vpro_fill_settles_after_draw(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    VFrame f;

    hold_slice(qts, 300);
    vpro_fill_settled(qts, 0x4080c0, 900, 100);
    g_assert_true(fresh(v, SGI_HEAD, seen.serial, &f));
    g_assert_cmphex(v_px(v, &f, 905, 105), ==, 0x4080c0);
    v_release(v, &f);
    hold_slice(qts, 0);
    v_close(v);
}

/* A compose of a draw's rows takes no lock the main loop's reads need. */
static void test_sgi_vpro_rows_compose_leaves_main_loop(void)
{
    QTestState *qts = shared_sgi();
    Viewer *v = open_sgi();
    VFrame f;
    uint64_t n, produced;
    int64_t t0;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    n = f.serial;
    v_release(v, &f);

    vpro_fill_settled(qts, 0x4080c0, 300, 500);
    qom_set_u32(qts, "x-test-compose-delay-ms", 2000);
    produced = v_stats(v).lines_produced;
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, n, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    t0 = g_get_monotonic_time();
    qtest_readl(qts, VPRO_SHORT + 0x1064);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 1000000);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 305, 505), ==, 0x4080c0);
    g_assert_cmpuint(v_stats(v).lines_produced - produced, <=, 32);
    v_release(v, &f);
    v_close(v);
}

/* A size change after the rows were taken composes the new picture whole. */
static void test_sgi_vpro_resize_after_rows_taken(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    VFrame f;

    vpro_fill_settled(qts, 0x4080c0, 900, 100);
    g_assert_true(fresh(v, SGI_HEAD, seen.serial, &f));
    seen.serial = f.serial;
    v_release(v, &f);
    vpro_fill_settled(qts, 0x112233, 900, 500);
    qom_set_u32(qts, "x-test-compose-delay-ms", 1500);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    /* The width narrows while the job holds the rows it was handed. */
    backend_push(qts, ODSY_BACKEND_HDR(0x2802, 1));
    backend_push(qts, 1024);
    g_assert_true(frame_stepping(qts, v, &f));
    g_assert_cmpuint(v->head[SGI_HEAD].width, ==, 1024);
    g_assert_cmphex(v_px(v, &f, 905, 105), ==, 0x4080c0);
    g_assert_cmphex(v_px(v, &f, 905, 505), ==, 0x112233);
    v_release(v, &f);
    v_close(v);
}

/* A busy board's memory moved with no store to place: the whole picture. */
static void test_sgi_vpro_unplaced_change_composes_whole(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_busy(qts, &seen);
    VFrame f;

    retrace_frames(qts, v, &seen, 5);
    set_board_pixel(qts, 5, 100, 0x11223300);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    g_assert_true(frame_stepping(qts, v, &f));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    v_release(v, &f);
    hold_slice(qts, 0);
    v_close(v);
}

/*
 * A draw the engine finishes after the store's bottom half ran reaches the
 * viewer at a retrace, with no sample asked for.
 */
static void test_sgi_vpro_late_draw_reaches_the_viewer(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    uint32_t px = 0;

    /* The setup's last stores mark the picture once more: let that settle. */
    retrace_frames(qts, v, &seen, 10);
    hold_slice(qts, 400);
    qtest_writel(qts, VPRO_SHORT + ODSY_FIFO, 0);
    vpro_fill(qts, 0x4080c0, 300, 500, 310, 510);
    /* No sample while the board is held, so nothing watches it as busy. */
    g_usleep(900000);
    for (unsigned i = 0; i < 20 && px != 0x4080c0; i++) {
        VFrame f;

        v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0, 0);
        qtest_clock_step(qts, 17000000);
        if (v_frame(v, &f, 20)) {
            seen.serial = f.serial;
            px = v_px(v, &f, 305, 505);
            v_release(v, &f);
        }
    }
    g_assert_cmphex(px, ==, 0x4080c0);
    v_close(v);
}

/* A compose that finds the engine gone stops the machine. */
static void test_sgi_vpro_compose_fault_stops_the_machine(void)
{
    QTestState *qts = shared_sgi();
    Seen seen = { 0 };
    Viewer *v = start_running(qts, &seen);
    QDict *rsp;
    const char *status = "running";

    set_test_pixel(qts, 5, 100, 0x11223300);
    qom_set_u32(qts, "x-test-compose-fault", 1);
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen.serial, 0,
              DSHM_REQ_SAMPLE_NOW);
    for (unsigned i = 0; i < 500; i++) {
        rsp = qtest_qmp(qts, "{'execute': 'query-status'}");
        status = g_intern_string(qdict_get_str(qdict_get_qdict(rsp, "return"),
                                               "status"));
        qobject_unref(rsp);
        if (strcmp(status, "running")) {
            break;
        }
        g_usleep(10000);
    }
    g_assert_cmpstr(status, ==, "internal-error");
    v_close(v);
    shared_finish();
}

/* A line type of CLOCKS pixel clocks, in 127-clock runs, at line word AT. */
static void push_line_type(QTestState *qts, uint32_t at, uint32_t clocks,
                           bool picture)
{
    uint32_t states = 0x80 | (picture ? 0x40 : 0);
    uint16_t runs[64];
    unsigned n = 0;

    g_assert_cmpuint(clocks, <, 127 * ARRAY_SIZE(runs));
    for (; clocks > 127; clocks -= 127) {
        runs[n++] = 0x7f00 | states;
    }
    runs[n++] = 0x8000 | clocks << 8 | states;
    backend_push(qts, ODSY_BACKEND_HDR(0x2000 + at, (n + 1) / 2));
    for (unsigned i = 0; i < n; i += 2) {
        uint32_t high = i + 1 < n ? runs[i + 1] : 0;

        backend_push(qts, runs[i] | high << 16);
    }
}

/* Two fields a frame of PICTURE picture lines and 22 blank ones each. */
static void load_two_field_mode(QTestState *qts, uint32_t picture,
                                uint32_t clocks)
{
    push_line_type(qts, 0x10, clocks, false);
    push_line_type(qts, 0x40, clocks, true);
    backend_push(qts, ODSY_BACKEND_HDR(0x2400, 4));
    backend_push(qts, 22u << 16 | 0x10);
    backend_push(qts, picture << 16 | 0x40);
    backend_push(qts, 22u << 16 | 0x10);
    backend_push(qts, picture << 16 | 0x40);
    backend_push(qts, ODSY_BACKEND_HDR(0x2481, 1));
    backend_push(qts, 1);
}

/* Retrace interrupts Heart sees in a second of guest time, and sgi-vsync's. */
static unsigned heart_retraces_in_a_second(QTestState *qts, unsigned *vsyncs)
{
    unsigned seen = 0, base_vsyncs = qtest_get_irq_raise_count(qts, 0);

    route_to_heart(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    qtest_clock_step(qts, 1000);
    for (unsigned i = 0; i < 500; i++) {
        qtest_clock_step(qts, i ? 2000000 : 2000000 - 1000);
        if (heart_pending(qts, VPRO_RETRACE_VECTOR)) {
            seen++;
            qtest_writeq(qts, HEART_CLEAR, 1ULL << VPRO_RETRACE_VECTOR);
        }
    }
    *vsyncs = qtest_get_irq_raise_count(qts, 0) - base_vsyncs;
    return seen;
}

/* Two fields at 30 frames a second retrace once a frame, picture or half. */
static void check_two_field_retraces(uint32_t picture, uint32_t clocks)
{
    QTestState *qts = shared_sgi_vsync();
    unsigned vsyncs, seen;

    display_identity(qts);
    load_two_field_mode(qts, picture, clocks);
    seen = heart_retraces_in_a_second(qts, &vsyncs);
    g_assert_cmpuint(seen, >=, 29);
    g_assert_cmpuint(seen, <=, 31);
    g_assert_cmpuint(vsyncs, >=, 59);
    g_assert_cmpuint(vsyncs, <=, 61);
}

static void test_sgi_retrace_once_a_frame_in_a_progressive_mode(void)
{
    check_two_field_retraces(1024, 1720);
}

static void test_sgi_retrace_once_a_frame_in_an_interlaced_mode(void)
{
    check_two_field_retraces(512, 3376);
}

/* A viewer and a tap on one head see the one picture the board drew. */
static void test_sgi_tap_with_viewer(void)
{
    QTestState *qts = shared_sgi();
    uint64_t tap0 = qom_u64(qts, "x-test-tap-frames");
    Viewer *v = open_sgi();
    uint64_t seen;
    VFrame f;

    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    seen = f.serial;
    v_release(v, &f);
    set_test_pixel(qts, 5, 100, 0x11223300);
    tap_on(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* The sample waits for a retrace; the tap takes the same one. */
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, seen, 0, 0);
    v_stats(v);                 /* the producer has the request */
    qtest_clock_step(qts, 20000000);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames") - tap0, ==, 1);
    g_assert_cmphex(qom_u64(qts, "x-test-tap-hash"), ==, frame_hash(v, &f));
    v_release(v, &f);
    v_close(v);
}

/*
 * Head 0 (channel 0) is the one steerable head and reports the glyph cursor's
 * box origin, else the DAC cursor's, while one is enabled; the other heads
 * have no cursor.
 */
#define KONA_INDIRECT_SELECT (0x20000000000ULL + 11 * 0x1000000 + 0x8003c0)
#define KONA_INDIRECT_DATA   (0x20000000000ULL + 11 * 0x1000000 + 0x8003d0)

static void kona_dac_bytes(QTestState *qts, uint32_t index,
                           const uint8_t *bytes, unsigned count)
{
    qtest_writel(qts, KONA_INDIRECT_SELECT, 0xb00);
    qtest_writel(qts, KONA_INDIRECT_DATA, index & 0xff);
    qtest_writel(qts, KONA_INDIRECT_SELECT, 0xb00);
    qtest_writel(qts, KONA_INDIRECT_DATA, index >> 8);
    for (unsigned i = 0; i < count; i++) {
        qtest_writel(qts, KONA_INDIRECT_SELECT, 0xb02);
        qtest_writel(qts, KONA_INDIRECT_DATA, bytes[i]);
    }
}

static QTestState *shared_kona(uint32_t delay_ms)
{
    if (shared_kind != SHARED_KONA) {
        shared_finish();
        shared_qts = qtest_initf(
            "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M "
            "-S -display none -serial none -monitor none "
            "-device sgi-kona,slot=io4,fabric-hub-widget=9,product=ir2,"
            "display=dg5-2 -device display-shm,path=%s,x-test=on", sock_path);
        shared_kind = SHARED_KONA;
    } else {
        qtest_qmp_assert_success(shared_qts, "{'execute': 'stop'}");
        qtest_system_reset(shared_qts);
    }
    qom_set_path_u32(shared_qts, "/machine/module0/io4",
                     "x-test-compose-delay-ms", delay_ms);
    return shared_qts;
}

static void test_kona_head_0_is_steerable_with_its_cursor(void)
{
    QTestState *qts = shared_kona(0);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, SGI_HEAD);

    /* The pipe's two channels follow the test head. */
    g_assert_true(v->head[SGI_HEAD].present);
    g_assert_true(v->head[SGI_HEAD + 1].present);
    g_assert_cmpuint(v->head[SGI_HEAD].pointer_mode, ==, DSHM_POINTER_STEERED);
    g_assert_cmpuint(v->head[SGI_HEAD + 1].pointer_mode, !=,
                     DSHM_POINTER_STEERED);

    /* Position 16,32 with the cursor off: nothing is reported. */
    kona_dac_bytes(qts, 0x200, (const uint8_t[]){ 0x10, 0, 0x20, 0 }, 4);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    /* Enabled in X11 mode (control 5): the position follows, as a glyph. */
    kona_dac_bytes(qts, 0x204, (const uint8_t[]){ 5 }, 1);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 16);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 32);
    /* A signed origin, as the engine draws it. */
    kona_dac_bytes(qts, 0x200, (const uint8_t[]){ 0xfe, 0xff, 0xf0, 0xff }, 4);
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, -2);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, -16);
    v_close(v);
}

/* IRIX draws the XMAP glyph cursor and leaves the DAC's off; head 0 reports it. */
static void kona_xmap(QTestState *qts, uint32_t selector, uint32_t value)
{
    qtest_writel(qts, KONA_INDIRECT_SELECT, selector);
    qtest_writel(qts, KONA_INDIRECT_DATA, value);
}

static void test_kona_head_0_reports_the_glyph_cursor(void)
{
    QTestState *qts = shared_kona(0);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, SGI_HEAD);

    /* The position fields carry the box's corner plus 32; mode 2 shows it. */
    kona_xmap(qts, 0x102, (100 + 32) | (50 + 32) << 13);
    kona_xmap(qts, 0x103, 2);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 100);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 50);
    kona_xmap(qts, 0x102, (101 + 32) | (49 + 32) << 13);
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 101);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 49);

    /* Mode 0 turns the glyph off, and the viewer is told there is none. */
    kona_xmap(qts, 0x103, 0);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    v_close(v);
}

/*
 * KONA's compose, made slow, runs off the main loop: a clock step across a
 * retrace returns while the sample is out, and the frame follows.
 */
static void test_kona_retrace_during_compose(void)
{
    QTestState *qts = shared_kona(2000);
    Viewer *v = open_sgi();
    VFrame f;
    int64_t t0;

    g_assert_true(v->head[SGI_HEAD].present);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(300000);
    t0 = g_get_monotonic_time();
    qtest_clock_step(qts, 20 * 1000 * 1000);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 1000000);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    v_release(v, &f);
    v_close(v);
}

/* The default pipe realizes after display-shm sizes its table: no heads=. */
static void test_default_pipe_heads_published(void)
{
    QTestState *qts;
    Viewer *v;
    unsigned present = 0;

    shared_finish();
    qts = qtest_initf(
        "-M onyx2 -smp 4 -m 256M -S -display none "
        "-serial none -monitor none -device display-shm,path=%s", sock_path);
    v = v_open(sock_path, (VOpts) { .credit = 1 });

    for (unsigned i = 0; i < V_HEADS; i++) {
        present += v->head[i].present;
    }
    g_assert_cmpuint(present, ==, 2);
    v_close(v);
    qtest_quit(qts);
}

/* ---- A 2D PCI device --------------------------------------------------- */

static QTestState *shared_malta(void)
{
    if (shared_kind != SHARED_MALTA) {
        shared_finish();
        shared_qts = qtest_initf(
            "-M malta -vga none -device VGA,romfile= "
            "-device ati-vga,romfile= -display none -S -nodefaults "
            "-device display-shm,path=%s,x-test=on", sock_path);
        shared_kind = SHARED_MALTA;
    } else {
        qtest_qmp_assert_success(shared_qts, "{'execute': 'stop'}");
        qtest_system_reset(shared_qts);
    }
    return shared_qts;
}

/* A VGA is a surface head; a console the producer cannot take is not one. */
static void test_vga_head(void)
{
    QTestState *qts = shared_malta();
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    VFrame f;
    Dump d;

    g_assert_true(v->head[SGI_HEAD].present);
    g_assert_cmpuint(v->head[SGI_HEAD].flags & DSHM_HEAD_UNSUPPORTED, ==, 0);
    g_assert_true(v->head[SGI_HEAD + 1].present);
    g_assert_cmpuint(v->head[SGI_HEAD + 1].flags & DSHM_HEAD_UNSUPPORTED, ==,
                     DSHM_HEAD_UNSUPPORTED);
    g_assert_cmpuint(v->head[SGI_HEAD + 1].n_slots, ==, 0);
    g_assert_cmpuint(v->head[SGI_HEAD + 1].width, ==, 0);
    v_request(v, SGI_HEAD + 1, DSHM_REQ_FRAME, 0, 0, 0);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));

    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    g_assert_cmpuint(f.damage_kind, ==, DSHM_DAMAGE_WHOLE);
    g_assert_cmpuint(v->head[SGI_HEAD].width, >, 0);
    dump_take(qts, &d);
    check_against_dump(v, &f, &d);
    g_free(d.rgb);
    v_close(v);
}

/* A FRAME already in the socket is taken with no time left to wait. */
static void test_frame_in_socket_with_no_wait(void)
{
    Viewer *v;
    VFrame f;

    shared_malta();
    v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });

    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_readable(v, V_WAIT_MS));
    g_usleep(V_QUIET_MS * 1000);
    g_assert_true(v_frame(v, &f, 0));
    v_close(v);
}

int main(int argc, char **argv)
{
    const uint8_t erased[] = { 0xff, 0xff, 0xff, 0xff };
    int fd, ret;

    g_test_init(&argc, &argv, NULL);
    fd = g_file_open_tmp("display-shm-prom-XXXXXX", &prom_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, erased, sizeof(erased)), ==, sizeof(erased));
    close(fd);
    sock_dir = g_dir_make_tmp("display-shm-m-XXXXXX", NULL);
    g_assert(sock_dir);
    sock_path = g_build_filename(sock_dir, "d.sock", NULL);

    /* Group cases by shared machine so one boot serves each pool. */
    qtest_add_func("display-shm-machine/sgi-cursor-repeat",
                   test_sgi_cursor_repeat);
    qtest_add_func("display-shm-machine/sgi-cursor-block",
                   test_sgi_cursor_block);
    qtest_add_func("display-shm-machine/sgi-resolve", test_sgi_resolve);
    qtest_add_func("display-shm-machine/vpro-draw-marks-its-rows",
                   test_sgi_vpro_draw_marks_its_rows);
    qtest_add_func("display-shm-machine/sgi-retrace-pacing",
                   test_sgi_retrace_pacing);
    qtest_add_func("display-shm-machine/sgi-swap-on-idle-engine",
                   test_sgi_swap_on_idle_engine);
    qtest_add_func("display-shm-machine/sgi-vpro-idle-composes-nothing",
                   test_sgi_vpro_idle_composes_nothing);
    qtest_add_func("display-shm-machine/sgi-vpro-busy-board-composes-once",
                   test_sgi_vpro_busy_board_composes_once);
    qtest_add_func("display-shm-machine/sgi-vpro-busy-board-progress",
                   test_sgi_vpro_busy_board_progress_is_shown);
    qtest_add_func("display-shm-machine/sgi-vpro-busy-timer-stops",
                   test_sgi_vpro_busy_timer_stops);
    qtest_add_func("display-shm-machine/sgi-vpro-sample-leaves-main-loop",
                   test_sgi_vpro_sample_leaves_main_loop);
    qtest_add_func("display-shm-machine/sgi-vpro-store-during-compose",
                   test_sgi_vpro_store_during_compose_wakes);
    qtest_add_func("display-shm-machine/sgi-vpro-idle-during-compose",
                   test_sgi_vpro_idle_during_compose_is_watched);
    qtest_add_func("display-shm-machine/sgi-vpro-tap-takes-compose",
                   test_sgi_vpro_tap_takes_compose);
    qtest_add_func("display-shm-machine/sgi-vpro-display-pixel",
                   test_sgi_vpro_display_pixel);
    qtest_add_func("display-shm-machine/sgi-vpro-dma-upload",
                   test_sgi_vpro_dma_upload_is_shown);
    qtest_add_func("display-shm-machine/sgi-vpro-stop-takes-compose",
                   test_sgi_vpro_stop_takes_compose);
    qtest_add_func("display-shm-machine/sgi-vpro-retrace-during-compose",
                   test_sgi_vpro_retrace_during_compose);
    qtest_add_func("display-shm-machine/sgi-vpro-dma-done-during-compose",
                   test_sgi_vpro_dma_done_during_compose);
    qtest_add_func("display-shm-machine/sgi-vpro-rows-compose-leaves-loop",
                   test_sgi_vpro_rows_compose_leaves_main_loop);
    qtest_add_func("display-shm-machine/sgi-vpro-fill-settles-after-draw",
                   test_sgi_vpro_fill_settles_after_draw);
    qtest_add_func("display-shm-machine/sgi-vpro-resize-after-rows-taken",
                   test_sgi_vpro_resize_after_rows_taken);
    qtest_add_func("display-shm-machine/sgi-vpro-unplaced-change-is-whole",
                   test_sgi_vpro_unplaced_change_composes_whole);
    qtest_add_func("display-shm-machine/sgi-vpro-late-draw-reaches-viewer",
                   test_sgi_vpro_late_draw_reaches_the_viewer);
    qtest_add_func("display-shm-machine/sgi-tap-with-viewer",
                   test_sgi_tap_with_viewer);
    qtest_add_func("display-shm-machine/sgi-vpro-compose-fault-stops",
                   test_sgi_vpro_compose_fault_stops_the_machine);
    qtest_add_func("display-shm-machine/sgi-retrace-follows-the-loaded-mode",
                   test_sgi_retrace_follows_the_loaded_mode);
    qtest_add_func("display-shm-machine/sgi-retrace-once-a-frame-progressive",
                   test_sgi_retrace_once_a_frame_in_a_progressive_mode);
    qtest_add_func("display-shm-machine/sgi-retrace-once-a-frame-interlaced",
                   test_sgi_retrace_once_a_frame_in_an_interlaced_mode);
    qtest_add_func("display-shm-machine/sgi-tap-without-viewer",
                   test_sgi_tap_without_viewer);
    qtest_add_func("display-shm-machine/sgi-impact-cursor-position",
                   test_sgi_impact_cursor_position);
    qtest_add_func("display-shm-machine/sgi-impact-sample-leaves-main-loop",
                   test_sgi_impact_sample_leaves_main_loop);
    qtest_add_func("display-shm-machine/sgi-impact-sample-bus-at-start",
                   test_sgi_impact_sample_bus_at_start);
    qtest_add_func("display-shm-machine/sgi-impact-waiter-takes-compose",
                   test_sgi_impact_waiter_takes_compose);
    qtest_add_func("display-shm-machine/sgi-impact-resize-with-compose-out",
                   test_sgi_impact_resize_with_compose_out);
    qtest_add_func("display-shm-machine/sgi-impact-reset-with-compose-out",
                   test_sgi_impact_reset_with_compose_out);
    qtest_add_func("display-shm-machine/kona-head-0-steerable-with-cursor",
                   test_kona_head_0_is_steerable_with_its_cursor);
    qtest_add_func("display-shm-machine/kona-head-0-glyph-cursor",
                   test_kona_head_0_reports_the_glyph_cursor);
    qtest_add_func("display-shm-machine/kona-retrace-during-compose",
                   test_kona_retrace_during_compose);
    qtest_add_func("display-shm-machine/vga-head", test_vga_head);
    qtest_add_func("display-shm-machine/frame-in-socket-with-no-wait",
                   test_frame_in_socket_with_no_wait);
    qtest_add_func("display-shm-machine/sgi-gbe-cursor-hide-waits-a-frame",
                   test_sgi_gbe_cursor_hide_waits_a_frame);
    qtest_add_func("display-shm-machine/sgi-gbe-cursor-position",
                   test_sgi_gbe_cursor_position);
    qtest_add_func("display-shm-machine/kona-default-pipe-heads",
                   test_default_pipe_heads_published);
    ret = g_test_run();
    shared_finish();

    unlink(prom_path);
    rmdir(sock_dir);
    return ret;
}
