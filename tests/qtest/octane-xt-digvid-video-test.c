/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * DMediaPro DM2 (XT-DIGVID) output payload: the frame a completed output slot
 * reads from guest memory, in each memory packing, as the DM2's console and
 * as the frames of a file sink. The expectations are the manual's packing
 * diagrams and standard YCbCr, written out in this file, not the model's.
 * See "The data transfer" and "Model choices" in
 * docs/system/mips/sgi/hardware/xt-digvid.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include <math.h>
#include "libqtest.h"
#include "qobject/qdict.h"
#include "memtx.h"
#include "sgi-migrate.h"
#ifndef _WIN32
#include "display-shm-viewer.h"
#endif

#define BOARD       (0x10000000ULL + (10ULL << 24))
#define RAM         0x20000000ULL
#define PATH        "/machine/module0/dm2"
#define OCTANE2_CPU "R12000,r12000-prid=0xe35,r12000-fpu-id=0x900," \
    "reset-mode=0x1aa683"

#define GIF(off)        (0x800000 + (off))
#define CTL_OUT         GIF(0x14)
#define START_OUT       GIF(0x1c)
#define RING_RESET_OUT  GIF(0x74)
#define TX(k)           GIF(0x3804 + 8 * (k))
#define DOORBELL        GIF(0x38ec)
#define RX(k)           GIF(0x3884 + 8 * (k))
#define RX_RELEASE      GIF(0x38f4)
#define MAP(i)          (0x100000 + 4 * (i))
#define XG_DEST_UPPER   0x34
#define XG_DEST_LOWER   0x3c
#define XG_VECTORS      0x5c
#define XG_CONTROL      0x24

#define RING0_HOST      (RAM + 0x100000)
#define RING1_HOST      (RAM + 0x104000)
#define IN_HOST         (RAM + 0x600000)
#define OUT_HOST        (RAM + 0x800000)
#define CTL_IN          GIF(0x3c)
#define START_IN        GIF(0x44)
#define RING_RESET_IN   GIF(0x64)
#define SLOT0_HOST      (RAM + 0x108000)
#define IRQ_SINK        (RAM + 0x110000)
#define MAP_VALID_ENTRY(host)   (0x20000000u | (uint32_t)(((host) >> 14) << 2))
#define F_VALID         0x1u
#define F_TX            0x40000u
#define F_INPUT_OFF     0x4u
#define F_PARITY        0x40u
#define F_RX            0x80000u
#define F_FIELD         0x80u
#define F_DONE(k)       (0x100u << (k))
#define FIELD_NS        16683333    /* 525 timing, 1001/60000 s */
#define FIELD_NS_625    20000000    /* 625 timing, 1/50 s */

enum { P8, P10, P10L, P10R, PACKINGS };
static const char *const packing_name[] = { "8", "10", "10in16l", "10in16r" };

static QTestState *qts;
static uint64_t slot_host = SLOT0_HOST;
static char *flash_path;
static unsigned ring_idx[2];
static unsigned field_ns = FIELD_NS;

static void wr(uint32_t off, uint32_t value)
{
    qtest_writel(qts, BOARD + off, value);
}

static void ram_set_l(uint64_t addr, uint32_t value)
{
    uint8_t b[4];

    stl_be_p(b, value);
    qtest_memwrite(qts, addr, b, sizeof(b));
}

static uint32_t ram_l(uint64_t addr)
{
    uint8_t b[4];

    qtest_memread(qts, addr, b, sizeof(b));
    return ldl_be_p(b);
}

static uint32_t ring_pop(unsigned pipe)
{
    uint64_t at = (pipe ? RING1_HOST : RING0_HOST) + ring_idx[pipe] * 0x80 + 4;
    uint32_t flags = ram_l(at);

    if (flags & F_VALID) {
        ram_set_l(at, flags & ~F_VALID);
        ring_idx[pipe] = (ring_idx[pipe] + 1) % 16;
    }
    return flags;
}

static void send_record_bytes(const uint8_t m[24])
{
    for (unsigned k = 0; k < 12; k++) {
        wr(TX(k), (m[2 * k] << 8) | m[2 * k + 1]);
    }
    wr(DOORBELL, 1);
    /* The VBOB acknowledges a set message in the output ring. */
    g_assert_cmphex(ring_pop(0), ==, F_VALID | F_TX);
}

/* The 525 timing record of a W by H raster, W a multiple of two. */
static void send_record(unsigned w, unsigned field_h)
{
    uint8_t m[24] = {
        18, 0, 0xa2, 6, 0x03, 0x5a, w >> 8, w, 0x02, 0x0d,
        field_h >> 8, field_h, 0x01, 0x0a, field_h >> 8, field_h, 16, 17, 1,
    };

    send_record_bytes(m);
}

/* The 625 timing record: 864 by 625 samples, field 2 from line 313. */
static void send_record_625(unsigned w, unsigned field_h)
{
    uint8_t m[24] = {
        18, 0, 0xa2, 6, 0x03, 0x60, w >> 8, w, 0x02, 0x71,
        field_h >> 8, field_h, 0x01, 0x39, field_h >> 8, field_h, 22, 23, 1,
    };

    send_record_bytes(m);
}

enum {
    POOL_PLAIN,
    POOL_SINK_16_8,
    POOL_SINK_16_10,
    POOL_SINK_625_8,
    POOL_SINK_1080_10,
    POOL_SRC_SD3,
    POOL_SRC_RGB_FLAT,
    POOL_SRC_RGB_STRIPE_525,
    POOL_SRC_RGB_STRIPE_625,
    POOL_COUNT,
};

typedef struct VideoPool {
    QTestState *qts;
    char *dir;
    char *path;
} VideoPool;

static VideoPool video_pool[POOL_COUNT];

/* The driver's attach, again after a machine reset has cleared the board. */
static void attach(void)
{
    ring_idx[0] = ring_idx[1] = 0;
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-test-gif-loaded','value':true}}", PATH);
    /* Interrupt destination, vectors, ring and slot. */
    wr(XG_DEST_UPPER, 8u << 16);
    wr(XG_DEST_LOWER, IRQ_SINK);
    wr(XG_VECTORS, 0x41 | (0x42u << 9) | (0x43u << 18) | 0x20100);
    wr(XG_CONTROL, 0x4200 | 10 | (8u << 22) | (1u << 17));
    wr(0x108000, MAP_VALID_ENTRY(RING0_HOST));
    wr(0x109000, MAP_VALID_ENTRY(RING1_HOST));
    wr(MAP(0x1400), MAP_VALID_ENTRY(SLOT0_HOST));
}

static void start(const char *dm2, const char *extra)
{
    g_autofree char *quoted = g_shell_quote(flash_path);

    qts = qtest_initf(MEMTX_TEST_DEVICE "-M octane2 -m 64M -cpu " OCTANE2_CPU
                      " -bios %s -S -display none -vga none %s "
                      "-device sgi-xt-digvid,slot=widget-10,id=dm2%s%s",
                      quoted, extra, *dm2 ? "," : "", dm2);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    attach();
}

static void set_packing(const char *packing)
{
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-packing','value':%s}}", PATH, packing);
}

static void pool_reset(VideoPool *vp, const char *packing)
{
    qts = vp->qts;
    slot_host = SLOT0_HOST;
    field_ns = FIELD_NS;
    qtest_system_reset(qts);
    /* Reset clears the device, not the ring descriptors in guest RAM. */
    qtest_memset(qts, RING0_HOST, 0, 0x1000);
    qtest_memset(qts, RING1_HOST, 0, 0x1000);
    attach();
    if (packing) {
        set_packing(packing);
    }
}

static void pool_plain_acquire(const char *packing)
{
    VideoPool *vp = &video_pool[POOL_PLAIN];

    if (!vp->qts) {
        g_autofree char *props = g_strdup_printf("x-packing=%s", packing);

        start(props, "");
        vp->qts = qts;
    } else {
        pool_reset(vp, packing);
    }
}

static uint64_t sink_get(const char *prop);

static void pool_sink_acquire(unsigned id, const char *packing,
                              const char **out_path, uint64_t *before)
{
    VideoPool *vp = &video_pool[id];

    if (!vp->qts) {
        g_autofree char *cmd = NULL;
        g_autofree char *props = NULL;

        vp->dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
        vp->path = g_build_filename(vp->dir, "out.y4m", NULL);
        cmd = g_strdup_printf("-device sgi-video-file-sink,id=rec,path=%s",
                              vp->path);
        props = g_strdup_printf("out-sink=rec,x-packing=%s", packing);
        start(props, cmd);
        vp->qts = qts;
    } else {
        pool_reset(vp, packing);
    }
    *out_path = vp->path;
    *before = sink_get("frames");
}

static void pool_cleanup(void)
{
    for (unsigned i = 0; i < POOL_COUNT; i++) {
        VideoPool *vp = &video_pool[i];

        if (vp->qts) {
            qtest_quit(vp->qts);
            vp->qts = NULL;
        }
        if (vp->path) {
            g_unlink(vp->path);
            g_clear_pointer(&vp->path, g_free);
        }
        if (vp->dir) {
            g_rmdir(vp->dir);
            g_clear_pointer(&vp->dir, g_free);
        }
    }
}

/* One frame: the bytes at @off in slot 1, start @start, armed, then fields. */
static void play_at(const uint8_t *mem, size_t len, uint32_t off,
                    uint32_t start, unsigned fields)
{
    qtest_bufwrite(qts, slot_host + off, mem, len);
    wr(RING_RESET_OUT, 0);
    ring_idx[0] = 0;
    wr(START_OUT, start);
    wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
    for (unsigned i = 0; i < fields; i++) {
        qtest_clock_step(qts, field_ns);
        g_assert_cmphex(ring_pop(0) & 0x80, ==, 0x80);
    }
}

/* One frame: the bytes in slot 1 (start 0x1000), armed, then its fields. */
static void play(const uint8_t *mem, size_t len, unsigned fields)
{
    play_at(mem, len, 0x1000, 0x1000, fields);
}

/* ---- Frames: samples in, packed memory out, and the file they become ---- */

typedef struct Frame {
    unsigned w, h, depth;
    /* The Y4M frame rate, "30000:1001" when NULL. */
    const char *rate;
    uint16_t *y, *cb, *cr;
} Frame;

static Frame *frame_new(unsigned w, unsigned h, unsigned depth, unsigned seed)
{
    Frame *f = g_new0(Frame, 1);
    unsigned mask = (1u << depth) - 1;

    f->w = w;
    f->h = h;
    f->depth = depth;
    f->y = g_new(uint16_t, w * h);
    f->cb = g_new(uint16_t, w * h / 2);
    f->cr = g_new(uint16_t, w * h / 2);
    for (unsigned i = 0; i < w * h; i++) {
        f->y[i] = (i * 37 + seed * 11 + 5) & mask;
    }
    for (unsigned i = 0; i < w * h / 2; i++) {
        f->cb[i] = (i * 53 + seed * 7 + 1) & mask;
        f->cr[i] = (i * 29 + seed * 13 + 3) & mask;
    }
    return f;
}

static void frame_free(Frame *f)
{
    g_free(f->y);
    g_free(f->cb);
    g_free(f->cr);
    g_free(f);
}

/* The manual's CbYCrY diagrams, one pair of pixels at a time. */
static size_t pair_bytes(int packing, unsigned w)
{
    return packing == P8 ? 2 * w : packing == P10 ? 5 * w / 2 : 4 * w;
}

static void put_pair(int packing, const uint16_t s[4], uint8_t *d)
{
    switch (packing) {
    case P8:
        for (int k = 0; k < 4; k++) {
            d[k] = s[k];
        }
        break;
    case P10: {
        uint64_t b = ((uint64_t)s[0] << 30) | ((uint64_t)s[1] << 20) |
                     (s[2] << 10) | s[3];

        for (int k = 0; k < 5; k++) {
            d[k] = b >> (32 - 8 * k);
        }
        break;
    }
    case P10L:
        for (int k = 0; k < 4; k++) {
            stw_be_p(d + 2 * k, (s[k] << 6) | (s[k] >> 4));
        }
        break;
    default:
        for (int k = 0; k < 4; k++) {
            stw_be_p(d + 2 * k, s[k]);
        }
    }
}

static uint8_t *frame_pack(const Frame *f, int packing, size_t *len)
{
    size_t row = pair_bytes(packing, f->w);
    size_t step = row / (f->w / 2);
    uint8_t *mem = g_malloc0(row * f->h);

    for (unsigned y = 0; y < f->h; y++) {
        for (unsigned i = 0; i < f->w / 2; i++) {
            size_t yi = y * f->w + 2 * i, ci = y * (f->w / 2) + i;
            uint16_t s[4] = { f->cb[ci], f->y[yi], f->cr[ci], f->y[yi + 1] };

            put_pair(packing, s, mem + y * row + i * step);
        }
    }
    *len = row * f->h;
    return mem;
}

/* The Y4M file's header, or one frame of it. */
static GString *y4m_header(const Frame *f)
{
    GString *s = g_string_new(NULL);

    g_string_printf(s, "YUV4MPEG2 W%u H%u F%s It A0:0 C422%s\n", f->w, f->h,
                    f->rate ?: "30000:1001", f->depth == 10 ? "p10" : "");
    return s;
}

static void y4m_frame(GString *out, const Frame *f)
{
    const uint16_t *plane[3] = { f->y, f->cb, f->cr };
    unsigned count[3] = { f->w * f->h, f->w * f->h / 2, f->w * f->h / 2 };
    size_t step = f->depth == 10 ? 2 : 1;
    size_t base = out->len;
    uint8_t *dst;

    g_string_set_size(out, base + 6 + (size_t)f->w * f->h * 2 * step);
    dst = (uint8_t *)out->str + base;
    memcpy(dst, "FRAME\n", 6);
    dst += 6;
    for (int p = 0; p < 3; p++) {
        for (unsigned i = 0; i < count[p]; i++) {
            uint16_t v = plane[p][i];

            *dst++ = v & 0xff;
            if (step == 2) {
                *dst++ = v >> 8;
            }
        }
    }
}

static char *file_sha(const char *path)
{
    g_autofree char *data = NULL;
    gsize len;

    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)data, len);
}

static char *string_sha(const GString *s)
{
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)s->str,
                                       s->len);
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

static void sink_wait(uint64_t written)
{
    for (int i = 0; i < 50000 && sink_get("written") < written; i++) {
        g_usleep(200);
    }
    g_assert_cmpuint(sink_get("written"), ==, written);
}

/* 0x00RRGGBB of each pixel of the DM2's console, from a screendump. */
static void dump_console(unsigned w, unsigned h, uint32_t *rgb)
{
    g_autofree char *header = g_strdup_printf("P6\n%u %u\n255\n", w, h);
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("dm2-dump-XXXXXX", &error);
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    g_autofree gchar *data = NULL;
    gsize len = 0;

    g_assert_no_error(error);
    qtest_qmp_assert_success(qts,
        "{'execute':'screendump','arguments':{'filename':%s,'device':'dm2',"
        "'head':0}}", path);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_unlink(path);
    g_rmdir(dir);
    g_assert_cmpuint(len, ==, strlen(header) + w * h * 3);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    for (unsigned i = 0; i < w * h; i++) {
        const uint8_t *p = (uint8_t *)data + strlen(header) + 3 * i;

        rgb[i] = p[0] << 16 | p[1] << 8 | p[2];
    }
}

static int channel(double v)
{
    return v < 0 ? 0 : v > 255 ? 255 : lround(v);
}

/* ITU-R BT.601 from the standard's coefficients, limited range. */
static void check_picture(const Frame *f, const uint32_t *rgb)
{
    for (unsigned y = 0; y < f->h; y++) {
        for (unsigned x = 0; x < f->w; x++) {
            unsigned sh = f->depth - 8;
            double l = (f->y[y * f->w + x] >> sh) - 16;
            double u = (f->cb[y * f->w / 2 + x / 2] >> sh) - 128;
            double v = (f->cr[y * f->w / 2 + x / 2] >> sh) - 128;
            double r = 255.0 / 219 * l + 255.0 / 224 * 1.402 * v;
            double g = 255.0 / 219 * l - 255.0 / 224 * 0.344136 * u -
                       255.0 / 224 * 0.714136 * v;
            double b = 255.0 / 219 * l + 255.0 / 224 * 1.772 * u;
            uint32_t got = rgb[y * f->w + x];

            g_assert_cmpint(abs((int)(got >> 16) - channel(r)), <=, 1);
            g_assert_cmpint(abs((int)((got >> 8) & 0xff) - channel(g)), <=, 1);
            g_assert_cmpint(abs((int)(got & 0xff) - channel(b)), <=, 1);
        }
    }
}

enum { W = 16, H = 16 };

/*
 * Every packing: the console shows the colours of the samples the guest
 * stored, and the sink's file holds those samples, byte for byte.
 */
static void test_packings(void)
{
    for (int p = 0; p < PACKINGS; p++) {
        unsigned depth = p == P8 ? 8 : 10;
        Frame *f = frame_new(W, H, depth, p);
        const char *path;
        uint64_t before;
        g_autofree uint8_t *mem = NULL;
        g_autofree char *want = NULL, *got = NULL, *data = NULL;
        GString *hdr = y4m_header(f);
        GString *frame = g_string_new(NULL);
        size_t len, fsize;
        gsize flen = 0;
        uint32_t rgb[W * H];

        g_test_message("packing %s", packing_name[p]);
        pool_sink_acquire(p == P8 ? POOL_SINK_16_8 : POOL_SINK_16_10,
                          packing_name[p], &path, &before);
        send_record(W, H / 2);
        mem = frame_pack(f, p, &len);
        play(mem, len, 2);
        dump_console(W, H, rgb);
        check_picture(f, rgb);
        sink_wait(before + 1);
        y4m_frame(frame, f);
        fsize = frame->len;
        g_assert_true(g_file_get_contents(path, &data, &flen, NULL));
        g_assert_cmpuint(flen, ==, hdr->len + (before + 1) * fsize);
        g_assert_cmpmem(data, hdr->len, hdr->str, hdr->len);
        want = string_sha(frame);
        got = g_compute_checksum_for_data(G_CHECKSUM_SHA256,
            (const guchar *)data + hdr->len + before * fsize, fsize);
        g_assert_cmpstr(got, ==, want);
        g_assert_cmpuint(sink_get("frames"), ==, before + 1);
        g_assert_cmpuint(sink_get("dropped"), ==, 0);
        g_string_free(hdr, true);
        g_string_free(frame, true);
        frame_free(f);
    }
}

/*
 * The packing is a property because no register shows it: memory laid out
 * as 8-bit bytes but unpacked as 10-bit gives another picture.
 */
static void test_mismatched_packing(void)
{
    Frame *f = frame_new(W, H, 8, 3);
    g_autofree uint8_t *mem = NULL;
    uint32_t rgb8[W * H], rgb10[W * H];
    size_t len;

    mem = frame_pack(f, P8, &len);
    pool_plain_acquire("8");
    send_record(W, H / 2);
    play(mem, len, 2);
    dump_console(W, H, rgb8);
    check_picture(f, rgb8);
    pool_plain_acquire("10");
    send_record(W, H / 2);
    play(mem, len, 2);
    dump_console(W, H, rgb10);
    g_assert_cmpint(memcmp(rgb8, rgb10, sizeof(rgb8)), !=, 0);
    frame_free(f);
}

/*
 * A frame that does not fit the mapped run, as with Flame's RGB frames read
 * as the default 4:2:2, is logged as a guest error with the lines mapped.
 */
static void test_short_frame_logged(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "qemu.log", NULL);
    g_autofree char *cmd = g_strdup_printf("-d guest_errors -D %s", path);
    g_autofree char *log = NULL;
    uint8_t mem[64] = { 0 };

    start("", cmd);
    send_record(720, 243);
    play(mem, sizeof(mem), 2);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &log, NULL, NULL));
    /* One page of 16 KiB less the start's 4 KiB is 8 rows of 1,440 bytes. */
    g_assert_nonnull(strstr(log, "output slot maps 8 of 486 lines of 8 from "
                                 "slot offset 0x1000 (starts 0x1000, 0x0)"));
    g_unlink(path);
    g_rmdir(dir);
}

/* Pixel (x, y) of the RGB frame the guest stores. */
static void rgb_at(unsigned x, unsigned y, double c[3])
{
    c[0] = (x * 7 + y * 3) & 255;
    c[1] = (x * 5 + y * 11 + 40) & 255;
    c[2] = (x * 13 + y * 2 + 90) & 255;
}

/* ITU-R BT.601, or BT.709, full-range RGB to limited-range Y, Cb, Cr. */
static void ycc(bool hd, const double c[3], double o[3])
{
    double kr = hd ? 0.2126 : 0.299, kb = hd ? 0.0722 : 0.114;
    double l = kr * c[0] + (1 - kr - kb) * c[1] + kb * c[2];

    o[0] = 16 + 219 / 255.0 * l;
    o[1] = 128 + 224 / 255.0 * 0.5 * (c[2] - l) / (1 - kb);
    o[2] = 128 + 224 / 255.0 * 0.5 * (c[0] - l) / (1 - kr);
}

/* Sample i of a Y4M frame: a byte, or 16 bits little endian. */
static int sample(const uint8_t *p, unsigned i, unsigned step)
{
    return step == 1 ? p[i] : p[2 * i] | (p[2 * i + 1] << 8);
}

/* The 1080i 59.94 record: 2200 by 1125 samples, 74.25 MHz / 1.001. */
static void send_record_1080i(void)
{
    static const uint8_t m[24] = {
        18, 0, 0xa2, 5, 0x08, 0x98, 0x07, 0x80, 0x04, 0x65, 0x02, 0x1c,
        0x02, 0x34, 0x02, 0x1c, 20, 20, 4,
    };

    send_record_bytes(m);
}

enum { R525, R625, R1080 };
/* The two starts of a bottom-up frame: none, or on its last two lines. */
enum { FORWARD, ASCENDING, DESCENDING };

/*
 * An RGB packing, a frame of rw by rh pixels: 444_8 (3 bytes a pixel,
 * 1,049,760 for 720 by 486) or 444_10 (a 32-bit word a pixel, the
 * 10_10_10_2 layout), reaches the sink as 4:2:2 Y4M of the same depth.
 * @raster picks the 1080i, 625 or 525 record. @order stores the frame as a
 * Flame run was seen to, from offset 0 with the starts on the last two lines:
 * the first on the last-but-one line and the second on the last (ASCENDING),
 * or the other way round (DESCENDING).
 * The conversion pinned here, BT.709 at 1080 lines and BT.601 below, is a
 * model choice (an approximation), not the board's.
 */
static void rgb_frame(const char *packing, unsigned depth, unsigned raster,
                      unsigned order)
{
    const bool hd = raster == R1080, pal = raster == R625;
    const bool bottom_up = order != FORWARD;
    const unsigned rw = hd ? 1920 : 720, rh = hd ? 1080 : pal ? 576 : 486;
    unsigned bpp = depth == 8 ? 3 : 4, step = depth == 8 ? 1 : 2;
    unsigned scale = depth == 8 ? 1 : 4, tol = depth == 8 ? 1 : 2;
    size_t row = rw * bpp, off = bottom_up ? 0 : 0x1000;
    unsigned pages = (off + row * rh + 0x3fff) >> 14;
    bool pooled = pal || (hd && depth == 10);
    g_autofree char *dir = NULL;
    g_autofree char *tmp_path = NULL;
    const char *path;
    uint64_t before = 0;
    g_autofree uint8_t *mem = g_malloc0(row * rh);
    g_autofree char *data = NULL;
    g_autofree char *header = g_strdup_printf(
        "YUV4MPEG2 W%u H%u F%s It A0:0 C422%s\n", rw, rh,
        pal ? "25:1" : "30000:1001", depth == 8 ? "" : "p10");
    size_t fsize = 6 + (size_t)rw * rh * 2 * step;
    const uint8_t *p;
    gsize len;

    for (unsigned y = 0; y < rh; y++) {
        uint8_t *rowp = mem + (bottom_up ? rh - 1 - y : y) * row;

        for (unsigned x = 0; x < rw; x++) {
            unsigned r = (x * 7 + y * 3) & 255;
            unsigned g = (x * 5 + y * 11 + 40) & 255;
            unsigned b = (x * 13 + y * 2 + 90) & 255;
            uint8_t *px = rowp + bpp * x;

            if (depth == 8) {
                px[0] = r;
                px[1] = g;
                px[2] = b;
            } else {
                stl_be_p(px, (r * 4 << 22) | (g * 4 << 12) | (b * 4 << 2));
            }
        }
    }
    if (raster == R525 && depth == 8) {
        g_assert_cmpuint(row * rh, ==, 1049760);
    }
    if (pooled) {
        pool_sink_acquire(pal ? POOL_SINK_625_8 : POOL_SINK_1080_10,
                          packing, &path, &before);
    } else {
        g_autofree char *cmd = NULL;
        g_autofree char *props = g_strdup_printf("out-sink=rec,x-packing=%s",
                                                 packing);

        dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
        tmp_path = g_build_filename(dir, "out.y4m", NULL);
        cmd = g_strdup_printf("-device sgi-video-file-sink,id=rec,path=%s",
                              tmp_path);
        path = tmp_path;
        start(props, cmd);
    }
    slot_host = RAM + 0x1000000;
    for (unsigned i = 0; i < pages; i++) {
        wr(MAP(0x1400 + i), MAP_VALID_ENTRY(slot_host + i * 0x4000));
    }
    if (hd) {
        send_record_1080i();
    } else if (pal) {
        send_record_625(rw, rh / 2);
        field_ns = FIELD_NS_625;
    } else {
        send_record(rw, rh / 2);
    }
    if (bottom_up) {
        wr(GIF(0x24), (order == ASCENDING ? rh - 1 : rh - 2) * row);
    }
    play_at(mem, row * rh, off,
            bottom_up ? (order == ASCENDING ? rh - 2 : rh - 1) * row : off, 2);
    sink_wait(before + 1);
    slot_host = SLOT0_HOST;
    field_ns = FIELD_NS;
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, strlen(header) + (before + 1) * fsize);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    p = (const uint8_t *)data + strlen(header) + before * fsize + 6;
    for (unsigned y = 0; y < rh; y++) {
        for (unsigned i = 0; i < rw / 2; i++) {
            double c[3], a[3], b[3];
            unsigned x = 2 * i;
            unsigned cb = rw * rh + y * rw / 2 + i;
            unsigned cr = cb + rw * rh / 2;

            rgb_at(x, y, c);
            ycc(hd, c, a);
            rgb_at(x + 1, y, c);
            ycc(hd, c, b);
            g_assert_cmpint(abs(sample(p, y * rw + x, step) -
                                (int)lround(a[0] * scale)), <=, tol);
            g_assert_cmpint(abs(sample(p, y * rw + x + 1, step) -
                                (int)lround(b[0] * scale)), <=, tol);
            g_assert_cmpint(abs(sample(p, cb, step) -
                                (int)lround((a[1] + b[1]) / 2 * scale)),
                            <=, tol);
            g_assert_cmpint(abs(sample(p, cr, step) -
                                (int)lround((a[2] + b[2]) / 2 * scale)),
                            <=, tol);
        }
    }
    if (!pooled) {
        qtest_quit(qts);
        g_unlink(tmp_path);
        g_rmdir(dir);
    }
}

static void rgb_output(const char *packing, unsigned depth)
{
    rgb_frame(packing, depth, R525, FORWARD);
}

static void test_rgb_444_8(void)
{
    rgb_output("444_8", 8);
}

static void test_rgb_444_10(void)
{
    rgb_output("444_10", 10);
}

/* Flame's HD raster: 1080i, 2200 by 1125 samples, a frame of 6.2 or 8.3 MB. */
static void test_rgb_444_8_1080(void)
{
    rgb_frame("444_8", 8, R1080, FORWARD);
}

static void test_rgb_444_10_1080(void)
{
    rgb_frame("444_10", 10, R1080, FORWARD);
}

/* The bottom-up start rule at 1080 lines, the starts 8 MB into the slot. */
static void test_rgb_444_10_1080_bottom_up(void)
{
    rgb_frame("444_10", 10, R1080, ASCENDING);
}

/*
 * Flame 9.5.1's 625 frame, 576 lines, is bottom-up with the starts the other
 * way round: the first on the last line, the second on the last-but-one.
 */
static void test_rgb_625_descending(void)
{
    rgb_frame("444_8", 8, R625, DESCENDING);
}

static void test_rgb_625_ascending(void)
{
    rgb_frame("444_8", 8, R625, ASCENDING);
}

/*
 * A 16 by 16 frame whose memory row m is flat grey 16 + 8 * m, starts at its
 * last-but-one line (or, with @desc, its last line) and a second start
 * @start2_adj bytes past the other of the last two lines. Returns the Y of
 * video lines 0 and 1 from the sink. Flat rows cannot tell a flip of the
 * frame from a per-field upward read.
 */
static void starts_frame(const char *packing, bool rgb, bool desc,
                         int start2_adj, uint8_t y[2])
{
    enum { BW = 16, BH = 16 };
    bool ten = !strcmp(packing, "444_10");
    unsigned row = ten ? BW * 4 : rgb ? BW * 3 : BW * 2;
    const char *path;
    uint64_t before;
    g_autofree uint8_t *mem = g_malloc(row * BH);
    g_autofree char *data = NULL;
    const char *header = ten ? "YUV4MPEG2 W16 H16 F30000:1001 It A0:0 C422p10\n"
                             : "YUV4MPEG2 W16 H16 F30000:1001 It A0:0 C422\n";
    unsigned step = ten ? 2 : 1;
    size_t fsize = 6 + (size_t)BW * BH * 2 * step;
    const uint8_t *p;
    gsize len;

    for (unsigned m = 0; m < BH; m++) {
        uint32_t g = (16 + 8 * m) * 4;

        for (unsigned i = 0; i < row; i += ten ? 4 : 1) {
            if (ten) {
                stl_be_p(mem + m * row + i, (g << 22) | (g << 12) | (g << 2));
            } else {
                mem[m * row + i] = rgb || i % 2 ? 16 + 8 * m : 128;
            }
        }
    }
    pool_sink_acquire(ten ? POOL_SINK_16_10 : POOL_SINK_16_8, packing,
                      &path, &before);
    send_record(BW, BH / 2);
    wr(GIF(0x24), (desc ? BH - 2 : BH - 1) * row + start2_adj);
    play_at(mem, row * BH, 0, (desc ? BH - 1 : BH - 2) * row, 2);
    sink_wait(before + 1);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, strlen(header) + (before + 1) * fsize);
    p = (const uint8_t *)data + strlen(header) + before * fsize + 6;
    y[0] = sample(p, 0, step) / (ten ? 4 : 1);
    y[1] = sample(p, BW, step) / (ten ? 4 : 1);
}

static int grey_y(unsigned g)
{
    double c[3] = { g, g, g }, o[3];

    ycc(false, c, o);
    return channel(o[0]);
}

/*
 * Flame's 444_8 frame is bottom-up: the two starts are its last two lines.
 * The model reads it as a vertical flip, an approximation; the other starts
 * and the 4:2:2 packing read forward.
 */
static void test_rgb_bottom_up(void)
{
    uint8_t y[2];

    starts_frame("444_8", true, false, 0, y);
    g_assert_cmpint(abs(y[0] - grey_y(16 + 8 * 15)), <=, 1);
    g_assert_cmpint(abs(y[1] - grey_y(16 + 8 * 14)), <=, 1);
}

static void test_rgb_10_bottom_up(void)
{
    uint8_t y[2];

    starts_frame("444_10", true, false, 0, y);
    g_assert_cmpint(abs(y[0] - grey_y(16 + 8 * 15)), <=, 1);
    g_assert_cmpint(abs(y[1] - grey_y(16 + 8 * 14)), <=, 1);
}

static void test_no_flip_other_second_start(void)
{
    uint8_t y[2];

    starts_frame("444_8", true, false, 48, y);
    g_assert_cmpint(abs(y[0] - grey_y(16 + 8 * 14)), <=, 1);
    g_assert_cmpint(abs(y[1] - grey_y(16 + 8 * 15)), <=, 1);
}

/*
 * A first start on the last line flips only with the second one row earlier;
 * any other second reads forward, with unwritten (black) memory after it.
 */
static void test_no_flip_descending_other_second_start(void)
{
    uint8_t y[2];

    starts_frame("444_8", true, true, 48, y);
    g_assert_cmpint(abs(y[0] - grey_y(16 + 8 * 15)), <=, 1);
    g_assert_cmpint(abs(y[1] - grey_y(0)), <=, 1);
}

static void test_no_flip_422(void)
{
    uint8_t y[2];

    starts_frame("8", false, false, 0, y);
    g_assert_cmpint(y[0], ==, 16 + 8 * 14);
    g_assert_cmpint(y[1], ==, 16 + 8 * 15);
}

/*
 * Flame applies a new video configuration by closing the path and opening it
 * again with the new raster and packing. A slot aborted by the close reports
 * aborted and completes nothing afterwards; the next stream's frame has the
 * new raster in the new packing and the field counter restarts.
 */
static void test_reopen_new_config(void)
{
    enum { NW = 32, NH = 16 };
    const char *header = "YUV4MPEG2 W32 H16 F30000:1001 It A0:0 C422p10\n";
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s", path);
    uint8_t mem[NW * NH * 4] = { 0 };
    g_autofree char *data = NULL;
    const uint8_t *p;
    uint32_t grey = 100 * 4;
    gsize len;

    start("out-sink=rec,x-packing=8", cmd);
    send_record(16, 8);
    /* Stream one: arm slot 1, then close before a field has run. */
    wr(RING_RESET_OUT, 0);
    ring_idx[0] = 0;
    wr(START_OUT, 0x1000);
    wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(ring_pop(0) & F_PARITY, ==, F_PARITY);
    wr(CTL_OUT, 0xea040 | 0x10000 | 0x10);
    g_assert_cmphex(ring_pop(0) & (F_VALID | 0x2000), ==, F_VALID | 0x2000);
    for (unsigned i = 0; i < 4; i++) {
        qtest_clock_step(qts, FIELD_NS);
    }
    g_assert_cmphex(ring_pop(0) & F_VALID, ==, 0);
    g_assert_cmpuint(sink_get("frames"), ==, 0);

    /* Stream two: another raster and packing, the pipe reset first. */
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-packing','value':'444_10'}}", PATH);
    send_record(NW, NH / 2);
    wr(GIF(0x7c), 0);
    for (unsigned i = 0; i < NW * NH; i++) {
        stl_be_p(mem + 4 * i, (grey << 22) | (grey << 12) | (grey << 2));
    }
    /* One field ran before the close, so only the reset gives parity 1. */
    qtest_memwrite(qts, slot_host + 0x1000, mem, sizeof(mem));
    wr(RING_RESET_OUT, 0);
    ring_idx[0] = 0;
    wr(START_OUT, 0x1000);
    wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(ring_pop(0) & (F_FIELD | F_PARITY), ==, F_FIELD | F_PARITY);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(ring_pop(0) & (F_FIELD | F_PARITY), ==, F_FIELD);
    sink_wait(1);
    g_assert_cmpuint(sink_get("frames"), ==, 1);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, strlen(header) + 6 + NW * NH * 2 * 2);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    p = (const uint8_t *)data + strlen(header) + 6;
    g_assert_cmpint(abs(sample(p, 0, 2) / 4 - grey_y(100)), <=, 1);
    g_assert_cmpint(abs(sample(p, NW * NH - 1, 2) / 4 - grey_y(100)), <=, 1);
    qtest_quit(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * Flame also changes the sync: the path is closed, and reopened under 1080i
 * 25 with 10-bit RGB after a 525 stream began. The new record sets the field
 * period (20 ms, not the 525's 16.68 ms) and the 1080 frame is what the sink
 * gets.
 */
static void test_reopen_new_sync(void)
{
    enum { HW = 1920, HH = 1080 };
    static const uint8_t m1080i25[24] = {
        18, 0, 0xa2, 5, 0x0a, 0x50, 0x07, 0x80, 0x04, 0x65, 0x02, 0x1c,
        0x02, 0x34, 0x02, 0x1c, 20, 20, 5,
    };
    const char *header = "YUV4MPEG2 W1920 H1080 F25:1 It A0:0 C422p10\n";
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s", path);
    g_autofree uint8_t *mem = g_malloc(HW * HH * 4);
    g_autofree char *data = NULL;
    uint32_t grey = 100 * 4;
    unsigned pages = (0x1000 + HW * HH * 4 + 0x3fff) >> 14;
    const uint8_t *p;
    gsize len;

    start("out-sink=rec,x-packing=444_8", cmd);
    send_record(720, 243);
    wr(RING_RESET_OUT, 0);
    ring_idx[0] = 0;
    wr(START_OUT, 0x1000);
    wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(ring_pop(0) & F_PARITY, ==, F_PARITY);
    wr(CTL_OUT, 0xea040 | 0x10000 | 0x10);
    g_assert_cmphex(ring_pop(0) & (F_VALID | 0x2000), ==, F_VALID | 0x2000);

    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'x-packing','value':'444_10'}}", PATH);
    send_record_bytes(m1080i25);
    wr(GIF(0x7c), 0);
    for (unsigned i = 0; i < HW * HH; i++) {
        stl_be_p(mem + 4 * i, (grey << 22) | (grey << 12) | (grey << 2));
    }
    slot_host = RAM + 0x1000000;
    for (unsigned i = 0; i < pages; i++) {
        wr(MAP(0x1400 + i), MAP_VALID_ENTRY(slot_host + i * 0x4000));
    }
    qtest_bufwrite(qts, slot_host + 0x1000, mem, HW * HH * 4);
    wr(RING_RESET_OUT, 0);
    ring_idx[0] = 0;
    wr(START_OUT, 0x1000);
    wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(ring_pop(0) & F_VALID, ==, 0);
    qtest_clock_step(qts, 20000000 - FIELD_NS);
    g_assert_cmphex(ring_pop(0) & (F_VALID | F_FIELD | F_PARITY), ==,
                    F_VALID | F_FIELD | F_PARITY);
    qtest_clock_step(qts, 20000000);
    g_assert_cmphex(ring_pop(0) & (F_VALID | F_FIELD | F_DONE(1)), ==,
                    F_VALID | F_FIELD | F_DONE(1));
    sink_wait(1);
    slot_host = SLOT0_HOST;
    g_assert_cmpuint(sink_get("frames"), ==, 1);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, strlen(header) + 6 + HW * HH * 2 * 2);
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    p = (const uint8_t *)data + strlen(header) + 6;
    g_assert_cmpint(abs(sample(p, 0, 2) / 4 - grey_y(100)), <=, 1);
    g_assert_cmpint(abs(sample(p, HW * HH - 1, 2) / 4 - grey_y(100)), <=, 1);
    qtest_quit(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * A sink writes exactly the frames sent, in order: 100 distinct frames,
 * one file, one checksum.
 */
static void test_sink_exact_frames(void)
{
    enum { FRAMES = 100 };
    const char *path;
    uint64_t before, dropped_before;
    g_autofree char *want = NULL, *got = NULL, *idx = NULL, *data = NULL;
    GString *hdr = NULL, *frames = g_string_new(NULL);
    size_t fsize = 6 + W * H * 2;
    gsize len = 0;

    pool_sink_acquire(POOL_SINK_16_8, "8", &path, &before);
    dropped_before = sink_get("dropped");
    send_record(W, H / 2);
    for (unsigned n = 0; n < FRAMES; n++) {
        Frame *f = frame_new(W, H, 8, n);
        g_autofree uint8_t *mem = NULL;
        size_t mlen;

        if (!hdr) {
            hdr = y4m_header(f);
        }
        mem = frame_pack(f, P8, &mlen);
        play(mem, mlen, 2);
        y4m_frame(frames, f);
        frame_free(f);
        sink_wait(before + n + 1);
    }
    g_assert_cmpuint(sink_get("frames"), ==, before + FRAMES);
    g_assert_cmpuint(sink_get("dropped"), ==, dropped_before);
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    g_assert_cmpuint(len, ==, hdr->len + (before + FRAMES) * fsize);
    g_assert_cmpmem(data, hdr->len, hdr->str, hdr->len);
    want = string_sha(frames);
    got = g_compute_checksum_for_data(G_CHECKSUM_SHA256,
        (const guchar *)data + hdr->len + before * fsize, FRAMES * fsize);
    g_assert_cmpstr(got, ==, want);
    /* The default records every frame in full and makes no index. */
    idx = g_strdup_printf("%s.idx", path);
    g_assert_false(g_file_test(idx, G_FILE_TEST_EXISTS));
    g_string_free(hdr, true);
    g_string_free(frames, true);
}

/*
 * repeat=index: a frame equal to the last full one is not written again, and
 * the index still has a line for every frame: number, virtual time, W or R.
 */
static void test_sink_repeat_index(void)
{
    static const char kind[] = "WRWRRWR";
    static const unsigned pic[] = { 0, 0, 1, 1, 1, 0, 0 };
    enum { FRAMES = sizeof(pic) / sizeof(pic[0]) };
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *idx = g_strdup_printf("%s.idx", path);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s,repeat=index", path);
    g_autofree char *want = NULL, *got = NULL, *text = NULL;
    g_auto(GStrv) lines = NULL;
    GString *file = NULL;
    uint64_t last_ns = 0;

    start("out-sink=rec", cmd);
    send_record(W, H / 2);
    for (unsigned n = 0; n < FRAMES; n++) {
        Frame *f = frame_new(W, H, 8, pic[n]);
        g_autofree uint8_t *mem = NULL;
        size_t len;

        if (!file) {
            file = y4m_header(f);
        }
        mem = frame_pack(f, P8, &len);
        play(mem, len, 2);
        if (kind[n] == 'W') {
            y4m_frame(file, f);
        }
        frame_free(f);
    }
    sink_wait(FRAMES);
    g_assert_cmpuint(sink_get("frames"), ==, FRAMES);
    g_assert_cmpuint(sink_get("repeated"), ==, 4);
    g_assert_cmpuint(sink_get("dropped"), ==, 0);
    want = string_sha(file);
    got = file_sha(path);
    g_assert_cmpstr(got, ==, want);

    g_assert_true(g_file_get_contents(idx, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", 0);
    g_assert_cmpuint(g_strv_length(lines), ==, FRAMES + 1);
    g_assert_cmpstr(lines[FRAMES], ==, "");
    for (unsigned n = 0; n < FRAMES; n++) {
        uint64_t seq, ns;
        char k;

        g_assert_cmpint(sscanf(lines[n], "%" SCNu64 " %" SCNu64 " %c",
                               &seq, &ns, &k), ==, 3);
        g_assert_cmpuint(seq, ==, n);
        g_assert_cmpint(k, ==, kind[n]);
        if (n) {
            g_assert_cmpuint(ns - last_ns, ==, 2 * FIELD_NS);
        }
        last_ns = ns;
    }
    qtest_quit(qts);
    g_string_free(file, true);
    g_unlink(path);
    g_unlink(idx);
    g_rmdir(dir);
}

/* In index mode a frame of another format is dropped, its number skipped. */
static void test_sink_repeat_format_change(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *idx = g_strdup_printf("%s.idx", path);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s,repeat=index", path);
    Frame *a = frame_new(W, H, 8, 1), *b = frame_new(32, H, 8, 2);
    g_autofree uint8_t *ma = NULL, *mb = NULL;
    g_autofree char *want = NULL, *got = NULL, *text = NULL;
    GString *file = y4m_header(a);
    size_t la, lb;

    start("out-sink=rec", cmd);
    send_record(W, H / 2);
    ma = frame_pack(a, P8, &la);
    play(ma, la, 2);
    play(ma, la, 2);
    send_record(32, H / 2);
    mb = frame_pack(b, P8, &lb);
    play(mb, lb, 2);
    for (int i = 0; i < 50000 && sink_get("written") + sink_get("dropped") < 3;
         i++) {
        g_usleep(200);
    }
    g_assert_cmpuint(sink_get("frames"), ==, 3);
    g_assert_cmpuint(sink_get("written"), ==, 2);
    g_assert_cmpuint(sink_get("repeated"), ==, 1);
    g_assert_cmpuint(sink_get("dropped"), ==, 1);
    y4m_frame(file, a);
    want = string_sha(file);
    got = file_sha(path);
    g_assert_cmpstr(got, ==, want);
    g_assert_true(g_file_get_contents(idx, &text, NULL, NULL));
    g_assert_true(g_regex_match_simple("^0 \\d+ W\\n1 \\d+ R\\n$", text,
                                       0, 0));
    qtest_quit(qts);
    g_string_free(file, true);
    frame_free(a);
    frame_free(b);
    g_unlink(path);
    g_unlink(idx);
    g_rmdir(dir);
}

/* A failing index stops being used; the Y4M still gets every frame in full. */
static void test_sink_index_failure(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *idx = g_strdup_printf("%s.idx", path);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s,repeat=index", path);
    Frame *f = frame_new(W, H, 8, 1);
    g_autofree uint8_t *mem = NULL;
    g_autofree char *want = NULL, *got = NULL;
    GString *file = y4m_header(f);
    size_t len;

    g_assert_cmpint(symlink("/dev/full", idx), ==, 0);
    start("out-sink=rec", cmd);
    send_record(W, H / 2);
    mem = frame_pack(f, P8, &len);
    for (unsigned n = 0; n < 3; n++) {
        play(mem, len, 2);
        y4m_frame(file, f);
    }
    sink_wait(3);
    g_assert_cmpuint(sink_get("dropped"), ==, 0);
    g_assert_cmpuint(sink_get("repeated"), ==, 0);
    want = string_sha(file);
    got = file_sha(path);
    g_assert_cmpstr(got, ==, want);
    qtest_quit(qts);
    g_string_free(file, true);
    frame_free(f);
    g_unlink(path);
    g_unlink(idx);
    g_rmdir(dir);
}

/*
 * A writer that cannot keep up costs frames, not time: a FIFO nobody
 * reads blocks the writer, the queue fills and further frames are counted
 * as dropped. Every frame is either written or dropped once it drains.
 */
static void test_sink_drops_when_behind(void)
{
    enum { FRAMES = 40, WIDE = 64 };
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.fifo", NULL);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s", path);
    char drain[8192 + 64];
    int rfd;

    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    /* A reader open lets QEMU's open succeed; it reads nothing yet. */
    rfd = open(path, O_RDONLY | O_NONBLOCK);
    g_assert_cmpint(rfd, >=, 0);
    start("out-sink=rec", cmd);
    send_record(WIDE, WIDE / 2);
    for (unsigned n = 0; n < FRAMES; n++) {
        Frame *f = frame_new(WIDE, WIDE, 8, n);
        g_autofree uint8_t *mem = NULL;
        size_t len;

        mem = frame_pack(f, P8, &len);
        play(mem, len, 2);
        frame_free(f);
    }
    g_assert_cmpuint(sink_get("frames"), ==, FRAMES);
    g_assert_cmpuint(sink_get("dropped"), >, 0);
    /* The reader drains; the rest of the queue is written. */
    for (int i = 0; i < 40000 &&
         sink_get("written") + sink_get("dropped") < FRAMES; i++) {
        if (read(rfd, drain, sizeof(drain)) <= 0) {
            g_usleep(200);
        }
    }
    g_assert_cmpuint(sink_get("written") + sink_get("dropped"), ==, FRAMES);
    qtest_quit(qts);
    close(rfd);
    g_unlink(path);
    g_rmdir(dir);
}

/* A frame whose raster differs from the file's header is dropped, counted. */
static void test_sink_format_change(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s", path);
    Frame *a = frame_new(W, H, 8, 1), *b = frame_new(32, H, 8, 2);
    g_autofree uint8_t *ma = NULL, *mb = NULL;
    g_autofree char *want = NULL, *got = NULL;
    GString *file = y4m_header(a);
    size_t la, lb;

    start("out-sink=rec", cmd);
    send_record(W, H / 2);
    ma = frame_pack(a, P8, &la);
    play(ma, la, 2);
    send_record(32, H / 2);
    mb = frame_pack(b, P8, &lb);
    play(mb, lb, 2);
    for (int i = 0; i < 50000 && sink_get("written") + sink_get("dropped") < 2;
         i++) {
        g_usleep(200);
    }
    g_assert_cmpuint(sink_get("frames"), ==, 2);
    g_assert_cmpuint(sink_get("written"), ==, 1);
    g_assert_cmpuint(sink_get("dropped"), ==, 1);
    y4m_frame(file, a);
    want = string_sha(file);
    got = file_sha(path);
    g_assert_cmpstr(got, ==, want);
    qtest_quit(qts);
    g_string_free(file, true);
    frame_free(a);
    frame_free(b);
    g_unlink(path);
    g_rmdir(dir);
}

/* A file that cannot be written costs the frames, counted, never silently. */
static void test_sink_write_failure(void)
{
    Frame *f = frame_new(W, H, 8, 1);
    g_autofree uint8_t *mem = NULL;
    size_t len;

    start("out-sink=rec", "-device sgi-video-file-sink,id=rec,path=/dev/full");
    send_record(W, H / 2);
    mem = frame_pack(f, P8, &len);
    play(mem, len, 2);
    play(mem, len, 2);
    for (int i = 0; i < 50000 && sink_get("dropped") < 2; i++) {
        g_usleep(200);
    }
    g_assert_cmpuint(sink_get("written"), ==, 0);
    g_assert_cmpuint(sink_get("dropped"), ==, 2);
    qtest_quit(qts);
    frame_free(f);
}

/*
 * In lockstep the board waits for a writer that cannot keep up, but only for
 * a bounded time, so a stuck consumer cannot hang the machine.
 */
static void test_sink_lockstep_stuck(void)
{
    enum { FRAMES = 26, WIDE = 64 };
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "out.fifo", NULL);
    g_autofree char *cmd = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s,lockstep=on,"
        "x-lockstep-timeout-ms=100", path);
    int rfd;

    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    rfd = open(path, O_RDONLY | O_NONBLOCK);
    g_assert_cmpint(rfd, >=, 0);
    start("out-sink=rec", cmd);
    send_record(WIDE, WIDE / 2);
    for (unsigned n = 0; n < FRAMES; n++) {
        Frame *f = frame_new(WIDE, WIDE, 8, n);
        g_autofree uint8_t *mem = NULL;
        size_t len;

        mem = frame_pack(f, P8, &len);
        play(mem, len, 2);
        frame_free(f);
    }
    g_assert_cmpuint(sink_get("frames"), ==, FRAMES);
    g_assert_cmpuint(sink_get("dropped"), >, 0);
    qtest_quit(qts);
    close(rfd);
    g_unlink(path);
    g_rmdir(dir);
}

/* qom-tests reads timecode-now on a source that has no rate yet. */
static void test_source_bare_timecode_now(void)
{
    QTestState *bare = qtest_init("-machine none");

    qtest_qom_tests(bare);
    qtest_quit(bare);
}

/* No timing record from the VBOB, no raster: nothing is played out. */
static void test_no_timing_no_frame(void)
{
    const char *path;
    uint64_t before;
    uint8_t mem[64] = { 0 };

    pool_sink_acquire(POOL_SINK_16_8, "8", &path, &before);
    /* Without a record a buffer is one field. */
    play(mem, sizeof(mem), 1);
    g_assert_cmpuint(sink_get("frames"), ==, before);
}

/* ---- The file source ---- */

enum { SD_W = 720, SD_H = 486, SD_PAGES = 43 };

/* Map SD_PAGES pages from a slot's board address to a run of host pages. */
static void map_run(uint32_t board, uint64_t host)
{
    for (unsigned i = 0; i < SD_PAGES; i++) {
        wr(MAP((board >> 14) + i), MAP_VALID_ENTRY(host + i * 0x4000ULL));
    }
}

/* Input slot 1 and output slot 1, both at offset 0, one SD frame each. */
static void map_sd(void)
{
    map_run(0x1000000, IN_HOST);
    map_run(0x5000000, OUT_HOST);
}

/* Arm input slot 1 (the first time, start and ring too) and run its frame. */
static void capture(bool first)
{
    if (first) {
        wr(RING_RESET_IN, 0);
        ring_idx[1] = 0;
        wr(START_IN, 0);
    }
    wr(CTL_IN, (1u << 1) | 0xa040 | 0x10000);
    qtest_clock_step(qts, field_ns);
    qtest_clock_step(qts, field_ns);
}

static uint8_t *guest_read(uint64_t host, size_t len)
{
    uint8_t *b = g_malloc(len);

    qtest_bufread(qts, host, b, len);
    return b;
}

static uint64_t prop_get(const char *path, const char *prop)
{
    QDict *r = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                         "{'path':%s,'property':%s}}", path, prop);
    uint64_t v = qdict_get_int(r, "return");

    qobject_unref(r);
    return v;
}

/*
 * Wait for the reader thread to queue n frames, so a realtime run starts
 * from a source that is ahead and its first capture is not a race.
 */
static void wait_queued(unsigned n)
{
    for (int i = 0; i < 40000 &&
         prop_get("/machine/peripheral/src", "queued") != n; i++) {
        g_usleep(200);
    }
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "queued"), ==, n);
}

static char *src_timecode(void)
{
    QDict *r = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                         "{'path':'/machine/peripheral/src',"
                         "'property':'timecode-now'}}");
    char *tc = g_strdup(qdict_get_str(r, "return"));

    qobject_unref(r);
    return tc;
}

/* A Y4M file of n SD 8-bit frames, the first starting at seed. */
static void write_clip(const char *path, unsigned n, unsigned seed)
{
    Frame *f0 = frame_new(SD_W, SD_H, 8, seed);
    GString *file = y4m_header(f0);

    for (unsigned i = 0; i < n; i++) {
        Frame *f = frame_new(SD_W, SD_H, 8, seed + i);

        y4m_frame(file, f);
        frame_free(f);
    }
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    g_string_free(file, true);
    frame_free(f0);
}

static void start_source(const char *path, const char *extra,
                         const char *dm2_extra, const char *machine_extra)
{
    /* The timecode's ';' would end a shell command. */
    g_autofree char *spec = g_strdup_printf(
        "sgi-video-file-source,id=src,path=%s%s", path, extra);
    g_autofree char *quoted = g_shell_quote(spec);
    g_autofree char *dev = g_strdup_printf("-device %s", quoted);
    g_autofree char *props = g_strdup_printf("in-source=src%s", dm2_extra);
    g_autofree char *all = g_strdup_printf("%s %s", dev, machine_extra);

    start(props, all);
    map_sd();
}

static void write_clip_sd3(const char *path)
{
    write_clip(path, 3, 5);
}

static void pool_src_acquire(unsigned id, const char *packing,
                             void (*write_fn)(const char *))
{
    VideoPool *vp = &video_pool[id];

    if (!vp->qts) {
        g_autofree char *dm2_extra = packing ?
            g_strdup_printf(",x-packing=%s", packing) : g_strdup("");

        vp->dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
        vp->path = g_build_filename(vp->dir, "in.y4m", NULL);
        write_fn(vp->path);
        start_source(vp->path, "", dm2_extra, "");
        vp->qts = qts;
    } else {
        pool_reset(vp, packing);
        map_sd();
    }
}

/*
 * A file's frames arrive in the armed input buffer, in order and byte for
 * byte in the packing. (The VBOB's view of the file is in source-timing.)
 */
static void test_source_pattern(void)
{
    enum { FRAMES = 3 };

    pool_src_acquire(POOL_SRC_SD3, "8", write_clip_sd3);
    wait_queued(FRAMES);
    for (unsigned n = 0; n < FRAMES; n++) {
        Frame *f = frame_new(SD_W, SD_H, 8, 5 + n);
        g_autofree uint8_t *want = NULL, *got = NULL;
        size_t len;

        capture(n == 0);
        want = frame_pack(f, P8, &len);
        got = guest_read(IN_HOST, len);
        g_assert_cmpmem(got, len, want, len);
        g_assert_cmphex(ring_pop(1) & F_DONE(1), ==, 0);
        g_assert_cmphex(ring_pop(1) & F_DONE(1), ==, F_DONE(1));
        frame_free(f);
    }
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, FRAMES);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "repeated"), ==, 0);
}

/*
 * Flame recreates only the output paths when the output filter, edge
 * enhancement or transfer mode changes. Closing and resetting the output pipe
 * must leave the input pipe's armed slot and field counter alone: the slot
 * completes on schedule with the source's next frame.
 */
static void test_output_close_leaves_input(void)
{
    enum { FRAMES = 3 };
    Frame *f = frame_new(SD_W, SD_H, 8, 6);
    g_autofree uint8_t *want = NULL, *got = NULL;
    size_t len;
    uint32_t e;

    pool_src_acquire(POOL_SRC_SD3, "8", write_clip_sd3);
    wait_queued(FRAMES);
    send_record(16, 8);
    /* Frame 0 completes; frame 1's slot is armed and one field has run. */
    capture(true);
    ring_pop(1);
    ring_pop(1);
    wr(CTL_IN, (1u << 1) | 0xa040 | 0x10000);
    qtest_clock_step(qts, FIELD_NS);
    g_assert_cmphex(ring_pop(1) & F_FIELD, ==, F_FIELD);
    /* The output path closes with a slot armed, and its pipe is reset. */
    wr(RING_RESET_OUT, 0);
    ring_idx[0] = 0;
    wr(START_OUT, 0x1000);
    wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
    wr(CTL_OUT, 0xea040 | 0x10000 | 0x10);
    wr(GIF(0x7c), 0);
    g_assert_cmphex(qtest_readl(qts, BOARD + CTL_IN) & 2, ==, 2);
    /* The input slot completes on its second field, with no new parity. */
    qtest_clock_step(qts, FIELD_NS);
    e = ring_pop(1);
    g_assert_cmphex(e & (F_DONE(1) | F_PARITY), ==, F_DONE(1));
    want = frame_pack(f, P8, &len);
    got = guest_read(IN_HOST, len);
    g_assert_cmpmem(got, len, want, len);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 2);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "repeated"), ==, 0);
    frame_free(f);
}

static void write_rgb_flat_sd(const char *path)
{
    Frame *f = frame_new(SD_W, SD_H, 8, 0);
    GString *file = y4m_header(f);

    for (unsigned i = 0; i < SD_W * SD_H; i++) {
        f->y[i] = 126;
    }
    for (unsigned i = 0; i < SD_W * SD_H / 2; i++) {
        f->cb[i] = 90;
        f->cr[i] = 190;
    }
    y4m_frame(file, f);
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    g_string_free(file, true);
    frame_free(f);
}

/*
 * The input pipe in an RGB packing: a flat frame of one 4:2:2 colour arrives
 * as RGB pixels, from limited-range BT.601 or above 720 pixels BT.709, in the
 * packing's depth. That conversion is the model's choice (an approximation),
 * the inverse of the output rule.
 */
static void source_rgb(const char *packing, unsigned depth, unsigned w,
                       unsigned h)
{
    unsigned bpp = depth == 8 ? 3 : 4, scale = depth == 8 ? 1 : 4;
    unsigned pages = (w * h * bpp + 0x3fff) >> 14;
    bool pooled = w == SD_W && h == SD_H;
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree uint8_t *got = NULL;
    double kr = w > 720 ? 0.2126 : 0.299, kb = w > 720 ? 0.0722 : 0.114;
    double l, du, dv, want[3];
    int want_c[3];

    if (pooled) {
        pool_src_acquire(POOL_SRC_RGB_FLAT, packing, write_rgb_flat_sd);
    } else {
        g_autofree char *dm2 = g_strdup_printf(",x-packing=%s", packing);
        Frame *f = frame_new(w, h, 8, 0);
        GString *file = y4m_header(f);

        dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
        path = g_build_filename(dir, "in.y4m", NULL);
        for (unsigned i = 0; i < w * h; i++) {
            f->y[i] = 126;
        }
        for (unsigned i = 0; i < w * h / 2; i++) {
            f->cb[i] = 90;
            f->cr[i] = 190;
        }
        y4m_frame(file, f);
        g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
        start_source(path, "", dm2, "");
        g_string_free(file, true);
        frame_free(f);
    }
    wait_queued(1);
    for (unsigned i = 0; i < pages; i++) {
        wr(MAP(0x1000000 / 0x4000 + i),
           MAP_VALID_ENTRY(IN_HOST + i * 0x4000ULL));
    }
    capture(true);
    got = guest_read(IN_HOST, w * h * bpp);
    l = 255.0 / 219 * (126 - 16);
    du = 255.0 / 224 * 2 * (1 - kb) * (90 - 128);
    dv = 255.0 / 224 * 2 * (1 - kr) * (190 - 128);
    want[0] = l + dv;
    want[1] = l - (kb * du + kr * dv) / (1 - kr - kb);
    want[2] = l + du;
    for (int k = 0; k < 3; k++) {
        want_c[k] = channel(want[k]) * (int)scale;
    }
    for (unsigned i = 0; i < w * h; i++) {
        if (depth == 8) {
            for (int k = 0; k < 3; k++) {
                g_assert_cmpint(abs((int)got[3 * i + k] - want_c[k]), <=,
                                2 * scale);
            }
        } else {
            uint32_t word = ldl_be_p(got + 4 * i);

            /* The alpha bits are clear. */
            g_assert_cmpuint(word & 3, ==, 0);
            for (int k = 0; k < 3; k++) {
                int v = (word >> (22 - 10 * k)) & 0x3ff;

                g_assert_cmpint(abs(v - want_c[k]), <=, 2 * scale);
            }
        }
    }
    if (!pooled) {
        qtest_quit(qts);
        g_unlink(path);
        g_rmdir(dir);
    }
}

static void test_source_rgb_444_8(void)
{
    source_rgb("444_8", 8, SD_W, SD_H);
}

static void test_source_rgb_444_10(void)
{
    source_rgb("444_10", 10, SD_W, SD_H);
}

static void write_rgb_stripe(const char *path, bool pal)
{
    unsigned w = SD_W, h = pal ? 576 : SD_H;
    Frame *f = frame_new(w, h, 8, 0);
    GString *file;

    f->rate = pal ? "25:1" : NULL;
    file = y4m_header(f);
    for (unsigned i = 0; i < w * h; i++) {
        f->y[i] = 20 + i / w % 200;
    }
    for (unsigned i = 0; i < w * h / 2; i++) {
        f->cb[i] = f->cr[i] = 128;
    }
    y4m_frame(file, f);
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    g_string_free(file, true);
    frame_free(f);
}

static void write_rgb_stripe_525(const char *path)
{
    write_rgb_stripe(path, false);
}

static void write_rgb_stripe_625(const char *path)
{
    write_rgb_stripe(path, true);
}

/*
 * Flame's RGB capture buffer is bottom-up like its playout: the starts are the
 * buffer's last two lines, and the frame lands from offset 0 with its first
 * line last. Each picture row has its own grey, so a flip or a frame cut short
 * at the start line shows.
 */
static void source_rgb_bottom_up(const char *packing, unsigned depth,
                                 unsigned raster, unsigned order)
{
    const bool pal = raster == R625;
    const unsigned w = SD_W, h = pal ? 576 : SD_H, bpp = depth == 8 ? 3 : 4;
    const unsigned pages = (w * h * bpp + 0x3fff) >> 14;
    const unsigned scale = depth == 8 ? 1 : 4;
    const size_t row = w * bpp;
    g_autofree uint8_t *got = NULL;
    int want_row[200];

    pool_src_acquire(pal ? POOL_SRC_RGB_STRIPE_625 : POOL_SRC_RGB_STRIPE_525,
                     packing,
                     pal ? write_rgb_stripe_625 : write_rgb_stripe_525);
    wait_queued(1);
    for (unsigned i = 0; i < pages; i++) {
        wr(MAP(0x1000000 / 0x4000 + i),
           MAP_VALID_ENTRY(IN_HOST + i * 0x4000ULL));
    }
    wr(RING_RESET_IN, 0);
    ring_idx[1] = 0;
    wr(START_IN, (order == ASCENDING ? h - 2 : h - 1) * row);
    wr(GIF(0x4c), (order == ASCENDING ? h - 1 : h - 2) * row);
    field_ns = pal ? FIELD_NS_625 : FIELD_NS;
    capture(false);
    field_ns = FIELD_NS;
    got = guest_read(IN_HOST, row * h);
    for (unsigned m = 0; m < 200; m++) {
        want_row[m] = channel(255.0 / 219 * (20 + (int)m - 16)) * (int)scale;
    }
    for (unsigned r = 0; r < h; r++) {
        int want = want_row[(h - 1 - r) % 200];

        for (unsigned x = 0; x < w; x++) {
            if (depth == 8) {
                for (int k = 0; k < 3; k++) {
                    g_assert_cmpint(abs((int)got[r * row + 3 * x + k] - want),
                                    <=, 2 * scale);
                }
            } else {
                uint32_t word = ldl_be_p(got + r * row + 4 * x);

                g_assert_cmpuint(word & 3, ==, 0);
                for (int k = 0; k < 3; k++) {
                    int v = (word >> (22 - 10 * k)) & 0x3ff;

                    g_assert_cmpint(abs(v - want), <=, 2 * scale);
                }
            }
        }
    }
}

static void test_source_rgb_bottom_up(void)
{
    source_rgb_bottom_up("444_8", 8, R525, ASCENDING);
}

static void test_source_rgb_10_bottom_up(void)
{
    source_rgb_bottom_up("444_10", 10, R525, ASCENDING);
}

static void test_source_rgb_625_descending(void)
{
    source_rgb_bottom_up("444_8", 8, R625, DESCENDING);
}

static void test_source_rgb_625_ascending(void)
{
    source_rgb_bottom_up("444_8", 8, R625, ASCENDING);
}

/* A 1080i source: the RGB word of a 1920 by 1080 frame, 8.3 MB, in the slot. */
static void test_source_rgb_444_10_1080(void)
{
    source_rgb("444_10", 10, 1920, 1080);
}

/*
 * In lockstep, a source into the input and the same buffers played out to a
 * sink write the input file back: the output Y4M equals the input. (Lockstep
 * follows -icount by default, which a qtest cannot combine with its clock.)
 */
static void test_source_to_sink_lockstep(void)
{
    enum { FRAMES = 12 };
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree char *out = g_build_filename(dir, "out.y4m", NULL);
    g_autofree char *sink = g_strdup_printf(
        "-device sgi-video-file-sink,id=rec,path=%s,lockstep=on", out);
    g_autofree char *want = NULL, *got = NULL;

    write_clip(path, FRAMES, 9);
    start_source(path, ",lockstep=on", ",out-sink=rec", sink);
    send_record(SD_W, SD_H / 2);
    for (unsigned n = 0; n < FRAMES; n++) {
        g_autofree uint8_t *buf = NULL;
        size_t bytes = SD_W * SD_H * 2;

        capture(n == 0);
        buf = guest_read(IN_HOST, bytes);
        qtest_bufwrite(qts, OUT_HOST, buf, bytes);
        wr(RING_RESET_OUT, 0);
        ring_idx[0] = 0;
        wr(START_OUT, 0);
        wr(CTL_OUT, (1u << 1) | 0xea040 | 0x10000);
        qtest_clock_step(qts, FIELD_NS);
        qtest_clock_step(qts, FIELD_NS);
    }
    g_assert_cmpuint(sink_get("frames"), ==, FRAMES);
    sink_wait(FRAMES);
    g_assert_cmpuint(sink_get("dropped"), ==, 0);
    got = file_sha(out);
    want = file_sha(path);
    g_assert_cmpstr(got, ==, want);
    qtest_quit(qts);
    g_unlink(path);
    g_unlink(out);
    g_rmdir(dir);
}

static void fifo_write(int fd, const void *buf, size_t len)
{
    g_assert_cmpint(write(fd, buf, len), ==, len);
}

static void fifo_frame(int fd, unsigned seed)
{
    Frame *f = frame_new(SD_W, SD_H, 8, seed);
    GString *g = g_string_new(NULL);
    gsize done = 0;

    y4m_frame(g, f);
    /* The pipe holds 64 KiB; a blocked write waits for the reader. */
    while (done < g->len) {
        ssize_t n = write(fd, g->str + done, g->len - done);

        if (n > 0) {
            done += n;
        } else {
            g_usleep(1000);
        }
    }
    g_string_free(g, true);
    frame_free(f);
}

/*
 * A source that cannot keep up repeats the last frame and counts it, and
 * does not drop or skip: the next frame it gets is the next in the file.
 */
static void test_source_repeats_when_behind(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.fifo", NULL);
    Frame *f0 = frame_new(SD_W, SD_H, 8, 1);
    GString *h = y4m_header(f0);
    g_autofree uint8_t *got = NULL, *want = NULL;
    size_t len;
    int fd;

    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    fd = open(path, O_RDWR | O_NONBLOCK);
    g_assert_cmpint(fd, >=, 0);
    fifo_write(fd, h->str, h->len);
    start_source(path, "", "", "");
    /* The reader drains what the pipe cannot hold, so these do not block. */
    fifo_frame(fd, 1);
    fifo_frame(fd, 2);
    wait_queued(2);
    /* Two frames queued, then nothing: 2 delivered, 3 repeated. */
    for (unsigned n = 0; n < 5; n++) {
        capture(n == 0);
    }
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 2);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "repeated"), ==, 3);
    {
        Frame *f2 = frame_new(SD_W, SD_H, 8, 2);

        want = frame_pack(f2, P8, &len);
        frame_free(f2);
    }
    got = guest_read(IN_HOST, len);
    g_assert_cmpmem(got, len, want, len);
    /* A frame that arrives late is the next one, not a skip ahead. */
    fifo_frame(fd, 3);
    wait_queued(1);
    capture(false);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 3);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "repeated"), ==, 3);
    qtest_quit(qts);
    close(fd);
    g_string_free(h, true);
    frame_free(f0);
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * Without loop the signal is lost after the last frame, as a tape that runs
 * out; with loop the file starts again, and the timecode counts frames with
 * drop-frame numbering across the minute.
 */
static void test_source_end_loop_timecode(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    uint32_t seen = 0;

    write_clip(path, 2, 20);
    start_source(path, "", "", "");
    wait_queued(2);
    for (unsigned n = 0; n < 4; n++) {
        capture(n == 0);
        for (int i = 0; i < 4; i++) {
            seen |= ring_pop(1);
        }
    }
    g_assert_cmphex(seen & F_INPUT_OFF, ==, F_INPUT_OFF);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 2);
    qtest_quit(qts);

    start_source(path, ",loop=on,timecode=00:00:59;28", "", "");
    wait_queued(4);
    seen = 0;
    for (unsigned n = 0; n < 5; n++) {
        Frame *f = frame_new(SD_W, SD_H, 8, 20 + n % 2);
        g_autofree uint8_t *want = NULL, *got = NULL;
        size_t len;

        capture(n == 0);
        for (int i = 0; i < 4; i++) {
            seen |= ring_pop(1);
        }
        want = frame_pack(f, P8, &len);
        got = guest_read(IN_HOST, len);
        g_assert_cmpmem(got, len, want, len);
        frame_free(f);
    }
    g_assert_cmphex(seen & F_INPUT_OFF, ==, 0);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 5);
    {
        g_autofree char *tc = src_timecode();

        /* 59;28, 59;29, then the minute drops frames 0 and 1. */
        g_assert_cmpstr(tc, ==, "00:01:00;04");
    }
    qtest_quit(qts);
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * A file that stops short or has a corrupt frame marker gives the frames
 * before the damage, then the signal is lost: the board does not retry or
 * wedge. (The model logs the damage; the test checks the behaviour.)
 */
static void test_source_damaged_file(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree char *whole = NULL;
    gsize len, h, fs = 6 + SD_W * SD_H * 2;

    write_clip(path, 3, 40);
    g_assert_true(g_file_get_contents(path, &whole, &len, NULL));
    h = len - 3 * fs;
    for (unsigned mode = 0; mode < 2; mode++) {
        uint32_t seen = 0;

        if (mode == 0) {
            /* Short: the third frame ends in the middle. */
            g_assert_true(g_file_set_contents(path, whole, len - fs / 2,
                                              NULL));
        } else {
            /* Corrupt: the second frame's marker. */
            g_autofree char *bad = g_memdup2(whole, len);

            bad[h + fs + 4] = 'X';
            g_assert_true(g_file_set_contents(path, bad, len, NULL));
        }
        start_source(path, "", "", "");
        wait_queued(mode == 0 ? 2 : 1);
        for (unsigned n = 0; n < 5; n++) {
            capture(n == 0);
            for (int i = 0; i < 4; i++) {
                seen |= ring_pop(1);
            }
        }
        g_assert_cmphex(seen & F_INPUT_OFF, ==, F_INPUT_OFF);
        g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==,
                         mode == 0 ? 2 : 1);
        qtest_quit(qts);
    }
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * In lockstep a source with no frame to give does not hang the board: it
 * waits a bounded time, then repeats.
 */
static void test_source_lockstep_starved(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.fifo", NULL);
    Frame *f0 = frame_new(SD_W, SD_H, 8, 1);
    GString *h = y4m_header(f0);
    int fd;

    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    fd = open(path, O_RDWR | O_NONBLOCK);
    g_assert_cmpint(fd, >=, 0);
    fifo_write(fd, h->str, h->len);
    start_source(path, ",lockstep=on,x-lockstep-timeout-ms=100", "", "");
    capture(true);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 0);
    g_assert_cmphex(ring_pop(1) & F_DONE(1), ==, 0);
    g_assert_cmphex(ring_pop(1) & F_DONE(1), ==, F_DONE(1));
    qtest_quit(qts);
    close(fd);
    g_string_free(h, true);
    frame_free(f0);
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * A restored run seeks the source back to the frame it had reached. Lockstep:
 * a realtime source whose reader is behind, as after the seek, gives nothing.
 */
static void test_source_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s/migrate.bin", dir);
    g_autofree char *quoted = g_shell_quote(flash_path);
    g_autofree char *dest = NULL;
    g_autofree uint8_t *want = NULL, *got = NULL;
    Frame *f = frame_new(SD_W, SD_H, 8, 33 + 3);
    size_t len;
    QTestState *from;

    write_clip(path, 6, 33);
    start_source(path, ",loop=on,lockstep=on", "", "");
    for (unsigned n = 0; n < 3; n++) {
        capture(n == 0);
    }
    from = qts;
    sgi_migrate_stopped(from, uri);
    qtest_quit(from);
    dest = g_strdup_printf(MEMTX_TEST_DEVICE "-M octane2 -m 64M -cpu "
                           OCTANE2_CPU " -bios %s -S -display none -vga none "
                           "-device sgi-video-file-source,id=src,path=%s,"
                           "loop=on,lockstep=on -device "
                           "sgi-xt-digvid,slot=widget-10,"
                           "id=dm2,in-source=src -incoming %s",
                           quoted, path, uri);
    qts = qtest_init(dest);
    sgi_migrate_resume(qts);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 3);
    /* The next completed input slot is the fourth frame of the file. */
    capture(false);
    want = frame_pack(f, P8, &len);
    got = guest_read(IN_HOST, len);
    g_assert_cmpmem(got, len, want, len);
    qtest_quit(qts);
    frame_free(f);
    g_unlink(path);
    {
        g_autofree char *mig = g_strdup_printf("%s/migrate.bin", dir);

        g_unlink(mig);
    }
    g_rmdir(dir);
}

/*
 * A restored run seeks a FIFO source, which holds no frame yet: the seek
 * must not wait for a writer.
 */
static void test_source_migration_fifo(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.fifo", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s/migrate.bin", dir);
    g_autofree char *mig = g_strdup_printf("%s/migrate.bin", dir);
    g_autofree char *quoted = g_shell_quote(flash_path);
    g_autofree char *dest = NULL;
    Frame *f0 = frame_new(SD_W, SD_H, 8, 1);
    GString *h = y4m_header(f0);
    QTestState *from;
    int fd;

    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    fd = open(path, O_RDWR | O_NONBLOCK);
    g_assert_cmpint(fd, >=, 0);
    fifo_write(fd, h->str, h->len);
    start_source(path, "", "", "");
    from = qts;
    sgi_migrate_stopped(from, uri);
    qtest_quit(from);
    fifo_write(fd, h->str, h->len);
    dest = g_strdup_printf(MEMTX_TEST_DEVICE "-M octane2 -m 64M -cpu "
                           OCTANE2_CPU " -bios %s -S -display none -vga none "
                           "-device sgi-video-file-source,id=src,path=%s "
                           "-device sgi-xt-digvid,slot=widget-10,"
                           "id=dm2,in-source=src -incoming %s",
                           quoted, path, uri);
    qts = qtest_init(dest);
    sgi_migrate_resume(qts);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 0);
    qtest_quit(qts);
    close(fd);
    g_string_free(h, true);
    frame_free(f0);
    g_unlink(path);
    g_unlink(mig);
    g_rmdir(dir);
}

/*
 * A machine reset puts a file source back at its first frame, as a deck
 * rewinds, and the timecode with it; the guest then sees the clip again.
 */
static void test_source_reset_rewinds(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree uint8_t *want = NULL, *got = NULL;
    Frame *f = frame_new(SD_W, SD_H, 8, 5);
    g_autofree char *tc = NULL;
    size_t len;

    write_clip(path, 3, 5);
    start_source(path, ",timecode=00:00:10:00", "", "");
    wait_queued(3);
    capture(true);
    capture(false);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 2);
    tc = src_timecode();
    g_assert_cmpstr(tc, ==, "00:00:10:01");
    g_free(tc);

    qtest_system_reset(qts);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 0);
    tc = src_timecode();
    g_assert_cmpstr(tc, ==, "00:00:10:00");
    wait_queued(3);
    /* The reset cleared the board, not the ring pages in guest memory. */
    qtest_memset(qts, RING0_HOST, 0, 0x1000);
    qtest_memset(qts, RING1_HOST, 0, 0x1000);
    attach();
    map_sd();
    capture(true);
    want = frame_pack(f, P8, &len);
    got = guest_read(IN_HOST, len);
    g_assert_cmpmem(got, len, want, len);
    g_assert_cmpuint(prop_get("/machine/peripheral/src", "frames"), ==, 1);
    qtest_quit(qts);
    frame_free(f);
    g_unlink(path);
    g_rmdir(dir);
}

/* A Y4M header line of exactly n bytes before its newline, then a frame. */
static void write_padded_header(const char *path, unsigned n)
{
    Frame *f = frame_new(SD_W, SD_H, 8, 1);
    GString *file = g_string_new("YUV4MPEG2 W720 H486 F30000:1001 It A0:0 "
                                 "C422 X");

    while (file->len < n) {
        g_string_append_c(file, 'a');
    }
    g_assert_cmpuint(file->len, ==, n);
    g_string_append_c(file, '\n');
    y4m_frame(file, f);
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    g_string_free(file, true);
    frame_free(f);
}

/*
 * A header line has 1023 bytes before its newline at most. A longer one is
 * refused, not cut short, which would leave the frames starting in the wrong
 * place; the longest allowed one is read. A device with no bus cannot be
 * added to a running machine, so the refusal is read from a start that fails.
 */
static void test_source_long_header(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *ok = g_build_filename(dir, "ok.y4m", NULL);
    g_autofree char *bad = g_build_filename(dir, "bad.y4m", NULL);
    g_autofree char *spec = g_strdup_printf(
        "sgi-video-file-source,id=bad,path=%s", bad);
    const char *argv[] = { qtest_qemu_binary(NULL), "-machine", "none",
                           "-display", "none", "-nodefaults", "-S",
                           "-device", spec, NULL };
    g_autofree char *err = NULL;
    QTestState *q;
    int status = 0;

    write_padded_header(ok, 1023);
    write_padded_header(bad, 1024);
    q = qtest_initf("-machine none -device "
                    "sgi-video-file-source,id=ok,path=%s", ok);
    qtest_quit(q);
    g_assert_true(g_spawn_sync(NULL, (char **)argv, NULL,
                               G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL,
                               &err, &status, NULL));
    g_assert_true(WIFEXITED(status) && WEXITSTATUS(status) != 0);
    g_assert_nonnull(strstr(err, "no end"));
    g_unlink(ok);
    g_unlink(bad);
    g_rmdir(dir);
}

/* The VBOB's input-signal reply: the timing code of each of its six slots. */
static void vbob_input_timings(uint8_t codes[6])
{
    uint8_t m[24] = { 2, 0, 0x27 };
    uint8_t f[24];

    send_record_bytes(m);
    g_assert_cmphex(ring_pop(0), ==, F_VALID | F_RX);
    for (unsigned k = 0; k < 12; k++) {
        uint32_t w = qtest_readl(qts, BOARD + RX(k));

        f[2 * k] = w >> 8;
        f[2 * k + 1] = w;
    }
    wr(RX_RELEASE, 1);
    g_assert_cmpuint(f[2], ==, 0xa7);
    memcpy(codes, f + 4, 6);
}

/* A one-frame 8-bit Y4M of a w by h raster, rate "num:den", interlace i. */
static void write_raster(const char *path, unsigned w, unsigned h,
                         const char *rate, char i)
{
    Frame *f = frame_new(w, h, 8, 1);
    GString *file = g_string_new(NULL);

    g_string_printf(file, "YUV4MPEG2 W%u H%u F%s I%c A0:0 C422\n", w, h,
                    rate, i);
    y4m_frame(file, f);
    g_assert_true(g_file_set_contents(path, file->str, file->len, NULL));
    g_string_free(file, true);
    frame_free(f);
}

/*
 * A source's raster is the input signal: the VBOB reports the timing code of
 * the module's table row for it in the HD or the SD slot, and the input pipe
 * runs fields at the file's field period, one or two to a frame. A raster
 * the table does not list gives no signal. The expectations are the page's
 * table, written out here.
 */
static void test_source_timing(void)
{
    typedef struct TimingCase {
        unsigned w, h;
        const char *rate;
        char ilace;
        unsigned slot, code;    /* slot 6 is none */
        int64_t field_ns;
        unsigned fields;
    } TimingCase;
    static const TimingCase cases[] = {
        { 720, 576, "25:1", 't', 2, 4, 20000000, 2 },
        { 1280, 720, "60000:1001", 'p', 0, 5, 16683333, 1 },
        { 1920, 1080, "30000:1001", 't', 0, 7, 16683333, 2 },
        { 1920, 1080, "24:1", 'p', 0, 12, 41666666, 1 },
        { 720, 486, "25:1", 't', 6, 1, 0, 0 },
        { 640, 480, "30000:1001", 't', 6, 1, 0, 0 },
    };
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);

    for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
        const TimingCase *k = &cases[c];
        uint8_t codes[6];

        write_raster(path, k->w, k->h, k->rate, k->ilace);
        start_source(path, "", "", "");
        wait_queued(1);
        vbob_input_timings(codes);
        for (unsigned i = 0; i < 6; i++) {
            g_assert_cmpuint(codes[i], ==, i == k->slot ? k->code : 1);
        }
        if (k->fields) {
            uint32_t want = F_VALID | (k->fields == 1 ? F_DONE(1) : 0);

            /* One field period short, no field yet; just past it, one. */
            wr(RING_RESET_IN, 0);
            ring_idx[1] = 0;
            wr(START_IN, 0);
            wr(CTL_IN, (1u << 1) | 0xa040 | 0x10000);
            qtest_clock_step(qts, k->field_ns - 1000000);
            g_assert_cmphex(ring_pop(1) & F_VALID, ==, 0);
            qtest_clock_step(qts, 1001000);
            g_assert_cmphex(ring_pop(1) & (F_VALID | F_DONE(1)), ==, want);
            if (k->fields == 2) {
                qtest_clock_step(qts, k->field_ns);
                g_assert_cmphex(ring_pop(1) & F_DONE(1), ==, F_DONE(1));
            }
        }
        qtest_quit(qts);
    }
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * A machine saved with a source linked is refused by one without it, rather
 * than loading with the position dropped.
 */
static void test_source_restore_needs_source(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-video-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "in.y4m", NULL);
    g_autofree char *mig = g_build_filename(dir, "migrate.bin", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", mig);
    g_autofree char *quoted = g_shell_quote(flash_path);
    g_autofree char *dest = NULL;
    QTestState *from;
    QDict *r;

    write_clip(path, 3, 33);
    start_source(path, "", "", "");
    from = qts;
    sgi_migrate_stopped(from, uri);
    qtest_quit(from);
    dest = g_strdup_printf(MEMTX_TEST_DEVICE "-M octane2 -m 64M -cpu "
                           OCTANE2_CPU " -bios %s -S -display none -vga none "
                           "-device sgi-xt-digvid,slot=widget-10,id=dm2 "
                           "-incoming defer", quoted);
    qts = qtest_init(dest);
    /* The default on a failed load is to exit; stay up to read the state. */
    qtest_qmp_assert_success(qts, "{'execute':'migrate-incoming',"
                             "'arguments':{'uri':%s,'exit-on-error':false}}",
                             uri);
    for (int i = 0; i < 40000; i++) {
        g_autofree char *status = NULL;

        r = qtest_qmp_assert_success_ref(qts, "{'execute':'query-migrate'}");
        status = g_strdup(qdict_get_str(r, "status"));
        qobject_unref(r);
        if (!strcmp(status, "failed")) {
            break;
        }
        g_assert_cmpstr(status, !=, "completed");
        g_usleep(200);
    }
    r = qtest_qmp_assert_success_ref(qts, "{'execute':'query-migrate'}");
    g_assert_cmpstr(qdict_get_str(r, "status"), ==, "failed");
    qobject_unref(r);
    qtest_quit(qts);
    g_unlink(path);
    g_unlink(mig);
    g_rmdir(dir);
}

#ifndef _WIN32
/*
 * The board's console shows the video frame its output pipe finished, with no
 * desktop and no pointer, so a viewer is not offered steering on it.
 */
static void test_console_is_not_steerable(void)
{
    g_autofree char *dir = g_dir_make_tmp("dm2-steer-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "d.sock", NULL);
    g_autofree char *quoted = g_shell_quote(flash_path);
    QTestState *q = qtest_initf(MEMTX_TEST_DEVICE "-M octane2 -m 64M -cpu "
                                OCTANE2_CPU " -bios %s -S -display none "
                                "-vga none -device sgi-xt-digvid,"
                                "slot=widget-10,id=dm2 -device display-shm,"
                                "path=%s,x-test=on", quoted, sock);
    Viewer *v = v_open(sock, (VOpts) { .credit = 1, .test = true,
                                       .steer = true,
                                       .features = DSHM_FEAT_INPUT });

    /* The test head is head 0; the board's follows it. */
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[1].pointer_mode, !=, DSHM_POINTER_STEERED);
    v_close(v);
    qtest_quit(q);
    unlink(sock);
    rmdir(dir);
}
#endif

int main(int argc, char **argv)
{
    const uint8_t erased[] = { 0xff, 0xff, 0xff, 0xff };
    int fd, result;

    g_test_init(&argc, &argv, NULL);
    fd = g_file_open_tmp("octane-xt-digvid-video-prom-XXXXXX", &flash_path,
                         NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, erased, sizeof(erased)), ==, sizeof(erased));
    close(fd);
#ifndef _WIN32
    qtest_add_func("/octane2/xt-digvid-video/console-is-not-steerable",
                   test_console_is_not_steerable);
#endif
    qtest_add_func("/octane2/xt-digvid-video/packings", test_packings);
    qtest_add_func("/octane2/xt-digvid-video/rgb-444-8", test_rgb_444_8);
    qtest_add_func("/octane2/xt-digvid-video/rgb-444-10", test_rgb_444_10);
    qtest_add_func("/octane2/xt-digvid-video/rgb-444-8-1080",
                   test_rgb_444_8_1080);
    qtest_add_func("/octane2/xt-digvid-video/rgb-444-10-1080",
                   test_rgb_444_10_1080);
    qtest_add_func("/octane2/xt-digvid-video/rgb-444-10-1080-bottom-up",
                   test_rgb_444_10_1080_bottom_up);
    qtest_add_func("/octane2/xt-digvid-video/rgb-625-descending",
                   test_rgb_625_descending);
    qtest_add_func("/octane2/xt-digvid-video/rgb-625-ascending",
                   test_rgb_625_ascending);
    qtest_add_func("/octane2/xt-digvid-video/rgb-bottom-up",
                   test_rgb_bottom_up);
    qtest_add_func("/octane2/xt-digvid-video/rgb-10-bottom-up",
                   test_rgb_10_bottom_up);
    qtest_add_func("/octane2/xt-digvid-video/no-flip-other-second-start",
                   test_no_flip_other_second_start);
    qtest_add_func("/octane2/xt-digvid-video/no-flip-descending-other-second-"
                   "start", test_no_flip_descending_other_second_start);
    qtest_add_func("/octane2/xt-digvid-video/no-flip-422", test_no_flip_422);
    qtest_add_func("/octane2/xt-digvid-video/short-frame-logged",
                   test_short_frame_logged);
    qtest_add_func("/octane2/xt-digvid-video/mismatched-packing",
                   test_mismatched_packing);
    qtest_add_func("/octane2/xt-digvid-video/reopen-new-config",
                   test_reopen_new_config);
    qtest_add_func("/octane2/xt-digvid-video/reopen-new-sync",
                   test_reopen_new_sync);
    qtest_add_func("/octane2/xt-digvid-video/sink-exact-frames",
                   test_sink_exact_frames);
    qtest_add_func("/octane2/xt-digvid-video/sink-repeat-index",
                   test_sink_repeat_index);
    qtest_add_func("/octane2/xt-digvid-video/sink-repeat-format-change",
                   test_sink_repeat_format_change);
    qtest_add_func("/octane2/xt-digvid-video/sink-index-failure",
                   test_sink_index_failure);
    qtest_add_func("/octane2/xt-digvid-video/sink-drops-when-behind",
                   test_sink_drops_when_behind);
    qtest_add_func("/octane2/xt-digvid-video/sink-format-change",
                   test_sink_format_change);
    qtest_add_func("/octane2/xt-digvid-video/sink-write-failure",
                   test_sink_write_failure);
    qtest_add_func("/octane2/xt-digvid-video/sink-lockstep-stuck",
                   test_sink_lockstep_stuck);
    qtest_add_func("/octane2/xt-digvid-video/source-bare-timecode-now",
                   test_source_bare_timecode_now);
    qtest_add_func("/octane2/xt-digvid-video/no-timing-no-frame",
                   test_no_timing_no_frame);
    qtest_add_func("/octane2/xt-digvid-video/source-pattern",
                   test_source_pattern);
    qtest_add_func("/octane2/xt-digvid-video/output-close-leaves-input",
                   test_output_close_leaves_input);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-444-8",
                   test_source_rgb_444_8);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-444-10",
                   test_source_rgb_444_10);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-bottom-up",
                   test_source_rgb_bottom_up);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-625-descending",
                   test_source_rgb_625_descending);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-625-ascending",
                   test_source_rgb_625_ascending);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-10-bottom-up",
                   test_source_rgb_10_bottom_up);
    qtest_add_func("/octane2/xt-digvid-video/source-rgb-444-10-1080",
                   test_source_rgb_444_10_1080);
    qtest_add_func("/octane2/xt-digvid-video/source-to-sink-lockstep",
                   test_source_to_sink_lockstep);
    qtest_add_func("/octane2/xt-digvid-video/source-repeats-when-behind",
                   test_source_repeats_when_behind);
    qtest_add_func("/octane2/xt-digvid-video/source-end-loop-timecode",
                   test_source_end_loop_timecode);
    qtest_add_func("/octane2/xt-digvid-video/source-damaged-file",
                   test_source_damaged_file);
    qtest_add_func("/octane2/xt-digvid-video/source-lockstep-starved",
                   test_source_lockstep_starved);
    qtest_add_func("/octane2/xt-digvid-video/source-reset-rewinds",
                   test_source_reset_rewinds);
    qtest_add_func("/octane2/xt-digvid-video/source-long-header",
                   test_source_long_header);
    qtest_add_func("/octane2/xt-digvid-video/source-timing",
                   test_source_timing);
    qtest_add_func("/octane2/xt-digvid-video/source-restore-needs-source",
                   test_source_restore_needs_source);
    qtest_add_func("/octane2/xt-digvid-video/source-migration-fifo",
                   test_source_migration_fifo);
    qtest_add_func("/octane2/xt-digvid-video/source-migration",
                   test_source_migration);
    result = g_test_run();
    pool_cleanup();
    g_assert_cmpint(unlink(flash_path), ==, 0);
    g_free(flash_path);
    return result;
}
