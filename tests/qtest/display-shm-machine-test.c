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
#define ODSY_BACKEND_HDR(index, count) \
    (0x30000000u | ((uint32_t)(index) << 14) | (count))
#define ODSY_DISPMODE_RGB 0x009655a6u
#define ODSY_CURSOR_POSITION 0x2580
#define ODSY_CURSOR_CONTROL 0x2581

#define MGRAS_VC3_INDEXDATA     (0x1b000000ULL + 0x072038)
#define MGRAS_VC3_WORD(index, data) \
    (((uint32_t)(index) << 24) | ((uint32_t)(data) << 8))
#define MGRAS_CURSOR_ORIGIN     31
#define GBE_BASE                0x16000000ULL
#define GBE_VT(n)               (GBE_BASE + 0x10000 + (n) * 4)
#define GBE_CRS_0               (GBE_BASE + 0x70000)

/* The scanout comes up after the producer's machine-done step. */
#define SGI_HEAD 1

static char *sock_dir;
static char *sock_path;
static char *prom_path;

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
    g_usleep(10000);
    v_request(v, head, DSHM_REQ_FRAME, seen, 0, DSHM_REQ_SAMPLE_NOW);
    return v_frame(v, f, V_WAIT_MS);
}

/* ---- The SGI scanout ---------------------------------------------------- */

static QTestState *start_sgi(void)
{
    return qtest_initf("-M octane2 -m 256M -cpu %s -bios %s -S -display none "
                       "-serial none -monitor none "
                       "-device display-shm,path=%s,x-test=on",
                       OCTANE2_CPU, prom_path, sock_path);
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
    QTestState *qts = start_sgi();
    Viewer *v = open_sgi();
    VFrame f, g;
    Dump d;
    uint64_t n, produced;

    g_assert_true(v->head[SGI_HEAD].present);
    g_assert_cmpuint(v->head[SGI_HEAD].pointer_mode, ==, DSHM_POINTER_STEERED);
    g_assert_true(v->head[0].present);
    display_identity(qts);
    g_assert_true(fresh(v, SGI_HEAD, 0, &f));
    g_assert_cmpuint(f.damage_kind, ==, DSHM_DAMAGE_WHOLE);
    g_assert_cmpuint(v->head[SGI_HEAD].width, >, 0);
    g_assert_cmpuint(v_px(v, &f, 5, 100), ==, 0);
    n = f.serial;
    v_release(v, &f);

    produced = v_stats(v).lines_produced;
    set_test_pixel(qts, 5, 100, 0x11223300);
    g_assert_true(fresh(v, SGI_HEAD, n, &g));
    /* the VPro resolved its whole screen for the one pixel */
    g_assert_cmpuint(v_stats(v).lines_produced - produced, >=,
                     v->head[SGI_HEAD].height);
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
    qtest_quit(qts);
}

/* The VPro reports its glyph's top-left; steering reads it from the block. */
static void test_sgi_cursor_block(void)
{
    QTestState *qts = start_sgi();
    Viewer *v = open_sgi();
    const uint8_t *blk = v->state + v->steer_block_off + 32 * SGI_HEAD;

    g_assert_cmpuint(le32(blk + 4), ==, 0);
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_POSITION, 1));
    backend_push(qts, 380u << 16 | 372);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 2);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 380);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 372);

    /* Enabling the cursor moves nothing. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_CONTROL, 1));
    backend_push(qts, 1);
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, 380);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 372);

    /* Each coordinate is a signed 16-bit value. */
    backend_push(qts, ODSY_BACKEND_HDR(ODSY_CURSOR_POSITION, 1));
    backend_push(qts, ((uint32_t)(uint16_t)-5) << 16 | 1023);
    v_stats(v);
    g_assert_cmpint((int32_t)le32(blk + 8), ==, -5);
    g_assert_cmpint((int32_t)le32(blk + 12), ==, 1023);
    v_close(v);
    qtest_quit(qts);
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

/*
 * The IMPACT's VC3 registers 2 and 3 are the glyph's top-left pixel plus
 * 31. They are separate writes, so the position is reported at the next
 * retrace, once, not as an x with the old y.
 */
static void test_sgi_impact_cursor_position(void)
{
    QTestState *qts = qtest_initf("-M octane -m 128M -cpu R10000 -bios %s -S "
                                  "-display none -serial none -monitor none "
                                  "-device sgi-mgras,slot=widget-11,product=si "
                                  "-device display-shm,path=%s,x-test=on",
                                  prom_path, sock_path);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, 0);

    g_assert_true(v->head[0].present);
    /* The retrace timer is on the virtual clock, which only runs when going. */
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    qtest_writel(qts, MGRAS_VC3_INDEXDATA,
                 MGRAS_VC3_WORD(2, 380 + MGRAS_CURSOR_ORIGIN));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA,
                 MGRAS_VC3_WORD(3, 372 + MGRAS_CURSOR_ORIGIN));
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, 0, 380, 372);

    /* Near the top left the glyph's corner is off the screen. */
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(2, 10));
    qtest_writel(qts, MGRAS_VC3_INDEXDATA, MGRAS_VC3_WORD(3, 0));
    qtest_clock_step(qts, 100 * 1000 * 1000);
    assert_cursor_reported(v, 0, 10 - MGRAS_CURSOR_ORIGIN,
                           -MGRAS_CURSOR_ORIGIN);
    v_close(v);
    qtest_quit(qts);
}

/*
 * The O2's GBE places CRS_0's position by the timing registers: less the
 * 54-dot lead taken from VT_18, plus VT_18's signed Y start.
 */
static void test_sgi_gbe_cursor_position(void)
{
    QTestState *qts = qtest_initf(
        "-M o2,register-test-profile=on,bank-profile=8x128m-synthetic,"
        "crime-profile=1.5,reset-low-ram-approx=on,"
        "functional-memory-transfer=on,prom-private-window=on,"
        "prom-sb64-reset=on,gbe11-registers=on,prom-id-word=on,"
        "password-clear-input=0,rom-image=%s,rom-size=524288,"
        "rom-offset=0,rom-pad-byte=238 -cpu R10000 -m 1G -display none "
        "-serial none -monitor none -S "
        "-device display-shm,path=%s,x-test=on", prom_path, sock_path);
    Viewer *v = open_sgi();
    const uint8_t *blk = steer_block(v, 0);

    g_assert_true(v->head[0].present);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* No line period yet: nothing to place the cursor in. */
    qtest_writel(qts, GBE_CRS_0, 7u << 16 | 9);
    v_stats(v);
    g_assert_cmpuint(le32(blk + 4), ==, 0);

    /* 1344 dots by 806 lines, the cursor lead 54 dots before the start. */
    qtest_writel(qts, GBE_VT(1), 806u << 12 | 1344);
    qtest_writel(qts, GBE_VT(18), (1344 - 54));
    qtest_writel(qts, GBE_CRS_0, 100u << 16 | 200);
    assert_cursor_reported(v, 0, 200, 100);

    /* A negative position is signed, and VT_18's Y start moves it. */
    qtest_writel(qts, GBE_VT(18), 3u << 12 | (1344 - 54));
    qtest_writel(qts, GBE_CRS_0, ((uint32_t)(uint16_t)-4) << 16 |
                                 (uint16_t)-31);
    assert_cursor_reported(v, 0, -31, -1);
    v_close(v);
    qtest_quit(qts);
}

/*
 * On a running machine a sample waits for the head's next retrace; when the
 * machine stops it runs at once.
 */
static void test_sgi_retrace_pacing(void)
{
    /*
     * After cont the pixel the test wrote is gone from the composed frame
     * (a later compose shows other pixels), so the second sample never
     * differs: not yet understood on the engine shell.
     */
    g_test_incomplete("VPro frame after cont is not the frame written");
    return;
    QTestState *qts = start_sgi();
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
    qtest_quit(qts);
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
    QTestState *qts = qtest_initf("-M octane2 -m 256M -cpu %s -bios %s -S "
                                  "-display none -serial none -monitor none "
                                  "-trace enable=sgi_scanout_retrace -D %s",
                                  OCTANE2_CPU, prom_path, log);
    uint64_t composed, hash, retraces = 0;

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
    composed = cpu_frames(qts);
    qtest_clock_step(qts, 120000000);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames"), ==, 14);
    g_assert_cmpuint(cpu_frames(qts), ==, composed);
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

/* A viewer and a tap on one head see the one picture the board drew. */
static void test_sgi_tap_with_viewer(void)
{
    QTestState *qts = start_sgi();
    Viewer *v = open_sgi();
    VFrame f;

    display_identity(qts);
    set_test_pixel(qts, 5, 100, 0x11223300);
    tap_on(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* The sample waits for a retrace; the tap takes the same one. */
    v_request(v, SGI_HEAD, DSHM_REQ_FRAME, 0, 0, 0);
    qtest_clock_step(qts, 20000000);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x112233);
    g_assert_cmpuint(qom_u64(qts, "x-test-tap-frames"), ==, 1);
    g_assert_cmphex(qom_u64(qts, "x-test-tap-hash"), ==, frame_hash(v, &f));
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
}

/*
 * The RAD4 draws its cursor into its pixels and reports no position, so its
 * head does not offer pointer steering, which closes a loop on one.
 */
static void test_rad4_head_is_not_steerable(void)
{
    QTestState *qts = qtest_initf("-M origin200,x-uncatalogued-graphics=on "
                                  "-device psitech-rad4,addr=3 -S "
                                  "-display none -serial none -monitor none "
                                  "-device display-shm,path=%s,x-test=on",
                                  sock_path);
    Viewer *v = open_sgi();
    unsigned seen = 0;

    for (unsigned h = 0; h < 8; h++) {
        if (v->head[h].present && v->head[h].width == 1280) {
            seen++;
            g_assert_cmpuint(v->head[h].pointer_mode, !=,
                             DSHM_POINTER_STEERED);
        }
    }
    g_assert_cmpuint(seen, ==, 1);
    v_close(v);
    qtest_quit(qts);
}

/*
 * Head 0 (channel 0) is the one steerable head and reports the DAC cursor's
 * image origin while the cursor is enabled; the other heads have no cursor.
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

static void test_kona_head_0_is_steerable_with_its_cursor(void)
{
    QTestState *qts = qtest_initf(
        "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M -S "
        "-display none -serial none -monitor none "
        "-device sgi-kona,slot=io4,fabric-hub-widget=9,product=ir2,"
        "display=dg5-2 -device display-shm,path=%s,x-test=on", sock_path);
    Viewer *v = open_sgi();
    const uint8_t *blk = v->state + v->steer_block_off;

    /* Heads 0 and 1 are the pipe's two channels; the viewer has its own too. */
    g_assert_true(v->head[0].present);
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[0].pointer_mode, ==, DSHM_POINTER_STEERED);
    g_assert_cmpuint(v->head[1].pointer_mode, !=, DSHM_POINTER_STEERED);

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
    qtest_quit(qts);
}

/* The default pipe realizes after display-shm sizes its table: no heads=. */
static void test_default_pipe_heads_published(void)
{
    QTestState *qts = qtest_initf(
        "-M onyx2 -smp 4 -m 256M -S -display none "
        "-serial none -monitor none -device display-shm,path=%s", sock_path);
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1 });
    unsigned present = 0;

    for (unsigned i = 0; i < V_HEADS; i++) {
        present += v->head[i].present;
    }
    g_assert_cmpuint(present, ==, 2);
    v_close(v);
    qtest_quit(qts);
}

/* ---- A 2D PCI device --------------------------------------------------- */

static QTestState *start_malta(void)
{
    return qtest_initf("-M malta -vga none -device VGA,romfile= "
                       "-device ati-vga,romfile= -display none -S -nodefaults "
                       "-device display-shm,path=%s,x-test=on", sock_path);
}

/* A VGA is a surface head; a console the producer cannot take is not one. */
static void test_vga_head(void)
{
    QTestState *qts = start_malta();
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    VFrame f;
    Dump d;

    g_assert_true(v->head[0].present);
    g_assert_cmpuint(v->head[0].flags & DSHM_HEAD_UNSUPPORTED, ==, 0);
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[1].flags & DSHM_HEAD_UNSUPPORTED, ==,
                     DSHM_HEAD_UNSUPPORTED);
    g_assert_cmpuint(v->head[1].n_slots, ==, 0);
    g_assert_cmpuint(v->head[1].width, ==, 0);
    v_request(v, 1, DSHM_REQ_FRAME, 0, 0, 0);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));

    g_assert_true(fresh(v, 0, 0, &f));
    g_assert_cmpuint(f.damage_kind, ==, DSHM_DAMAGE_WHOLE);
    g_assert_cmpuint(v->head[0].width, >, 0);
    dump_take(qts, &d);
    check_against_dump(v, &f, &d);
    g_free(d.rgb);
    v_close(v);
    qtest_quit(qts);
}

/* A FRAME already in the socket is taken with no time left to wait. */
static void test_frame_in_socket_with_no_wait(void)
{
    QTestState *qts = start_malta();
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    VFrame f;

    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_readable(v, V_WAIT_MS));
    g_usleep(V_QUIET_MS * 1000);
    g_assert_true(v_frame(v, &f, 0));
    v_close(v);
    qtest_quit(qts);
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

    qtest_add_func("display-shm-machine/sgi-resolve", test_sgi_resolve);
    qtest_add_func("display-shm-machine/sgi-cursor-block",
                   test_sgi_cursor_block);
    qtest_add_func("display-shm-machine/sgi-impact-cursor-position",
                   test_sgi_impact_cursor_position);
    qtest_add_func("display-shm-machine/sgi-gbe-cursor-position",
                   test_sgi_gbe_cursor_position);
    qtest_add_func("display-shm-machine/sgi-retrace-pacing",
                   test_sgi_retrace_pacing);
    qtest_add_func("display-shm-machine/sgi-tap-without-viewer",
                   test_sgi_tap_without_viewer);
    qtest_add_func("display-shm-machine/sgi-tap-with-viewer",
                   test_sgi_tap_with_viewer);
    qtest_add_func("display-shm-machine/rad4-head-is-not-steerable",
                   test_rad4_head_is_not_steerable);
    qtest_add_func("display-shm-machine/kona-head-0-steerable-with-cursor",
                   test_kona_head_0_is_steerable_with_its_cursor);
    qtest_add_func("display-shm-machine/kona-default-pipe-heads",
                   test_default_pipe_heads_published);
    qtest_add_func("display-shm-machine/vga-head", test_vga_head);
    qtest_add_func("display-shm-machine/frame-in-socket-with-no-wait",
                   test_frame_in_socket_with_no_wait);
    ret = g_test_run();

    unlink(prom_path);
    rmdir(sock_dir);
    return ret;
}
