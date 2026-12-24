/*
 * SPDX-License-Identifier: BSD-3-Clause
 * The rendering engine's shell on visws320: registers, packets in guest
 * memory, buffers, the interrupt line, reset and migration. The drawing is
 * tested in the crate's own tests.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "prereq.h"
#include "gpu-prereq.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "hw/core/registerfields.h"
#include "../../hw/i386/sgi/cobalt.h"

#define ENGINE 0xc8000000ULL
#define COBALT "/machine/cobalt"
#define LINE 25
#define TLB(i) (0x8000 + 8 * (i))
#define DESC(i) (0xc000 + 8 * (i))
#define EXEC 0x10000
#define DOORBELL 0x10008
#define CAUSE 0x10018
#define SCISSOR_MIN 0x18138
#define ENABLE 0x10020
#define CHAIN_NEXT 0x185c0
#define CHAIN_THIS 0x185c8
#define CTX_DUMP 0x18800

#define POOL 0x1000000ULL
#define SCREEN 0x2000000ULL
#define CAUSE_DUMP 0x80000000u
#define CAUSE_PACKET 0x40000000u
#define CAUSE_IDLE 0x20000000u
#define LINK_OWNED 1
#define LINK_INTERRUPT 2
#define LINK_SYNC 4
#define APERTURE(id) (0x80000000ULL + ((uint64_t)(id) << 24))
#define POOL_FLUSH 0xc0000000ULL
#define IC_ID ((uint64_t)COBALT_APIC_PHYS + A_COBALT_APIC_ID)
#define IC_LO(n) ((uint64_t)COBALT_APIC_PHYS + A_COBALT_APIC_LO + \
                  COBALT_APIC_LO_STRIDE * (n))
#define IC_LEVEL R_COBALT_APIC_LO_LEVEL_MASK

static char *tmp_dir;
static char *log_path;
static unsigned serial;
/* The engine runs on its thread; with x-gpu=gpu the GPU back end draws. */
static const char *x_gpu;
/* Two vCPUs. */
static bool smp2;
static const char *machine_name = "visws320";

static QTestState *start_mode(const char *mode, const char *args)
{
    g_autofree char *global = mode ?
        g_strdup_printf("-global sgi-cobalt-engine.x-gpu=%s", mode) : NULL;
    const char *smp = smp2 ? "-smp 2" : "";

    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    return qtest_initf("-machine %s -nic none -d unimp,guest_errors "
                       "-D %s %s %s %s", machine_name, log_path,
                       global ? global : "", smp, args);
}

static QTestState *start(const char *args)
{
    return start_mode(x_gpu, args);
}

static bool log_has(const char *text)
{
    for (unsigned i = 0; i < 50; i++) {
        g_autofree char *contents = NULL;

        if (g_file_get_contents(log_path, &contents, NULL, NULL) &&
            strstr(contents, text)) {
            return true;
        }
        g_usleep(100000);
    }
    return false;
}

static uint32_t rd(QTestState *qts, uint32_t off)
{
    return qtest_readl(qts, ENGINE + off);
}

/*
 * On the command processor a register read returns the last published status
 * and never waits; the test-only x-settle waits for the processor.
 */
static void settle(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                           "{'path':'/machine/engine','property':'x-settle'}}");

    g_assert_cmpstr(qdict_get_str(rsp, "return"), !=, "busy");
    qobject_unref(rsp);
}

static void wr(QTestState *qts, uint32_t off, uint32_t val)
{
    qtest_writel(qts, ENGINE + off, val);
    if (off == EXEC || off == DOORBELL || off == CTX_DUMP) {
        settle(qts);
    }
}

static void step(QTestState *qts, int64_t ns)
{
    qtest_clock_step(qts, ns);
    settle(qts);
}

/* The processor polls a parked link in host time: wait for `pos` to run. */
static bool wait_run(QTestState *qts, uint32_t pos)
{
    for (unsigned i = 0; i < 1000; i++) {
        if (!(qtest_readl(qts, POOL + (uint64_t)pos * 32) & LINK_OWNED)) {
            settle(qts);
            return true;
        }
        g_usleep(5000);
    }
    return false;
}

static uint8_t byte_at(QTestState *qts, uint64_t addr)
{
    uint8_t b;

    qtest_memread(qts, addr, &b, 1);
    return b;
}

/* Where byte x of row y of the screen is: 3 tiles of 512 by 128 a row. */
static uint64_t screen_at(unsigned x, unsigned y)
{
    return SCREEN + ((uint64_t)(y / 128) * 3 + x / 512) * 0x10000 +
           (y % 128) * 512 + x % 512;
}

/* A one-tile packet pool and a screen of 3 by 8 tiles of 64 KB. */
static void buffers(QTestState *qts)
{
    wr(qts, DESC(0), 0x5200);
    wr(qts, TLB(0), POOL >> 12);
    wr(qts, DESC(2), (16 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
    for (unsigned i = 0; i < 24; i++) {
        wr(qts, TLB(16 + i), (SCREEN >> 12) + 16 * i);
    }
    wr(qts, ENABLE, CAUSE_PACKET | CAUSE_IDLE);
}

/* Node at unit position pos, linked to next; the link word is dword 0. */
static void ring_node(QTestState *qts, uint32_t pos, uint32_t next,
                      const uint32_t *words, size_t n, uint32_t flags)
{
    uint64_t base = POOL + (uint64_t)pos * 32;
    uint32_t link = LINK_OWNED | flags | (((n * 4 + 31) / 32) << 3) |
                    (next << 12);

    for (size_t i = 0; i < n; i++) {
        qtest_writel(qts, base + 0x20 + 4 * i, words[i]);
    }
    qtest_writel(qts, base, link);
}

/* Node at unit position pos, 4 KB from the next. */
static void node(QTestState *qts, uint32_t pos, const uint32_t *words,
                 size_t n, uint32_t flags)
{
    ring_node(qts, pos, pos + 128, words, n, flags);
}

static void go(QTestState *qts, uint32_t pos)
{
    wr(qts, EXEC, (pos << 12) | 0x800);
}

static uint32_t f(float v)
{
    union { float f; uint32_t u; } c = { .f = v };

    return c.u;
}

/* Fill the pixels [l, r) by [t, b) of an 8-bit screen. */
static size_t fill8(uint32_t *p, unsigned colour, unsigned l, unsigned t,
                    unsigned r, unsigned b)
{
    const unsigned xs[4] = { l, r, r, l }, ys[4] = { t, t, b, b };
    size_t n = 0;

    p[n++] = 0x91aa0020; p[n++] = 2 << 19;
    p[n++] = 0x80003020; p[n++] = 0;
    p[n++] = 0x18e84020; p[n++] = colour;
    p[n++] = 0x18002020; p[n++] = 0xa0000000;
    for (unsigned i = 0; i < 4; i++) {
        p[n++] = 0x18a33060; p[n++] = f(xs[i]); p[n++] = f(ys[i]);
    }
    return n;
}

static void registers(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(rd(qts, EXEC), ==, 0xfffff000);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_cmphex(rd(qts, ENABLE), ==, 0);
    /* An entry takes two 32-bit halves or one 64-bit access. */
    qtest_writeq(qts, ENGINE + TLB(5), 0x1122334455667788ULL);
    g_assert_cmphex(rd(qts, TLB(5)), ==, 0x55667788);
    g_assert_cmphex(rd(qts, TLB(5) + 4), ==, 0x11223344);
    wr(qts, DESC(63), 0x5200);
    g_assert_cmphex(rd(qts, DESC(63)), ==, 0x5200);
    /* A zero written to a cause bit clears it, a one leaves it. */
    wr(qts, CTX_DUMP, 0x1234);
    g_assert_cmphex(rd(qts, CTX_DUMP), ==, 0x1234);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_DUMP);
    wr(qts, CAUSE, ~CAUSE_DUMP);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    wr(qts, 0x18100, 0xcafe);
    g_assert_cmphex(rd(qts, 0x18100), ==, 0xcafe);
    wr(qts, 0x20, 1);
    g_assert_true(log_has("write of 0x1 at 0x20 is not modelled"));
    qtest_quit(qts);
}

static void fill_by_dma(void)
{
    QTestState *qts = start("");
    uint32_t p[32];
    size_t n = fill8(p, 0x5a, 126, 127, 130, 129);

    qtest_irq_intercept_in(qts, COBALT);
    buffers(qts);
    node(qts, 0, p, n, 0);
    go(qts, 0);
    /* The rectangle crosses a tile column and a tile row. */
    for (unsigned y = 126; y < 130; y++) {
        for (unsigned x = 125; x < 131; x++) {
            bool in = x >= 126 && x < 130 && y >= 127 && y < 129;

            g_assert_cmphex(byte_at(qts, screen_at(x, y)), ==, in ? 0x5a : 0);
        }
    }
    /* The node went back to the driver; the engine waits at the next. */
    g_assert_cmphex(qtest_readl(qts, POOL) & LINK_OWNED, ==, 0);
    g_assert_cmphex(rd(qts, EXEC), ==, 128 << 12);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_false(qtest_get_irq(qts, LINE));
    qtest_quit(qts);
}

static uint32_t pixel32(QTestState *qts, unsigned x, unsigned y)
{
    uint32_t v;

    qtest_memread(qts, screen_at(4 * x, y), &v, 4);
    return le32_to_cpu(v);
}

/*
 * A smooth shaded triangle in clip coordinates, through the viewport: window
 * (ox, oy), (ox + 16, oy) and (ox, oy + 16), red, green and blue.
 */
static size_t shaded_triangle(uint32_t *p, float ox, float oy)
{
    const float cols[3][4] = {
        { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 },
    };
    const float xy[3][2] = { { 0, 0 }, { 2, 0 }, { 0, -2 } };
    const float viewport[6] = { 8, -8, 1, ox, oy, 0 };
    size_t n = 0;

    p[n++] = 0x0362a0c0;
    for (unsigned i = 0; i < 6; i++) {
        p[n++] = f(viewport[i]);
    }
    p[n++] = 0x00210020; p[n++] = 0x80000000;
    p[n++] = 0x91aa0020; p[n++] = 0x24000000 | 2 << 19;
    p[n++] = 0x80003020; p[n++] = 1 << 16;
    p[n++] = 0x18002020; p[n++] = 3 << 29;
    for (unsigned i = 0; i < 3; i++) {
        /* Port A, with a colour and a w, then x and y. */
        p[n++] = 0x18a33072;
        for (unsigned c = 0; c < 4; c++) {
            p[n++] = f(cols[i][c]);
        }
        p[n++] = f(1);
        p[n++] = f(xy[i][0]);
        p[n++] = f(xy[i][1]);
    }
    return n;
}

static void triangle_by_dma(void)
{
    QTestState *qts = start("");
    uint32_t p[64];
    size_t n = shaded_triangle(p, 4, 4);

    buffers(qts);
    node(qts, 0, p, n, 0);
    go(qts, 0);
    g_assert_cmphex(pixel32(qts, 4, 4), ==, 0xff0000ff);
    g_assert_cmphex(pixel32(qts, 3, 4), ==, 0);
    g_assert_cmphex(pixel32(qts, 11, 12), !=, 0);
    /* The slanted edge is not covered, a top edge pixel is. */
    g_assert_cmphex(pixel32(qts, 12, 12), ==, 0);
    g_assert_cmphex(pixel32(qts, 12, 4), !=, 0);
    g_assert_cmphex(qtest_readl(qts, POOL) & LINK_OWNED, ==, 0);
    qtest_quit(qts);
}

/*
 * A lit, blended triangle: one light facing the normal, diffuse material
 * (0.5, 0.25, 0.125) at alpha 0.5, blended source alpha over one minus source
 * alpha into a buffer pixel that holds 0x4080c0ff.
 */
static void lit_blended_triangle_by_dma(void)
{
    QTestState *qts = start("");
    const float viewport[6] = { 8, -8, 1, 4, 4, 0 };
    const float material[7] = { 0, 0, 0, 0.5, 0.25, 0.125, 0.5 };
    const float light_colour[9] = { 0, 0, 0, 1, 1, 1, 0, 0, 0 };
    const float light_vector[6] = { 0, 0, 1, 0, 0, 1 };
    const float xy[3][2] = { { 0, 0 }, { 2, 0 }, { 0, -2 } };
    uint32_t p[128];
    size_t n = 0;
    uint32_t dst = cpu_to_le32(0x4080c0ff);

    p[n++] = 0x0362a0c0;
    for (unsigned i = 0; i < 6; i++) {
        p[n++] = f(viewport[i]);
    }
    p[n++] = 0x00210020; p[n++] = 0x80000000;
    p[n++] = 0x91aa0020; p[n++] = 0x24000000 | 2 << 19;
    p[n++] = 0x80003020; p[n++] = 1 << 23;
    p[n++] = 0x928a7040; p[n++] = 0x54000000; p[n++] = 0;
    /* An identity normal matrix, lighting with light 0 and normalising. */
    p[n++] = 0x02421120;
    for (unsigned i = 0; i < 9; i++) {
        p[n++] = f(i % 4 ? 0 : 1);
    }
    p[n++] = 0x05260020; p[n++] = 0x0c800000;
    p[n++] = 0x0666a0e0;
    for (unsigned i = 0; i < 7; i++) {
        p[n++] = f(material[i]);
    }
    p[n++] = 0x09a900c0;
    for (unsigned i = 0; i < 6; i++) {
        p[n++] = f(light_vector[i]);
    }
    p[n++] = 0x0ca96120;
    for (unsigned i = 0; i < 9; i++) {
        p[n++] = f(light_colour[i]);
    }
    p[n++] = 0x1129f020; p[n++] = f(1);
    p[n++] = 0x18002020; p[n++] = 3 << 29;
    for (unsigned i = 0; i < 3; i++) {
        /* Port A, with a normal and a w, then x and y. */
        p[n++] = 0x18a33074;
        p[n++] = f(0); p[n++] = f(0); p[n++] = f(1);
        p[n++] = f(1);
        p[n++] = f(xy[i][0]);
        p[n++] = f(xy[i][1]);
    }
    g_assert_cmpuint(n, <=, ARRAY_SIZE(p));

    buffers(qts);
    qtest_memwrite(qts, screen_at(4 * 8, 8), &dst, 4);
    node(qts, 0, p, n, 0);
    go(qts, 0);
    g_assert_cmphex(pixel32(qts, 8, 8), ==, 0x606070bf);
    g_assert_cmphex(pixel32(qts, 3, 8), ==, 0);
    qtest_quit(qts);
}

/*
 * SGI's OpenGL driver's textured quad: a 64 by 64 host image uploaded to a
 * level of 2 by 2 tiles as 64 textured lines, then a fan of four vertices in
 * clip coordinates drawn with it (window 8 to 40, nearest filters).
 */
static void textured_quad_by_dma(void)
{
    QTestState *qts = start("");
    const uint64_t host = 0x3000000ULL, level = 0x3100000ULL;
    const float xy[4][2] = { { -0.8, -0.8 }, { 0.8, -0.8 },
                             { 0.8, 0.8 }, { -0.8, 0.8 } };
    const float st[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const float viewport[6] = { 20, 20, 1, 24, 24, 0 };
    uint8_t image[64 * 64 * 4];
    uint32_t up[64 * 10 + 32], quad[64];
    size_t n = 0, m = 0;

    /* Red, green, blue and alpha bytes, as the host's GL_RGBA. */
    for (unsigned y = 0; y < 64; y++) {
        for (unsigned x = 0; x < 64; x++) {
            uint8_t *t = &image[(y * 64 + x) * 4];

            t[0] = 4 * x; t[1] = 4 * y; t[2] = 0x80; t[3] = 0xff;
        }
    }
    qtest_memwrite(qts, host, image, sizeof(image));
    buffers(qts);
    /* The host image, a flat run of four pages; the level, tiles of 4 KB. */
    wr(qts, DESC(11), 50 << 21);
    wr(qts, DESC(12), (40 << 21) | (2 << 14));
    for (unsigned i = 0; i < 4; i++) {
        wr(qts, TLB(50 + i), (host >> 12) + i);
        wr(qts, TLB(40 + i), (level >> 12) + i);
    }

    /* Upload: type 5 host texels, 2048 bytes a row in (s, t), into level 12. */
    up[n++] = 0x91aa0020; up[n++] = 0x24000000 | 12 << 19;
    up[n++] = 0x80003020; up[n++] = 3 << 18;
    up[n++] = 0x93cc0080; up[n++] = 0x80000000 | 5 << 27 | 2 << 25 | 11 << 19;
    up[n++] = 0; up[n++] = 0; up[n++] = 0;
    up[n++] = 0x04230040; up[n++] = f(0.5); up[n++] = f(0.5);
    up[n++] = 0x18002020; up[n++] = 0x20008000;
    for (unsigned y = 0; y < 64; y++) {
        const float s = (y % 8) * 64, t = y / 8;

        up[n++] = 0x18a33068; up[n++] = f(0); up[n++] = f(y);
        up[n++] = f(s); up[n++] = f(t);
        up[n++] = 0x18a33068; up[n++] = f(64); up[n++] = f(y);
        up[n++] = f(s + 64); up[n++] = f(t);
    }
    g_assert_cmpuint(n, <=, ARRAY_SIZE(up));

    quad[m++] = 0x0362a0c0;
    for (unsigned i = 0; i < 6; i++) {
        quad[m++] = f(viewport[i]);
    }
    quad[m++] = 0x00210020; quad[m++] = 0x80000000;
    quad[m++] = 0x91aa0020; quad[m++] = 0x24000000 | 2 << 19;
    quad[m++] = 0x80003020; quad[m++] = 0x02050000;
    quad[m++] = 0x93cc0080; quad[m++] = 0x24600000; quad[m++] = 0x00660000;
    quad[m++] = 0x600000; quad[m++] = 0x266540;
    quad[m++] = 0x91ea2040; quad[m++] = 0x02000000; quad[m++] = 0x0d;
    quad[m++] = 0x18002020; quad[m++] = 5 << 29;
    for (unsigned i = 0; i < 4; i++) {
        /* Port A with a colour, a w and a texture coordinate. */
        quad[m++] = 0x18a3307a;
        for (unsigned c = 0; c < 5; c++) {
            quad[m++] = f(1);
        }
        quad[m++] = f(xy[i][0]); quad[m++] = f(xy[i][1]);
        quad[m++] = f(st[i][0]); quad[m++] = f(st[i][1]);
    }
    g_assert_cmpuint(m, <=, ARRAY_SIZE(quad));

    node(qts, 0, up, n, 0);
    node(qts, 128, quad, m, 0);
    go(qts, 0);

    /* The level holds the image in the buffer's own layout. */
    for (unsigned y = 0; y < 64; y += 21) {
        for (unsigned x = 0; x < 64; x += 21) {
            uint32_t v;
            uint64_t at = level + ((y / 32) * 2 + x / 32) * 4096 +
                          (y % 32) * 128 + (x % 32) * 4;

            qtest_memread(qts, at, &v, 4);
            g_assert_cmphex(le32_to_cpu(v), ==,
                            (4 * x) << 24 | (4 * y) << 16 | 0x80ff);
        }
    }
    /* Pixel (px, py) of the quad is texel (2 * (px - 8), 2 * (py - 8)). */
    for (unsigned py = 8; py < 40; py += 9) {
        for (unsigned px = 8; px < 40; px += 9) {
            g_assert_cmphex(pixel32(qts, px, py), ==,
                            (8 * (px - 8)) << 24 | (8 * (py - 8)) << 16 |
                            0x80ff);
        }
    }
    g_assert_cmphex(pixel32(qts, 7, 20), ==, 0);
    g_assert_cmphex(pixel32(qts, 40, 20), ==, 0);
    g_assert_cmphex(pixel32(qts, 20, 40), ==, 0);
    qtest_quit(qts);
}

static void clear_by_dma(void)
{
    QTestState *qts = start("");
    /* Columns 1 to 2 of row 3, all bytes but the first of column 1. */
    const uint32_t p[] = {
        0x99ce00a0, 2, 0xfffffffe, 0x07070707, 3 << 16 | 1, 3 << 16 | 1,
        0x99ce00a0, 2, 0xffffffff, 0x07070707, 3 << 16 | 2, 3 << 16 | 2,
    };

    buffers(qts);
    node(qts, 0, p, ARRAY_SIZE(p), 0);
    go(qts, 0);
    g_assert_cmphex(byte_at(qts, screen_at(32, 3)), ==, 0);
    g_assert_cmphex(byte_at(qts, screen_at(33, 3)), ==, 7);
    g_assert_cmphex(byte_at(qts, screen_at(95, 3)), ==, 7);
    g_assert_cmphex(byte_at(qts, screen_at(96, 3)), ==, 0);
    qtest_quit(qts);
}

static void interrupt_and_chain(void)
{
    QTestState *qts = start("");
    const uint32_t first[] = { 0x97000040, 0x00080abc, 0x00001abc };
    uint32_t p[32];
    size_t n = fill8(p, 1, 0, 0, 2, 2);

    qtest_irq_intercept_in(qts, COBALT);
    buffers(qts);
    node(qts, 0, first, ARRAY_SIZE(first), 0);
    node(qts, 128, p, n, LINK_INTERRUPT);
    node(qts, 256, p, n, 0);
    go(qts, 0);
    /* The second node asked for an interrupt, and the engine stopped there. */
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_PACKET);
    g_assert_true(qtest_get_irq(qts, LINE));
    g_assert_cmphex(rd(qts, EXEC), ==, 256 << 12);
    g_assert_cmphex(rd(qts, CHAIN_NEXT), ==, 0x00080abc);
    g_assert_cmphex(rd(qts, CHAIN_THIS), ==, 0x00001abc);
    g_assert_cmphex(qtest_readl(qts, POOL + 256 * 32) & LINK_OWNED, ==, 1);
    /* The line follows the enable. */
    wr(qts, ENABLE, 0);
    g_assert_false(qtest_get_irq(qts, LINE));
    wr(qts, ENABLE, CAUSE_PACKET);
    g_assert_true(qtest_get_irq(qts, LINE));
    wr(qts, CAUSE, 0);
    g_assert_false(qtest_get_irq(qts, LINE));
    /* A doorbell leaves it stopped; a start where it stopped runs the node. */
    wr(qts, DOORBELL, 0x400);
    g_assert_cmphex(qtest_readl(qts, POOL + 256 * 32) & LINK_OWNED, ==, 1);
    go(qts, 256);
    g_assert_cmphex(qtest_readl(qts, POOL + 256 * 32) & LINK_OWNED, ==, 0);
    qtest_quit(qts);
}

/*
 * A start at a node not yet closed waits; a plain store closing it is seen by
 * the processor, which rings nothing.
 */
static void parked_node(void)
{
    QTestState *qts = start("");
    uint32_t p[32];
    size_t n = fill8(p, 1, 0, 0, 2, 2);

    qtest_irq_intercept_in(qts, COBALT);
    buffers(qts);
    go(qts, 0);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    node(qts, 0, p, n, 0);
    g_assert_true(wait_run(qts, 0));
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    /* Only a doorbell turns the wait at the next node into the idle stop. */
    wr(qts, DOORBELL, 0x400);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_IDLE);
    g_assert_true(qtest_get_irq(qts, LINE));
    qtest_quit(qts);
}

static bool log_lacks(const char *text)
{
    g_autofree char *contents = NULL;

    return g_file_get_contents(log_path, &contents, NULL, NULL) &&
           !strstr(contents, text);
}

/*
 * The writes one start-up of the NT miniport makes to the window, in its
 * order: 64 descriptors and 2048 table entries for the pool, 16 table
 * entries, descriptor 0 and three control words, then 2016 table entries and
 * descriptor 2 when it maps the screen. 4149 in all, and none is logged.
 */
static void driver_init(void)
{
    QTestState *qts = start("");
    unsigned writes = 0;

    qtest_irq_intercept_in(qts, COBALT);
    for (unsigned i = 0; i < 64; i++) {
        wr(qts, DESC(i), 0x5200);
        writes++;
    }
    for (unsigned i = 0; i < 2048; i++) {
        wr(qts, TLB(i), POOL >> 12);
        writes++;
    }
    for (unsigned i = 0; i < 16; i++) {
        wr(qts, TLB(i), (POOL >> 12) + 256 * i);
        writes++;
    }
    wr(qts, DESC(0), 0x5200);
    wr(qts, EXEC, 0xfffff040);
    wr(qts, CAUSE, 0);
    wr(qts, ENABLE, 0x60000000);
    writes += 4;
    wr(qts, DESC(2), (32 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
    for (unsigned i = 32; i < 2048; i++) {
        wr(qts, TLB(i), i < 56 ? (SCREEN >> 12) + 16 * (i - 32) : POOL >> 12);
        writes++;
    }
    writes++;
    g_assert_cmpuint(writes, ==, 4149);
    g_assert_cmphex(rd(qts, EXEC), ==, 0xfffff000);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_false(qtest_get_irq(qts, LINE));
    qtest_quit(qts);
    g_assert_true(log_lacks("sgi-cobalt-engine"));
}

/* The four 16 MiB windows, and the pool's second view, onto the buffers. */
static void apertures(void)
{
    QTestState *qts = start("");
    uint8_t pixels[4];

    buffers(qts);
    /* A byte, a half word and a word at pixel (515, 130) of the screen. */
    qtest_writeb(qts, APERTURE(2) + (130 << 13) + 515, 0x11);
    qtest_writew(qts, APERTURE(2) + (130 << 13) + 516, 0x3322);
    qtest_writel(qts, APERTURE(2) + (131 << 13) + 510, 0x77665544);
    g_assert_cmphex(byte_at(qts, screen_at(515, 130)), ==, 0x11);
    g_assert_cmphex(byte_at(qts, screen_at(516, 130)), ==, 0x22);
    g_assert_cmphex(byte_at(qts, screen_at(517, 130)), ==, 0x33);
    /* The word crosses a tile column: bytes 510 and 511, then 512 and 513. */
    g_assert_cmphex(byte_at(qts, screen_at(510, 131)), ==, 0x44);
    g_assert_cmphex(byte_at(qts, screen_at(512, 131)), ==, 0x66);
    /* What the engine's tiles hold is what a read sees. */
    qtest_memwrite(qts, screen_at(100, 3), "\xa1\xa2\xa3\xa4", 4);
    g_assert_cmphex(qtest_readl(qts, APERTURE(2) + (3 << 13) + 100), ==,
                    0xa4a3a2a1);
    qtest_memread(qts, screen_at(515, 130), pixels, 3);
    g_assert_cmphex(qtest_readw(qts, APERTURE(2) + (130 << 13) + 515), ==,
                    pixels[0] | pixels[1] << 8);
    /* The pool is flat, and its second view is the same memory. */
    qtest_writel(qts, APERTURE(0) + 0x42010, 0xcafe0001);
    g_assert_cmphex(qtest_readl(qts, POOL + 0x42010), ==, 0xcafe0001);
    g_assert_cmphex(qtest_readl(qts, POOL_FLUSH + 0x42010), ==, 0xcafe0001);
    qtest_writel(qts, POOL_FLUSH + 0x42014, 0xcafe0002);
    g_assert_cmphex(qtest_readl(qts, APERTURE(0) + 0x42014), ==, 0xcafe0002);
    /*
     * Past the screen's three tile columns, and on a buffer with no
     * descriptor, nothing is backed: reads give 0 and the log says so once.
     */
    qtest_writel(qts, APERTURE(2) + 3 * 512, 1);
    g_assert_cmphex(qtest_readl(qts, APERTURE(2) + 3 * 512), ==, 0);
    g_assert_cmphex(qtest_readl(qts, APERTURE(5)), ==, 0);
    qtest_writel(qts, APERTURE(6), 1);
    g_assert_true(log_has("aperture window 2 at 0x600 is not backed"));
    g_assert_true(log_has("aperture window 5 at 0x0 is not backed"));
    qtest_quit(qts);
}

/* Writes of 1 to 8 bytes through a window change only the bytes they name. */
static void aperture_sizes(void)
{
    static const struct {
        unsigned id;
        uint64_t base;      /* physical start of its tiles; 0 for the pool */
        unsigned first_slot;
    } win[] = { { 0, 0, 0 }, { 2, SCREEN, 16 }, { 5, 0x3000000, 64 },
                { 6, 0x4000000, 96 } };
    static const struct {
        unsigned off, size;
        uint64_t val;
    } w[] = {
        { 1, 1, 0x11 }, { 4, 2, 0x2233 }, { 7, 2, 0x4455 },
        { 12, 4, 0x66778899 }, { 21, 4, 0xaabbccdd },
        { 26, 8, 0x0102030405060708ULL }, { 41, 8, 0x1112131415161718ULL },
        /* The tile column edge is at 12 bytes in. */
        { 10, 1, 0xee }, { 11, 1, 0xef }, { 13, 1, 0xf0 }, { 14, 1, 0xf1 },
    };
    const unsigned run = 64, from = 500, row = 3;

    for (unsigned k = 0; k < ARRAY_SIZE(win); k++) {
        QTestState *qts = start("");
        unsigned id = win[k].id;
        uint8_t want[64], got[64];

        buffers(qts);
        if (id >= 5) {
            wr(qts, DESC(id), (win[k].first_slot << 21) | (3 << 14) |
                              (1 << 13) | (2 << 10));
            for (unsigned i = 0; i < 24; i++) {
                wr(qts, TLB(win[k].first_slot + i),
                   (win[k].base >> 12) + 16 * i);
            }
        }
        /* Where a byte of the run is in memory, and in the window. */
        #define PHYS(i) (id == 0 ? POOL + 0x42000 + (i) : \
                         win[k].base + ((uint64_t)(row / 128) * 3 + \
                         (from + (i)) / 512) * 0x10000 + \
                         (row % 128) * 512 + (from + (i)) % 512)
        #define WIN(i) (APERTURE(id) + (id == 0 ? 0x42000 + (i) : \
                        ((uint64_t)row << 13) + from + (i)))
        for (unsigned i = 0; i < run; i++) {
            want[i] = 0xa5;
            qtest_writeb(qts, PHYS(i), 0xa5);
        }
        for (unsigned i = 0; i < ARRAY_SIZE(w); i++) {
            switch (w[i].size) {
            case 1:
                qtest_writeb(qts, WIN(w[i].off), w[i].val);
                break;
            case 2:
                qtest_writew(qts, WIN(w[i].off), w[i].val);
                break;
            case 4:
                qtest_writel(qts, WIN(w[i].off), w[i].val);
                break;
            default:
                qtest_writeq(qts, WIN(w[i].off), w[i].val);
                break;
            }
            for (unsigned b = 0; b < w[i].size; b++) {
                want[w[i].off + b] = w[i].val >> (8 * b);
            }
        }
        for (unsigned i = 0; i < run; i++) {
            got[i] = byte_at(qts, PHYS(i));
        }
        g_assert_cmpmem(got, run, want, run);
        /* Reads of each size see the same bytes. */
        for (unsigned i = 0; i + 8 <= run; i += 8) {
            uint64_t q = qtest_readq(qts, WIN(i));

            g_assert_cmphex(q, ==, ldq_le_p(want + i));
            g_assert_cmphex(qtest_readl(qts, WIN(i + 3)), ==,
                            (uint32_t)ldl_le_p(want + i + 3));
            g_assert_cmphex(qtest_readw(qts, WIN(i + 1)), ==,
                            (uint16_t)lduw_le_p(want + i + 1));
            g_assert_cmphex(qtest_readb(qts, WIN(i + 5)), ==, want[i + 5]);
        }
        #undef PHYS
        #undef WIN
        qtest_quit(qts);
    }
}

static void trace_file(void)
{
    g_autofree char *path = g_strdup_printf("%s/trace", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-global sgi-cobalt-engine.trace=%s "
        "-global sgi-cobalt-engine.trace-aperture-values=2", path);
    QTestState *qts = start(args);
    g_autofree char *text = NULL;
    uint32_t p[32];
    size_t n = fill8(p, 0x21, 0, 0, 2, 2);

    buffers(qts);
    node(qts, 0, p, n, 0);
    go(qts, 0);
    /* A CPU window write is a run, written out by the next register write. */
    qtest_writel(qts, APERTURE(2) + 8, 0x11223344);
    wr(qts, ENABLE, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    /* The guest's writes, the node it queued and where the engine waits. */
    g_assert_true(g_str_has_prefix(text, "# sgi-cobalt-engine trace 3\n"));
    g_assert_nonnull(strstr(text, "\nW 10000 800\n"));
    g_assert_nonnull(strstr(text, "\nN 0 80019 91aa0020 100000 80003020 0 "
                                  "18e84020 21 "));
    g_assert_nonnull(strstr(text, "\nS 80 0\n"));
    g_assert_nonnull(strstr(text, "\nA 2 0 W 1 4 8:11223344\nW 10020 0\n"));
    unlink(path);
}

/* After a long wait a node closed late is still run. */
static void parked_node_after_long_wait(void)
{
    QTestState *qts = start("");
    uint32_t p[32];
    size_t n = fill8(p, 1, 0, 0, 2, 2);

    buffers(qts);
    go(qts, 0);
    step(qts, 50 * 1000 * 1000);
    node(qts, 0, p, n, 0);
    g_assert_true(wait_run(qts, 0));
    qtest_quit(qts);
}

/* A look at the engine's own window is a bad node. */
static void parked_look_at_own_window(void)
{
    QTestState *qts = start("");

    buffers(qts);
    go(qts, 0);
    wr(qts, TLB(0), ENGINE >> 12);
    for (unsigned i = 0; i < 1000 && !log_has("left the packet pool"); i++) {
        g_usleep(5000);
    }
    g_assert_true(log_has("left the packet pool"));
    g_assert_true(log_lacks("while another was running"));
    qtest_quit(qts);
}

static void bad_pool(void)
{
    QTestState *qts = start("");

    buffers(qts);
    /* The pool's tile 3 is past the end of memory. */
    wr(qts, TLB(3), 0xffffff);
    go(qts, 3 * 0x8000);
    g_assert_true(log_has("node outside the packet pool"));
    qtest_quit(qts);
}

static void reset(void)
{
    QTestState *qts = start("");
    uint32_t p[32];
    size_t n = fill8(p, 9, 0, 0, 1, 1);

    qtest_irq_intercept_in(qts, COBALT);
    buffers(qts);
    node(qts, 0, p, n, LINK_INTERRUPT);
    go(qts, 0);
    g_assert_true(qtest_get_irq(qts, LINE));
    qtest_system_reset(qts);
    g_assert_false(qtest_get_irq(qts, LINE));
    g_assert_cmphex(rd(qts, EXEC), ==, 0xfffff000);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_cmphex(rd(qts, ENABLE), ==, 0);
    g_assert_cmphex(rd(qts, TLB(16)), ==, 0);
    g_assert_cmphex(rd(qts, DESC(2)), ==, 0);
    qtest_quit(qts);
}

static void migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    uint32_t p[32];
    size_t n = fill8(p, 3, 4, 4, 6, 5);

    qtest_irq_intercept_in(to, COBALT);
    buffers(from);
    node(from, 0, p, n, LINK_INTERRUPT);
    go(from, 0);
    wr(from, CTX_DUMP, 0x4321);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(rd(to, CAUSE), ==, CAUSE_PACKET | CAUSE_DUMP);
    g_assert_true(qtest_get_irq(to, LINE));
    g_assert_cmphex(rd(to, EXEC), ==, 128 << 12);
    g_assert_cmphex(rd(to, CTX_DUMP), ==, 0x4321);
    g_assert_cmphex(rd(to, DESC(2)), ==, rd(from, DESC(2)));
    g_assert_cmphex(rd(to, TLB(20)), ==, rd(from, TLB(20)));
    g_assert_cmphex(rd(to, ENABLE), ==, CAUSE_PACKET | CAUSE_IDLE);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

/* A waiting engine stays waiting across migration and looks at its node. */
static void migration_parked(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate-parked", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");
    uint32_t p[32];
    size_t n = fill8(p, 3, 4, 4, 6, 5);

    qtest_irq_intercept_in(to, COBALT);
    buffers(from);
    go(from, 0);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    node(to, 0, p, n, LINK_INTERRUPT);
    g_assert_true(wait_run(to, 0));
    g_assert_cmphex(rd(to, CAUSE), ==, CAUSE_PACKET);
    g_assert_true(qtest_get_irq(to, LINE));
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

#define RING 200
#define RING_STEP 8
#define ENGINE_PATH "/machine/engine"

/* A ring of nodes that each fill the whole screen with their own colour. */
static void screen_ring(QTestState *qts)
{
    uint32_t p[32];

    buffers(qts);
    for (unsigned k = 0; k < RING; k++) {
        size_t n = fill8(p, k + 1, 0, 0, 1536, 1024);

        ring_node(qts, RING_STEP * k, RING_STEP * (k + 1), p, n,
                  k == RING - 1 ? LINK_INTERRUPT : 0);
    }
}

/* Start the ring and come back at once, without the wait wr() adds. */
static void start_ring(QTestState *qts)
{
    qtest_writel(qts, ENGINE + EXEC, 0x800);
}

static char *qom_str(QTestState *qts, const char *property)
{
    QDict *rsp = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                           "{'path':%s,'property':%s}}", ENGINE_PATH,
                           property);
    char *value = g_strdup(qdict_get_str(rsp, "return"));

    qobject_unref(rsp);
    return value;
}

static void gpu_property(void)
{
    QTestState *qts = start("");
    g_autofree char *mode = qom_str(qts, "x-gpu");

    g_assert_cmpstr(mode, ==, x_gpu ? x_gpu : "off");
    qtest_quit(qts);
}

/*
 * Hand-assembled boot code: into 32-bit protected mode, wait for a word at
 * 0x608, then read ENABLE for ever, counting reads that differ from the word
 * at 0x60c at 0x600 and all reads at 0x604.
 */
static const uint8_t spin_boot[] = {
    0xfa, 0xfc, 0x2e, 0x66, 0x0f, 0x01, 0x16, 0x68, 0xc0,   /* lgdt */
    0x0f, 0x20, 0xc0, 0x0c, 0x01, 0x0f, 0x22, 0xc0,         /* cr0.pe */
    0x66, 0xea, 0x19, 0xc0, 0xff, 0xff, 0x08, 0x00,         /* ljmp */
    0x66, 0xb8, 0x10, 0x00, 0x8e, 0xd8, 0x8e, 0xc0, 0x8e, 0xd0,
    0xbc, 0x00, 0x80, 0x00, 0x00,
    0x83, 0x3d, 0x08, 0x06, 0x00, 0x00, 0x00, 0x74, 0xf7,   /* wait */
    0xa1, 0x20, 0x00, 0x01, 0xc8,                           /* ENABLE */
    0x3b, 0x05, 0x0c, 0x06, 0x00, 0x00, 0x74, 0x06,
    0xff, 0x05, 0x00, 0x06, 0x00, 0x00,
    0xff, 0x05, 0x04, 0x06, 0x00, 0x00, 0xeb, 0xe5,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,         /* GDT */
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9b, 0xcf, 0x00,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x00,
    0x17, 0x00, 0x50, 0xc0, 0xff, 0xff,
};
#define FLASH_SIZE (512 * 1024)
#define SPIN_BOOT_AT 0x7c000
#define APIC_UP_AT 0x610

/*
 * Run before the wait: enable the local APIC (KVM drops a message sent to a
 * disabled one), set the word at APIC_UP_AT, then the wait, and back.
 */
static const uint8_t apic_up[] = {
    0xc7, 0x05, 0xf0, 0x00, 0xe0, 0xfe, 0xff, 0x01, 0x00, 0x00,
    0xc7, 0x05, 0x10, 0x06, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x83, 0x3d, 0x08, 0x06, 0x00, 0x00, 0x00, 0x74, 0xf7,
    0xe9, 0x0f, 0xff, 0xff, 0xff,
};

static void write_spin_image(const char *path)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);

    memset(image, 0xff, FLASH_SIZE);
    memcpy(image + SPIN_BOOT_AT, spin_boot, sizeof(spin_boot));
    /* The wait at 0x28 becomes a jump to the code at 0x100. */
    memcpy(image + SPIN_BOOT_AT + 0x28, (uint8_t[]){ 0xe9, 0xd3, 0, 0, 0 }, 5);
    memcpy(image + SPIN_BOOT_AT + 0x100, apic_up, sizeof(apic_up));
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));
}

/*
 * A vCPU reading a register while the main loop's timed look of a parked
 * engine runs gets the register, not the re-entrancy guard's dropped access.
 */
static void vcpu_reads_while_parked(void)
{
    g_autofree char *path = g_strdup_printf("%s/spin.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf("-accel tcg -bios %s", path);
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    write_spin_image(path);
    qts = start(args);
    buffers(qts);
    go(qts, 0);
    qtest_writel(qts, 0x60c, rd(qts, ENABLE));
    qtest_writel(qts, 0x608, 1);
    for (unsigned i = 0; i < 500 && qtest_readl(qts, 0x604) < 20000; i++) {
        g_usleep(20000);
    }
    g_assert_cmpuint(qtest_readl(qts, 0x604), >=, 20000);
    g_assert_cmpuint(qtest_readl(qts, 0x600), ==, 0);
    qtest_quit(qts);
    unlink(path);
}

/* The local APIC's interrupt request bytes, as `info lapic` prints them. */
static char *irr(QTestState *qts)
{
    g_autofree char *out = qtest_hmp(qts, "info lapic 0");
    char *line = strstr(out, "IRR\t");
    char *end;

    g_assert_nonnull(line);
    end = strchr(line, '\n');
    g_assert_nonnull(end);
    return g_strstrip(g_strndup(line + 4, end - line - 4));
}

static void assert_irr(QTestState *qts, const char *expect)
{
    g_autofree char *got = NULL;

    /* The pump's delivery follows the stop by a bottom half. */
    for (unsigned i = 0; i < 100; i++) {
        g_free(got);
        got = irr(qts);
        if (!g_strcmp0(got, expect)) {
            return;
        }
        g_usleep(10000);
    }
    g_assert_cmpstr(got, ==, expect);
}

/* An idle stop: start at a node nobody closes, then ring the doorbell. */
static void idle_stop(QTestState *qts)
{
    go(qts, 0);
    wr(qts, DOORBELL, 0x400);
}

/*
 * Under KVM the line ends equal to cause & enable, whether the engine's thread
 * or the pump sets it; a disabled stop sends nothing.
 */
static void kvm_line_follows_the_word(const void *data)
{
    g_autofree char *path = g_strdup_printf("%s/spin-kvm.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-accel kvm -global sgi-cobalt-engine.x-direct-irq=%s "
        "-trace enable=sgi_cobalt_direct_send -bios %s",
        data ? "on" : "off", path);
    QTestState *qts;

    if (!qtest_has_accel("kvm") || access("/dev/kvm", R_OK | W_OK)) {
        qtest_prereq_missing("KVM", "no usable /dev/kvm");
        return;
    }
    write_spin_image(path);
    qts = start(args);
    for (unsigned i = 0; i < 500 && !qtest_readl(qts, APIC_UP_AT); i++) {
        g_usleep(20000);
    }
    g_assert_cmpuint(qtest_readl(qts, APIC_UP_AT), ==, 1);
    qtest_writel(qts, IC_ID, R_COBALT_APIC_ID_ENABLE_MASK);
    qtest_writel(qts, IC_LO(LINE), IC_LEVEL | 0x30);
    buffers(qts);
    idle_stop(qts);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_IDLE);
    assert_irr(qts, "48(level)");
    /* The word falls with the cause; a rise after the wait is a new message. */
    wr(qts, CAUSE, ~CAUSE_IDLE);
    qtest_writel(qts, IC_LO(LINE), IC_LEVEL | 0x31);
    wr(qts, ENABLE, 0);
    g_usleep(5000);
    idle_stop(qts);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_IDLE);
    g_usleep(50000);
    assert_irr(qts, "48(level)");
    wr(qts, ENABLE, CAUSE_IDLE);
    assert_irr(qts, "48(level) 49(level)");
    /* A send without the big lock is the engine's thread, direct. */
    if (data) {
        g_assert_true(log_has("sgi_cobalt_direct_send message to "));
        g_assert_true(log_has("big lock held 0"));
    } else {
        g_autofree char *log = NULL;

        g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
        g_assert_null(strstr(log, "sgi_cobalt_direct_send"));
    }
    qtest_quit(qts);
    unlink(path);
}

/*
 * Another thread (a second vCPU's stand-in) kicks the doorbell while a vCPU
 * polls ENABLE: no poll is refused as re-entrant.
 */
static void smp_polls(const char *machine, const char *smp)
{
    g_autofree char *path = g_strdup_printf("%s/spin-smp.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf("-accel tcg -smp %s -bios %s", smp,
                                            path);
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    write_spin_image(path);
    machine_name = machine;
    qts = start(args);
    machine_name = "visws320";
    buffers(qts);
    go(qts, 0);
    qtest_writel(qts, 0x60c, rd(qts, ENABLE));
    qtest_writel(qts, 0x608, 1);
    for (unsigned i = 0; i < 3000; i++) {
        qtest_writel(qts, ENGINE + DOORBELL, 0x400);
        if (i % 50 == 0) {
            g_usleep(1000);
        }
    }
    for (unsigned i = 0; i < 500 && qtest_readl(qts, 0x604) < 20000; i++) {
        g_usleep(20000);
    }
    g_assert_cmpuint(qtest_readl(qts, 0x604), >=, 20000);
    g_assert_cmpuint(qtest_readl(qts, 0x600), ==, 0);
    qtest_quit(qts);
    unlink(path);
}

static void smp2_polls(void)
{
    smp_polls("visws320", "2");
}

static void smp4_polls(void)
{
    smp_polls("visws540", "4");
}

/* Stopping the guest waits for the thread: every node is back by then. */
static void worker_stop(void)
{
    QTestState *qts = start("");

    screen_ring(qts);
    start_ring(qts);
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    for (unsigned k = 0; k < RING; k++) {
        g_assert_cmphex(qtest_readl(qts, POOL + RING_STEP * k * 32) &
                        LINK_OWNED, ==, 0);
    }
    g_assert_cmphex(byte_at(qts, screen_at(1535, 1023)), ==, RING);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_PACKET);
    qtest_quit(qts);
}

/* A migration that stops the guest while the thread draws waits for it. */
static void worker_migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate-worker", tmp_dir);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    qtest_irq_intercept_in(to, COBALT);
    screen_ring(from);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    start_ring(from);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(rd(to, CAUSE), ==, CAUSE_PACKET);
    g_assert_true(qtest_get_irq(to, LINE));
    g_assert_cmphex(rd(to, EXEC), ==, (RING_STEP * RING) << 12);
    for (unsigned k = 0; k < RING; k++) {
        g_assert_cmphex(qtest_readl(to, POOL + RING_STEP * k * 32) &
                        LINK_OWNED, ==, 0);
    }
    g_assert_cmphex(byte_at(to, screen_at(0, 0)), ==, RING);
    g_assert_cmphex(byte_at(to, screen_at(1535, 1023)), ==, RING);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

/* A reset waits for the thread, then nothing of the old walk is left. */
static void worker_reset(void)
{
    QTestState *qts = start("");
    uint8_t marker = 0xee;

    qtest_irq_intercept_in(qts, COBALT);
    screen_ring(qts);
    start_ring(qts);
    qtest_system_reset(qts);
    g_assert_false(qtest_get_irq(qts, LINE));
    g_assert_cmphex(rd(qts, EXEC), ==, 0xfffff000);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_cmphex(rd(qts, ENABLE), ==, 0);
    qtest_memwrite(qts, screen_at(0, 0), &marker, 1);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_cmphex(byte_at(qts, screen_at(0, 0)), ==, 0xee);
    qtest_quit(qts);
}

/*
 * x-gpu=gpu: the 3D triangle back end on the engine's thread. The tests run
 * on a software adapter unless the caller sets SGI_GPU (main), and compare the
 * guest's memory with what the CPU reference leaves.
 */
#define TRIS 48
#define TILE_BYTES 0x10000

typedef struct GpuStats {
    uint64_t recorded, cpu, batches, loaded, reused, written_back;
} GpuStats;

static GpuStats gpu_stats(QTestState *qts)
{
    g_autofree char *text = qom_str(qts, "x-gpu-stats");
    GpuStats st;

    g_assert_cmpint(sscanf(text, "recorded=%" SCNu64 " cpu=%" SCNu64
                           " batches=%" SCNu64 " loaded=%" SCNu64
                           " reused=%" SCNu64 " written-back=%" SCNu64,
                           &st.recorded, &st.cpu, &st.batches, &st.loaded,
                           &st.reused, &st.written_back), ==, 6);
    return st;
}

/* One counter of x-gpu-phases by name. */
static uint64_t gpu_phase(QTestState *qts, const char *name)
{
    g_autofree char *text = qom_str(qts, "x-gpu-phases");
    g_autofree char *all = g_strdup_printf(" %s", text);
    g_autofree char *key = g_strdup_printf(" %s=", name);
    const char *at = strstr(all, key);

    g_assert_nonnull(at);
    return g_ascii_strtoull(at + strlen(key), NULL, 10);
}

/*
 * Start a machine with x-gpu=mode in the environment env, and say whether it
 * realized. What it printed goes to *err.
 */
static bool machine_realizes_with(char **env, const char *mode,
                                  const char *extra, char **err)
{
    g_autofree char *cmd = g_strdup_printf(
        "%s -display none -serial none -monitor stdio -machine visws320 "
        "-nic none -S -global sgi-cobalt-engine.x-gpu=%s %s",
        qtest_qemu_binary(NULL), mode, extra);
    g_auto(GStrv) argv = NULL;
    GString *text = g_string_new("");
    char buf[512];
    ssize_t n;
    GPid pid;
    int in, out, status;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, env,
        G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL,
        &pid, &in, NULL, &out, NULL));
    /* A machine that realized answers quit; one that did not has exited. */
    if (write(in, "quit\n", 5) < 0) {
        /* already gone */
    }
    close(in);
    while ((n = read(out, buf, sizeof(buf))) > 0) {
        g_string_append_len(text, buf, n);
    }
    close(out);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    *err = g_string_free(text, false);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool machine_realizes(char **env, const char *mode, char **err)
{
    return machine_realizes_with(env, mode, "", err);
}

static bool need_gpu(void)
{
    static int available = -1;

    if (available < 0) {
        g_autofree char *err = NULL;
        g_auto(GStrv) env = g_get_environ();

        available = machine_realizes(env, "gpu", &err);
    }
    if (!available) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
        return false;
    }
    return true;
}

/* The GPU back end is never silently replaced by the CPU. */
static void gpu_refusals(void)
{
    g_auto(GStrv) env = g_get_environ();
    g_autofree char *err = NULL;

    /* off, in any case, is named in the error, not left to the open's. */
    for (const char *off = "off"; ; off = "OFF") {
        env = g_environ_setenv(env, "SGI_GPU", off, true);
        g_assert_false(machine_realizes(env, "gpu", &err));
        g_assert_nonnull(strstr(err, "x-gpu=gpu: SGI_GPU=off disables the GPU "
                                     "back end"));
        g_free(err);
        if (!strcmp(off, "OFF")) {
            break;
        }
    }

    /* No Vulkan driver to find: no adapter opens. */
    env = g_environ_setenv(env, "SGI_GPU", "software", true);
    env = g_environ_setenv(env, "VK_ICD_FILENAMES", "/nonexistent.json", true);
    env = g_environ_setenv(env, "VK_DRIVER_FILES", "/nonexistent.json", true);
    /* The engine's automatic choice falls back to GL, which opens here. */
    env = g_environ_setenv(env, "WGPU_BACKEND", "vulkan", true);
    g_assert_false(machine_realizes(env, "gpu", &err));
    g_assert_nonnull(strstr(err, "no usable GPU"));
    g_free(err);

    /* An SGI_GPU that is neither off nor software is an error, not a no-op. */
    env = g_environ_setenv(env, "SGI_GPU", "hardware", true);
    g_assert_false(machine_realizes(env, "gpu", &err));
    g_assert_nonnull(strstr(err, "SGI_GPU=hardware: the only value is "
                                 "`software`"));
    g_free(err);
    env = g_environ_setenv(env, "SGI_GPU", "software", true);

    /* x-gpu=off does not need an adapter. */
    g_assert_true(machine_realizes(env, "off", &err));
    g_free(err);

    /* "on" was the thread without the GPU: the CPU engine always has one. */
    g_assert_false(machine_realizes(env, "on", &err));
    g_free(err);
    g_assert_false(machine_realizes(env, "maybe", &err));
}

/* Mesa's lavapipe Vulkan driver, or NULL where it is not installed. */
static char *lavapipe_icd(void)
{
    const char *dirs[] = { "/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d" };

    for (int i = 0; i < G_N_ELEMENTS(dirs); i++) {
        GDir *dir = g_dir_open(dirs[i], 0, NULL);
        const char *name;

        while (dir && (name = g_dir_read_name(dir))) {
            if (g_str_has_prefix(name, "lvp_icd") &&
                g_str_has_suffix(name, ".json")) {
                char *path = g_build_filename(dirs[i], name, NULL);

                g_dir_close(dir);
                return path;
            }
        }
        if (dir) {
            g_dir_close(dir);
        }
    }
    return NULL;
}

/*
 * With lavapipe the only driver and no SGI_GPU, x-gpu=gpu is refused with a
 * message that says how to proceed; SGI_GPU=software is the one way to use it.
 */
static void gpu_software_is_refused(void)
{
    g_autofree char *icd = lavapipe_icd();
    g_auto(GStrv) env = g_get_environ();
    g_autofree char *err = NULL;

    if (!icd) {
        qtest_prereq_missing("LAVAPIPE", "no lavapipe Vulkan driver is "
                             "installed");
        return;
    }
    env = g_environ_unsetenv(env, "SGI_GPU");
    env = g_environ_setenv(env, "VK_ICD_FILENAMES", icd, true);
    env = g_environ_setenv(env, "VK_DRIVER_FILES", icd, true);
    g_assert_false(machine_realizes(env, "gpu", &err));
    g_assert_nonnull(strstr(err, "software renderer"));
    g_assert_nonnull(strstr(err, "x-gpu=off"));
    g_assert_nonnull(strstr(err, "SGI_GPU=software"));
    g_free(err);

    env = g_environ_setenv(env, "SGI_GPU", "software", true);
    g_assert_true(machine_realizes(env, "gpu", &err));
    g_free(err);
    env = g_environ_setenv(env, "SGI_GPU", "SOFTWARE", true);
    g_assert_true(machine_realizes(env, "gpu", &err));
}

/* A ring of TRIS nodes, each a triangle on its own square of the first tile. */
static void triangle_ring(QTestState *qts, uint32_t *p)
{
    buffers(qts);
    for (unsigned k = 0; k < TRIS; k++) {
        size_t n = shaded_triangle(p, 4 + 14 * (k % 8), 4 + 14 * (k / 8));

        ring_node(qts, RING_STEP * k, RING_STEP * (k + 1), p, n,
                  k == TRIS - 1 ? LINK_INTERRUPT : 0);
    }
}

static void tile(QTestState *qts, uint8_t *buf)
{
    qtest_memread(qts, SCREEN, buf, TILE_BYTES);
}

/*
 * The same ring of triangles on the GPU back end and the CPU reference
 * leaves the same memory, and every triangle was a kernel's.
 */
static void gpu_draws_like_the_cpu(void)
{
    g_autofree uint8_t *want = g_malloc(TILE_BYTES);
    g_autofree uint8_t *got = g_malloc(TILE_BYTES);
    g_autofree char *adapter = NULL;
    QTestState *cpu, *gpu_qts;
    uint32_t p[64];
    GpuStats st;

    if (!need_gpu()) {
        return;
    }
    cpu = start_mode("off", "");
    gpu_qts = start_mode("gpu", "");
    for (QTestState *qts = cpu; qts; qts = qts == cpu ? gpu_qts : NULL) {
        triangle_ring(qts, p);
        start_ring(qts);
        settle(qts);
        g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_PACKET);
    }
    tile(cpu, want);
    tile(gpu_qts, got);
    g_assert_cmphex(pixel32(cpu, 4, 4), ==, 0xff0000ff);
    g_assert_cmpmem(got, TILE_BYTES, want, TILE_BYTES);
    st = gpu_stats(gpu_qts);
    g_assert_cmpuint(st.recorded, ==, TRIS);
    g_assert_cmpuint(st.cpu, ==, 0);
    g_assert_cmpuint(st.written_back, >, 0);
    /* The phase counters agree with the stats: pages, bytes, closed batches. */
    g_assert_cmpuint(gpu_phase(gpu_qts, "pages"), ==, st.loaded + st.reused);
    g_assert_cmpuint(gpu_phase(gpu_qts, "bytes_up"), ==, st.loaded * 4096);
    g_assert_cmpuint(gpu_phase(gpu_qts, "bytes_down"), >, 0);
    g_assert_cmpuint(gpu_phase(gpu_qts, "close_hazard") +
                     gpu_phase(gpu_qts, "close_buffers") +
                     gpu_phase(gpu_qts, "close_full") +
                     gpu_phase(gpu_qts, "close_engine") +
                     gpu_phase(gpu_qts, "close_settle") +
                     gpu_phase(gpu_qts, "close_table"), ==, st.batches);
    adapter = qom_str(gpu_qts, "x-gpu-adapter");
    g_assert_cmpstr(adapter, !=, "");
    g_test_message("adapter: %s", adapter);
    qtest_quit(cpu);
    qtest_quit(gpu_qts);
}

/*
 * A store the CPU makes to a page the GPU holds, between two batches, is
 * not overwritten by the second batch's write-back of that page. The
 * engine's own write-back, which the log reports too, is not uploaded again.
 */
static void gpu_sees_cpu_stores(void)
{
    g_autofree uint8_t *want = g_malloc(TILE_BYTES);
    g_autofree uint8_t *got = g_malloc(TILE_BYTES);
    const uint32_t marker = cpu_to_le32(0xdeadbeef);
    QTestState *cpu, *gpu_qts;
    GpuStats one = {}, two = {}, three = {};
    uint32_t a[64], b[64];
    size_t na, nb;

    if (!need_gpu()) {
        return;
    }
    na = shaded_triangle(a, 4, 4);
    nb = shaded_triangle(b, 30, 2);
    cpu = start_mode("off", "");
    gpu_qts = start_mode("gpu", "");
    for (QTestState *qts = cpu; qts; qts = qts == cpu ? gpu_qts : NULL) {
        buffers(qts);
        node(qts, 0, a, na, 0);
        go(qts, 0);
        if (qts == gpu_qts) {
            one = gpu_stats(qts);
        }
        /* Row 1 is in the page of rows 0 to 7, which both triangles reach. */
        qtest_memwrite(qts, screen_at(4 * 60, 1), &marker, 4);
        node(qts, 128, b, nb, 0);
        go(qts, 128);
        if (qts == gpu_qts) {
            two = gpu_stats(qts);
        }
        node(qts, 256, b, nb, 0);
        go(qts, 256);
        if (qts == gpu_qts) {
            three = gpu_stats(qts);
        }
    }
    g_assert_cmphex(pixel32(gpu_qts, 60, 1), ==, 0xdeadbeef);
    g_assert_cmphex(pixel32(gpu_qts, 30, 2), ==, 0xff0000ff);
    tile(cpu, want);
    tile(gpu_qts, got);
    g_assert_cmpmem(got, TILE_BYTES, want, TILE_BYTES);

    g_assert_cmpuint(one.recorded, ==, 1);
    g_assert_cmpuint(two.recorded, ==, 2);
    g_assert_cmpuint(three.recorded, ==, 3);
    g_assert_cmpuint(one.cpu + two.cpu + three.cpu, ==, 0);
    /* Batch 2 reloaded the stored page; batch 3 had nothing new to load. */
    g_assert_cmpuint(two.loaded, >, one.loaded);
    g_assert_cmpuint(three.loaded, ==, two.loaded);
    g_assert_cmpuint(three.reused, >, two.reused);
    qtest_quit(cpu);
    qtest_quit(gpu_qts);
}

/* Wait, without settling, until the ring's finish node has raised its stop. */
static void wait_stop(QTestState *qts)
{
    for (unsigned i = 0; i < 6000; i++) {
        if (rd(qts, CAUSE) & CAUSE_PACKET) {
            return;
        }
        g_usleep(10000);
    }
    g_assert_not_reached();
}

/* x-gpu=gpu is lazy: a stop precedes the pixels, a window read lands them */
static void gpu_lazy_writeback(void)
{
    g_autofree uint8_t *want = g_malloc(TILE_BYTES);
    g_autofree uint8_t *got = g_malloc(TILE_BYTES);
    QTestState *cpu, *qts;
    uint32_t p[64], v;

    if (!need_gpu()) {
        return;
    }
    cpu = start_mode("off", "");
    qts = start_mode("gpu", "");
    triangle_ring(cpu, p);
    start_ring(cpu);
    settle(cpu);
    triangle_ring(qts, p);
    start_ring(qts);
    wait_stop(qts);
    /* The stop is out and the pixel is not in RAM: the pinned model choice. */
    g_assert_cmphex(pixel32(qts, 4, 4), !=, 0xff0000ff);
    /* The window's read finds the pixel, as after a finish on hardware. */
    qtest_memread(qts, APERTURE(2) + 4 * 0x2000 + 4 * 4, &v, 4);
    g_assert_cmphex(le32_to_cpu(v), ==, 0xff0000ff);
    g_assert_cmphex(pixel32(qts, 4, 4), ==, 0xff0000ff);
    /* A stop writes back what no one looked at. */
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    tile(cpu, want);
    tile(qts, got);
    g_assert_cmpmem(got, TILE_BYTES, want, TILE_BYTES);
    g_assert_cmpuint(gpu_stats(qts).cpu, ==, 0);
    qtest_quit(cpu);
    qtest_quit(qts);
}

/* A reset forgets the pool: a store made after it is not drawn over. */
static void gpu_reset(void)
{
    const uint32_t marker = cpu_to_le32(0xdeadbeef);
    QTestState *qts;
    uint32_t a[64], b[64];
    size_t na, nb;
    GpuStats before, after;

    if (!need_gpu()) {
        return;
    }
    na = shaded_triangle(a, 4, 4);
    nb = shaded_triangle(b, 30, 2);
    qts = start_mode("gpu", "");
    buffers(qts);
    node(qts, 0, a, na, 0);
    go(qts, 0);
    before = gpu_stats(qts);
    g_assert_cmpuint(before.recorded, ==, 1);

    qtest_system_reset(qts);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_cmpuint(gpu_stats(qts).batches, ==, before.batches);
    qtest_memwrite(qts, screen_at(4 * 60, 1), &marker, 4);
    buffers(qts);
    node(qts, 128, b, nb, 0);
    go(qts, 128);
    after = gpu_stats(qts);
    g_assert_cmpuint(after.recorded, ==, before.recorded + 1);
    g_assert_cmpuint(after.cpu, ==, 0);
    g_assert_cmphex(pixel32(qts, 60, 1), ==, 0xdeadbeef);
    g_assert_cmphex(pixel32(qts, 30, 2), ==, 0xff0000ff);
    qtest_quit(qts);
}

/* Stopping the guest waits for the thread and the batch it holds. */
static void gpu_stop(void)
{
    g_autofree uint8_t *want = g_malloc(TILE_BYTES);
    g_autofree uint8_t *got = g_malloc(TILE_BYTES);
    QTestState *cpu, *gpu_qts;
    uint32_t p[64];

    if (!need_gpu()) {
        return;
    }
    cpu = start_mode("off", "");
    gpu_qts = start_mode("gpu", "");
    for (QTestState *qts = cpu; qts; qts = qts == cpu ? gpu_qts : NULL) {
        triangle_ring(qts, p);
        start_ring(qts);
        qtest_qmp_assert_success(qts, "{'execute':'stop'}");
        for (unsigned k = 0; k < TRIS; k++) {
            g_assert_cmphex(qtest_readl(qts, POOL + RING_STEP * k * 32) &
                            LINK_OWNED, ==, 0);
        }
    }
    tile(cpu, want);
    tile(gpu_qts, got);
    g_assert_cmpmem(got, TILE_BYTES, want, TILE_BYTES);
    g_assert_cmpuint(gpu_stats(gpu_qts).recorded, ==, TRIS);
    qtest_quit(cpu);
    qtest_quit(gpu_qts);
}

/*
 * A migration after a batch: the destination, with an empty pool, draws
 * over the source's pixels and its CPU store.
 */
static void gpu_migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate-gpu", tmp_dir);
    const uint32_t marker = cpu_to_le32(0xdeadbeef);
    QTestState *from, *to;
    uint32_t a[64], b[64];
    size_t na, nb;

    if (!need_gpu()) {
        return;
    }
    na = shaded_triangle(a, 4, 4);
    nb = shaded_triangle(b, 30, 2);
    from = start_mode("gpu", "");
    to = start_mode("gpu", "-incoming defer");
    buffers(from);
    node(from, 0, a, na, 0);
    go(from, 0);
    qtest_memwrite(from, screen_at(4 * 60, 1), &marker, 4);
    g_assert_cmpuint(gpu_stats(from).recorded, ==, 1);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(pixel32(to, 4, 4), ==, 0xff0000ff);
    g_assert_cmphex(pixel32(to, 60, 1), ==, 0xdeadbeef);
    g_assert_cmpuint(gpu_stats(to).recorded, ==, 0);
    node(to, 128, b, nb, 0);
    go(to, 128);
    g_assert_cmpuint(gpu_stats(to).recorded, ==, 1);
    g_assert_cmpuint(gpu_stats(to).cpu, ==, 0);
    g_assert_cmphex(pixel32(to, 4, 4), ==, 0xff0000ff);
    g_assert_cmphex(pixel32(to, 60, 1), ==, 0xdeadbeef);
    g_assert_cmphex(pixel32(to, 30, 2), ==, 0xff0000ff);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

static void wait_status(QTestState *qts, const char *want)
{
    for (unsigned tries = 0; tries < 200; tries++) {
        QDict *resp = qtest_qmp(qts, "{'execute': 'query-status'}");
        const char *status = qdict_get_str(qdict_get_qdict(resp, "return"),
                                           "status");
        bool done = !strcmp(status, want);

        qobject_unref(resp);
        if (done) {
            return;
        }
        qtest_clock_step(qts, 1000000);
        g_usleep(10000);
    }
    g_assert_not_reached();
}

static unsigned count_of(const char *path, const char *text)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    for (const char *at = contents; (at = strstr(at, text)); at++) {
        n++;
    }
    return n;
}

/* A GPU failure in a batch stops the machine, once, and a reset keeps it so. */
static void gpu_fault_case(unsigned kind)
{
    static const char *const text[] = { "", "refused the submission",
                                        "wait for GPU: Timeout",
                                        "wgpu device lost" };
    g_autofree char *errs = g_strdup_printf("%s/stderr-%u", tmp_dir, serial++);
    g_autofree char *redirect = g_strdup_printf("2>%s", errs);
    g_autofree char *adapter = NULL;
    uint32_t a[64], b[64];
    size_t na, nb;
    QTestState *qts;

    na = shaded_triangle(a, 4, 4);
    nb = shaded_triangle(b, 30, 2);
    qts = start_mode("gpu", redirect);
    adapter = qom_str(qts, "x-gpu-adapter");
    buffers(qts);
    node(qts, 0, a, na, 0);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': %s, 'property': 'x-test-gpu-fault', 'value': %u}}",
        ENGINE_PATH, kind);
    go(qts, 0);
    wait_status(qts, "internal-error");

    g_assert_cmpuint(count_of(errs, "stopping the machine"), ==, 1);
    g_assert_cmpuint(count_of(errs, adapter), >=, 1);
    g_assert_cmpuint(count_of(errs, text[kind]), >=, 1);
    if (kind != 3) {
        g_assert_cmpuint(count_of(errs, "failed in a 3D draw batch"), ==, 1);
    }
    /* The batch was lost, and a later one does not run, on the CPU either. */
    g_assert_cmphex(rd(qts, CAUSE), ==, 0xffffffff);
    node(qts, 128, b, nb, 0);
    go(qts, 128);
    g_assert_cmphex(pixel32(qts, 4, 4), ==, 0);
    g_assert_cmphex(pixel32(qts, 30, 2), ==, 0);

    /* A reset leaves the engine faulted: the first access stops it again. */
    qtest_system_reset(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    g_assert_cmphex(rd(qts, CAUSE), ==, 0xffffffff);
    wait_status(qts, "internal-error");
    g_assert_cmpuint(count_of(errs, "stopping the machine"), ==, 2);
    qtest_quit(qts);
}

/* The device is lost with no batch in flight, and then with the VM paused. */
static void gpu_loss_without_a_batch(void)
{
    g_autofree char *errs = g_strdup_printf("%s/stderr-%u", tmp_dir, serial++);
    g_autofree char *redirect = g_strdup_printf("2>%s", errs);
    uint32_t a[64];
    size_t na = shaded_triangle(a, 4, 4);
    QTestState *qts;

    if (!need_gpu()) {
        return;
    }
    qts = start_mode("gpu", redirect);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': %s, 'property': 'x-test-gpu-fault', 'value': 4}}",
        ENGINE_PATH);
    wait_status(qts, "internal-error");
    g_assert_cmpuint(count_of(errs, "stopping the machine"), ==, 1);
    g_assert_cmpuint(count_of(errs, "device lost"), >=, 1);
    qtest_quit(qts);

    /* A fault that comes while paused stops the machine when it runs again. */
    qts = start_mode("gpu", "");
    buffers(qts);
    node(qts, 0, a, na, 0);
    qtest_qmp_assert_success(qts, "{'execute': 'stop'}");
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': %s, 'property': 'x-test-gpu-fault', 'value': 1}}",
        ENGINE_PATH);
    go(qts, 0);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0xffffffff);
    wait_status(qts, "paused");
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    wait_status(qts, "internal-error");
    qtest_quit(qts);
}

static void gpu_fault_stops_the_machine(void)
{
    if (!need_gpu()) {
        return;
    }
    for (unsigned kind = 1; kind <= 3; kind++) {
        gpu_fault_case(kind);
    }
}

/* A primitive the GPU has no kernel for stops the machine, naming it. */
static void gpu_declined_stops_the_machine(void)
{
    g_autofree char *errs = g_strdup_printf("%s/stderr-%u", tmp_dir, serial++);
    g_autofree char *redirect = g_strdup_printf("2>%s", errs);
    QTestState *qts;
    GpuStats st;
    uint32_t p[64];
    size_t n;

    if (!need_gpu()) {
        return;
    }
    /* The occlusion count on: a batch has no verdict, so no kernel takes it. */
    p[0] = 0x936ae020;
    p[1] = 1 << 27;
    n = 2 + shaded_triangle(p + 2, 4, 4);
    qts = start_mode("gpu", redirect);
    buffers(qts);
    node(qts, 0, p, n, 0);
    go(qts, 0);
    wait_status(qts, "internal-error");
    st = gpu_stats(qts);
    g_assert_cmpuint(st.cpu, ==, 0);
    g_assert_cmpuint(st.recorded, ==, 0);
    g_assert_cmphex(pixel32(qts, 4, 4), ==, 0);
    g_assert_cmphex(qtest_readl(qts, POOL) & LINK_OWNED, !=, 0);
    g_assert_cmpuint(count_of(errs, "stopping the machine"), ==, 1);
    g_assert_cmpuint(count_of(errs, "does not draw a 3D triangle under an "
                                    "occlusion count"), ==, 1);
    g_assert_cmpuint(count_of(errs, "restart with x-gpu=off"), ==, 1);
    qtest_quit(qts);
}

/*
 * The pool window as RAM: a driver writes a node's body through the node view
 * and rings it with a 4-byte store of the link word through the flush view.
 */
static void bell(QTestState *qts, uint32_t pos, uint32_t next,
                 const uint32_t *words, size_t n, uint32_t flags)
{
    uint64_t base = (uint64_t)pos * 32;
    uint32_t link = LINK_OWNED | flags | (((n * 4 + 31) / 32) << 3) |
                    (next << 12);

    for (size_t i = 0; i < n; i++) {
        qtest_writel(qts, APERTURE(0) + base + 0x20 + 4 * i, words[i]);
    }
    qtest_writel(qts, POOL_FLUSH + base, link);
}

static uint64_t ram_stat(QTestState *qts, const char *key)
{
    g_autofree char *text = qom_str(qts, "x-ram-window-stats");
    g_autofree char *pat = g_strdup_printf("%s=", key);
    const char *at = strstr(text, pat);

    g_assert_nonnull(at);
    return g_ascii_strtoull(at + strlen(pat), NULL, 10);
}

static bool owned(QTestState *qts, uint32_t pos)
{
    return qtest_readl(qts, POOL + (uint64_t)pos * 32) & LINK_OWNED;
}

static uint8_t px(QTestState *qts, unsigned x, unsigned y)
{
    return byte_at(qts, screen_at(x, y));
}

/*
 * A register read comes from the page, whatever its width, and never reaches
 * the device; a write still does, and shows in the next read at once.
 */
static void register_page(void)
{
    QTestState *qts = start("");
    uint32_t p[32];
    size_t n = fill8(p, 1, 0, 0, 2, 2);

    buffers(qts);
    node(qts, 0, p, n, LINK_INTERRUPT);
    go(qts, 0);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_PACKET);
    g_assert_cmphex(qtest_readb(qts, ENGINE + CAUSE + 3), ==, 0x40);
    g_assert_cmphex(qtest_readw(qts, ENGINE + CAUSE + 2), ==, 0x4000);
    g_assert_cmphex(qtest_readq(qts, ENGINE + ENABLE) & 0xffffffff, ==,
                    CAUSE_PACKET | CAUSE_IDLE);
    qtest_writel(qts, ENGINE + 0x18100, 0xcafe);
    g_assert_cmphex(rd(qts, 0x18100), ==, 0xcafe);
    qtest_writel(qts, ENGINE + CAUSE, 0);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0);
    g_assert_cmpuint(ram_stat(qts, "reg-reads"), ==, 0);
    qtest_system_reset(qts);
    g_assert_cmphex(rd(qts, 0x18100), ==, 0);
    g_assert_cmphex(rd(qts, EXEC), ==, 0xfffff000);
    qtest_quit(qts);
}

/* No window queues a store: nothing would order it before a RAM doorbell. */
static void no_coalescing(void)
{
    QTestState *qts = start("");

    g_assert_cmpuint(ram_stat(qts, "coalesced"), ==, 0);
    qtest_quit(qts);
}

/*
 * Rung tail first, a node keeps its bit; the head's doorbell consumes all
 * three in order.
 */
static void ram_tail_first(void)
{
    QTestState *qts = start("");
    uint32_t p[3][32];
    size_t n[3];

    for (unsigned k = 0; k < 3; k++) {
        n[k] = fill8(p[k], k + 1, 0, 0, 2, 2);
    }
    buffers(qts);
    go(qts, 0);
    bell(qts, 256, 384, p[2], n[2], 0);
    bell(qts, 128, 256, p[1], n[1], 0);
    settle(qts);
    g_assert_true(owned(qts, 256));
    g_assert_true(owned(qts, 128));
    g_assert_cmphex(px(qts, 0, 0), ==, 0);
    bell(qts, 0, 128, p[0], n[0], 0);
    settle(qts);
    g_assert_cmpuint(ram_stat(qts, "trapped"), ==, 0);
    /* Link order: the tail's colour is last. */
    g_assert_cmphex(px(qts, 0, 0), ==, 3);
    g_assert_false(owned(qts, 0) || owned(qts, 128) || owned(qts, 256));
    qtest_quit(qts);
}

/* A link store through the flush view reaches no device; polling finds it. */
static void ram_doorbell_is_a_plain_store(void)
{
    QTestState *qts = start("");
    uint32_t p[32];
    size_t n = fill8(p, 5, 0, 0, 2, 2);

    buffers(qts);
    go(qts, 0);
    bell(qts, 0, 128, p, n, 0);
    g_assert_true(wait_run(qts, 0));
    g_assert_cmphex(px(qts, 0, 0), ==, 5);
    g_assert_cmpuint(ram_stat(qts, "bells"), ==, 0);
    g_assert_cmpuint(ram_stat(qts, "trapped"), ==, 0);
    qtest_quit(qts);
}

/* A stopped engine consumes nothing: only a start runs what was rung. */
static void ram_stopped_engine(void)
{
    QTestState *qts = start("");
    uint32_t p[3][32];
    size_t n[3];

    for (unsigned k = 0; k < 3; k++) {
        n[k] = fill8(p[k], k + 1, 0, 0, 2, 2);
    }
    buffers(qts);
    go(qts, 0);
    wr(qts, DOORBELL, 0x400);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_IDLE);
    for (unsigned k = 0; k < 3; k++) {
        bell(qts, 128 * k, 128 * (k + 1), p[k], n[k], 0);
        settle(qts);
        g_assert_true(owned(qts, 128 * k));
    }
    g_assert_cmphex(px(qts, 0, 0), ==, 0);
    go(qts, 0);
    g_assert_cmphex(px(qts, 0, 0), ==, 3);
    g_assert_false(owned(qts, 0) || owned(qts, 128) || owned(qts, 256));
    qtest_quit(qts);
}

/*
 * A finish node clears its bit only after the draws before it; a stopped
 * engine keeps a sync node's.
 */
static void ram_finish_and_sync(void)
{
    QTestState *qts = start("");
    uint32_t p[3][32];
    size_t n[3];

    n[0] = fill8(p[0], 1, 0, 0, 2, 2);
    n[1] = fill8(p[1], 2, 4, 4, 6, 6);
    n[2] = fill8(p[2], 3, 8, 8, 10, 10);
    buffers(qts);
    go(qts, 0);
    bell(qts, 256, 384, p[2], n[2], 0);
    bell(qts, 128, 256, p[1], n[1], LINK_INTERRUPT);
    g_assert_true(owned(qts, 128));
    g_assert_true(owned(qts, 256));
    bell(qts, 0, 128, p[0], n[0], 0);
    settle(qts);
    /* No register read: the node view alone shows the draws are done. */
    g_assert_false(owned(qts, 128));
    g_assert_cmphex(px(qts, 0, 0), ==, 1);
    g_assert_cmphex(px(qts, 4, 4), ==, 2);
    settle(qts);
    g_assert_cmphex(rd(qts, CAUSE), ==, CAUSE_PACKET);
    /* The engine stopped there: the tail waits for a start, bit set. */
    g_assert_cmphex(px(qts, 8, 8), ==, 0);
    g_assert_true(owned(qts, 256));
    go(qts, 256);
    g_assert_cmphex(px(qts, 8, 8), ==, 3);
    bell(qts, 512, 640, p[0], n[0], LINK_SYNC);
    settle(qts);
    g_assert_true(owned(qts, 512));
    qtest_quit(qts);
}

/* A node reused after its bit cleared is drawn once as each body. */
static void ram_reuse_after_clear(void)
{
    QTestState *qts = start("");
    uint32_t a[32], b[32];
    size_t na = fill8(a, 1, 0, 0, 2, 2), nb = fill8(b, 2, 8, 8, 10, 10);

    buffers(qts);
    go(qts, 0);
    bell(qts, 0, 128, a, na, 0);
    settle(qts);
    g_assert_false(owned(qts, 0));
    /* The engine waits at the next node: the new body waits for a start. */
    bell(qts, 0, 128, b, nb, 0);
    settle(qts);
    g_assert_true(owned(qts, 0));
    go(qts, 0);
    g_assert_false(owned(qts, 0));
    g_assert_cmphex(px(qts, 0, 0), ==, 1);
    g_assert_cmphex(px(qts, 8, 8), ==, 2);
    qtest_quit(qts);
}

/* A reset leaves no entries behind and the engine runs again. */
static void ram_reset(void)
{
    QTestState *qts = start("");
    uint32_t a[32];
    size_t na = fill8(a, 5, 0, 0, 2, 2);

    buffers(qts);
    go(qts, 0);
    bell(qts, 0, 128, a, na, 0);
    qtest_system_reset(qts);
    g_assert_cmphex(rd(qts, EXEC), ==, 0xfffff000);
    buffers(qts);
    go(qts, 0);
    bell(qts, 0, 128, a, na, 0);
    settle(qts);
    g_assert_false(owned(qts, 0));
    g_assert_cmphex(px(qts, 0, 0), ==, 5);
    qtest_quit(qts);
}

/*
 * A GPU fault stops the machine. The finish node may have completed first: a
 * lazy marker is published once its batch is sealed, before it is submitted.
 */
static void ram_gpu_fault(void)
{
    g_autofree char *errs = g_strdup_printf("%s/stderr-%u", tmp_dir, serial++);
    g_autofree char *redirect = g_strdup_printf("2>%s", errs);
    uint32_t a[64], f[32];
    size_t na = shaded_triangle(a, 4, 4), nf = fill8(f, 2, 20, 20, 22, 22);
    QTestState *qts;

    if (!need_gpu()) {
        return;
    }
    qts = start_mode("gpu", redirect);
    buffers(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': %s, 'property': 'x-test-gpu-fault', 'value': 1}}",
        ENGINE_PATH);
    go(qts, 0);
    bell(qts, 128, 256, f, nf, LINK_INTERRUPT);
    bell(qts, 0, 128, a, na, 0);
    wait_status(qts, "internal-error");
    g_assert_cmpuint(count_of(errs, "stopping the machine"), ==, 1);
    g_assert_cmphex(rd(qts, CAUSE), ==, 0xffffffff);
    qtest_quit(qts);
}

/* The enabled RAM alias of the pool window in the memory tree, or "". */
static char *ram_tile(QTestState *qts)
{
    g_autofree char *tree = qtest_hmp(qts, "info mtree");
    g_auto(GStrv) lines = g_strsplit(tree, "\n", -1);

    for (GStrv l = lines; *l; l++) {
        if (strstr(*l, "sgi-cobalt-engine.pool-ram") &&
            !strstr(*l, "[disabled]")) {
            return g_strstrip(g_strdup(strstr(*l, "alias")));
        }
    }
    return g_strdup("");
}

#define TILE_1M "alias sgi-cobalt-engine.pool-ram @system " \
                "0000000001000000-00000000010fffff"

/* A tile follows the table: set, cleared, set again, moved, and resized. */
static void ram_tiles(void)
{
    QTestState *qts = start("");
    g_autofree char *tile = NULL;

    buffers(qts);
    settle(qts);
    tile = ram_tile(qts);
    g_assert_cmpstr(tile, ==, TILE_1M);
    g_assert_cmpuint(ram_stat(qts, "tile-maps"), ==, 1);
    /* The entry goes: the window is a bus access again. */
    wr(qts, TLB(0), 0);
    settle(qts);
    g_free(tile);
    tile = ram_tile(qts);
    g_assert_cmpstr(tile, ==, "");
    /* The same frame back: the tile is RAM again. */
    wr(qts, TLB(0), POOL >> 12);
    settle(qts);
    g_free(tile);
    tile = ram_tile(qts);
    g_assert_cmpstr(tile, ==, TILE_1M);
    g_assert_cmpuint(ram_stat(qts, "tile-maps"), ==, 2);
    /* Another frame. */
    wr(qts, TLB(0), (POOL + 0x100000) >> 12);
    settle(qts);
    g_free(tile);
    tile = ram_tile(qts);
    g_assert_nonnull(strstr(tile, "@system 0000000001100000-00000000011fffff"));
    /* Another tile size: 256 KB. */
    wr(qts, DESC(0), 0x4e00);
    settle(qts);
    g_free(tile);
    tile = ram_tile(qts);
    g_assert_nonnull(strstr(tile, "@system 0000000001100000-000000000113ffff"));
    qtest_quit(qts);
}

/* With a trace file the stores stay device accesses, so it holds them. */
static void ram_trace(void)
{
    g_autofree char *path = g_strdup_printf("%s/trace-ram", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-global sgi-cobalt-engine.trace=%s", path);
    QTestState *qts = start(args);
    g_autofree char *tile = NULL;
    uint32_t p[32];
    size_t n = fill8(p, 1, 0, 0, 2, 2);

    buffers(qts);
    go(qts, 0);
    bell(qts, 128, 256, p, n, 0);
    tile = ram_tile(qts);
    g_assert_cmpstr(tile, ==, "");
    g_assert_cmpuint(ram_stat(qts, "tile-maps"), ==, 0);
    qtest_quit(qts);
    unlink(path);
}

/* The pool window is RAM whatever the vCPU count. */
static void ram_with_any_cpu_count(void)
{
    static const struct { const char *machine, *smp; } cases[] = {
        { "visws320", "1" }, { "visws320", "2" },
        { "visws540", "1" }, { "visws540", "4" },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        QTestState *qts = qtest_initf("-machine %s -nic none -smp %s",
                                      cases[i].machine, cases[i].smp);
        g_autofree char *tile = NULL;

        buffers(qts);
        rd(qts, CAUSE);
        tile = ram_tile(qts);
        g_assert_cmpstr(tile, ==, TILE_1M);
        g_assert_cmpuint(ram_stat(qts, "tile-maps"), ==, 1);
        qtest_quit(qts);
    }
}

#define RING_NODES 64
#define RING_LIST(cpu) (0x10000 + 0x10000 * (cpu))
#define RING_DONE(cpu) (0x610 + 4 * (cpu))
#define RING_AP 0x7000

/* Store each (address, value) pair of the list, then set the done word. */
static size_t store_list_code(uint8_t *p, unsigned cpu)
{
    static const uint8_t loop[] = {
        0x8b, 0x3e, 0x85, 0xff, 0x74, 0x0a, 0x8b, 0x46, 0x04, 0x89, 0x07,
        0x83, 0xc6, 0x08, 0xeb, 0xf0,
    };
    size_t n = 0;

    p[n++] = 0xbe;
    stl_le_p(p + n, RING_LIST(cpu));
    n += 4;
    memcpy(p + n, loop, sizeof(loop));
    n += sizeof(loop);
    p[n++] = 0xc7;
    p[n++] = 0x05;
    stl_le_p(p + n, RING_DONE(cpu));
    stl_le_p(p + n + 4, 1);
    n += 8;
    p[n++] = 0xeb;
    p[n++] = 0xfe;
    return n;
}

/*
 * Two vCPUs ring alternate nodes of one chain beside a running walk: each ring
 * reaches the engine, and every node is drawn once, in link order.
 */
static void ram_rings_from_two_cpus(void)
{
    g_autofree uint8_t *image = g_malloc(FLASH_SIZE);
    g_autofree char *path = g_strdup_printf("%s/ring-smp.bin", tmp_dir);
    g_autofree char *args = g_strdup_printf("-accel tcg -smp 2 -bios %s",
                                            path);
    /* Enable the local APIC, then INIT and start-up IPIs to the other CPU. */
    static const uint8_t ipi[] = {
        0xc7, 0x05, 0xf0, 0x00, 0xe0, 0xfe, 0xff, 0x01, 0x00, 0x00,
        0xc7, 0x05, 0x00, 0x03, 0xe0, 0xfe, 0x00, 0x45, 0x0c, 0x00,
        0xc7, 0x05, 0x00, 0x03, 0xe0, 0xfe, 0x07, 0x46, 0x0c, 0x00,
    };
    uint8_t ap[0x130] = {};
    uint8_t *bsp = image + SPIN_BOOT_AT;
    size_t n = 0x31;
    uint32_t *list[2];
    size_t used[2] = {};
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    memset(image, 0xff, FLASH_SIZE);
    memcpy(bsp, spin_boot, 0x31);
    /* The GDT moves up to make room: lgdt [cs:0xc098], base 0xffffc080. */
    bsp[7] = 0x98;
    memcpy(bsp + 0x80, spin_boot + 0x50, 24);
    memcpy(bsp + 0x98, (uint8_t[]){ 0x17, 0x00, 0x80, 0xc0, 0xff, 0xff }, 6);
    memcpy(bsp + n, ipi, sizeof(ipi));
    n += sizeof(ipi);
    store_list_code(bsp + n, 0);
    memcpy(image + FLASH_SIZE - 16, (uint8_t[]){ 0xe9, 0x0d, 0xc0 }, 3);
    g_assert_true(g_file_set_contents(path, (char *)image, FLASH_SIZE, NULL));

    /* The started CPU: real mode to protected mode, then its own list. */
    memcpy(ap, (uint8_t[]){
        0xfa, 0x66, 0x0f, 0x01, 0x16, 0x20, 0x71,
        0x0f, 0x20, 0xc0, 0x0c, 0x01, 0x0f, 0x22, 0xc0,
        0x66, 0xea, 0x20, 0x70, 0x00, 0x00, 0x08, 0x00,
    }, 23);
    memcpy(ap + 0x20, spin_boot + 0x19, 15);
    store_list_code(ap + 0x2f, 1);
    memcpy(ap + 0x100, spin_boot + 0x50, 24);
    memcpy(ap + 0x120, (uint8_t[]){ 0x17, 0x00, 0x00, 0x71, 0x00, 0x00 }, 6);

    qts = start(args);
    buffers(qts);
    go(qts, 0);
    list[0] = g_new0(uint32_t, 2 * 32 * RING_NODES);
    list[1] = g_new0(uint32_t, 2 * 32 * RING_NODES);
    for (unsigned k = 0; k < RING_NODES; k++) {
        uint32_t p[32], link, *l = list[k % 2];
        size_t m = fill8(p, k + 1, 2 * k, 0, 2 * k + 4, 2);
        uint64_t base = 128 * 32 * (uint64_t)k;
        size_t u = used[k % 2];

        link = LINK_OWNED | (((m * 4 + 31) / 32) << 3) |
               ((128 * (k + 1)) << 12);
        for (size_t i = 0; i < m; i++) {
            l[u++] = APERTURE(0) + base + 0x20 + 4 * i;
            l[u++] = p[i];
        }
        l[u++] = POOL_FLUSH + base;
        l[u++] = link;
        used[k % 2] = u;
    }
    for (unsigned c = 0; c < 2; c++) {
        qtest_memwrite(qts, RING_LIST(c), list[c], 4 * used[c]);
        g_free(list[c]);
    }
    qtest_memwrite(qts, RING_AP, ap, sizeof(ap));
    qtest_writel(qts, 0x608, 1);
    for (unsigned i = 0; i < 500 && !(qtest_readl(qts, RING_DONE(0)) &&
                                      qtest_readl(qts, RING_DONE(1))); i++) {
        g_usleep(20000);
    }
    g_assert_cmpuint(qtest_readl(qts, RING_DONE(0)), ==, 1);
    g_assert_cmpuint(qtest_readl(qts, RING_DONE(1)), ==, 1);
    settle(qts);
    for (unsigned k = 0; k < RING_NODES; k++) {
        g_assert_false(owned(qts, 128 * k));
        g_assert_cmphex(px(qts, 2 * k, 0), ==, k + 1);
        g_assert_cmphex(px(qts, 2 * k + 1, 1), ==, k + 1);
    }
    g_assert_cmphex(px(qts, 2 * RING_NODES, 0), ==, RING_NODES);
    g_assert_cmpuint(ram_stat(qts, "bells"), ==, 0);
    g_assert_cmpuint(ram_stat(qts, "trapped"), ==, 0);
    g_assert_cmpuint(ram_stat(qts, "tile-maps"), ==, 1);
    qtest_quit(qts);
    unlink(path);
}

/* The tile pool has four threads by default, and the count is bounded. */
static void render_threads_property(void)
{
    QTestState *qts = qtest_initf("-machine visws320 -nic none");
    QDict *rsp = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                           "{'path':%s,'property':'x-render-threads'}}",
                           ENGINE_PATH);
    g_autofree char *err = NULL;
    char **env = g_get_environ();

    g_assert_cmpint(qdict_get_int(rsp, "return"), ==, 4);
    qobject_unref(rsp);
    qtest_quit(qts);

    g_assert_true(machine_realizes_with(env, "off",
        "-global sgi-cobalt-engine.x-render-threads=0", &err));
    g_free(err);
    g_assert_true(machine_realizes_with(env, "off",
        "-global sgi-cobalt-engine.x-render-threads=8", &err));
    g_free(err);
    g_assert_false(machine_realizes_with(env, "off",
        "-global sgi-cobalt-engine.x-render-threads=9", &err));
    g_assert_nonnull(strstr(err, "x-render-threads is at most 8"));
    g_free(err);
    g_assert_false(machine_realizes_with(env, "off",
        "-global sgi-cobalt-engine.x-render-threads=-1", &err));
    g_strfreev(env);
}

/* Properties that were removed are unknown, not silently ignored. */
static void removed_properties_are_refused(void)
{
    static const char *const gone[] = {
        "x-gpu-lazy-writeback", "x-ram-window", "x-gpu-keepwarm",
    };
    g_autofree char *err = NULL;
    char **env = g_get_environ();

    for (unsigned i = 0; i < ARRAY_SIZE(gone); i++) {
        g_autofree char *extra =
            g_strdup_printf("-global sgi-cobalt-engine.%s=on", gone[i]);

        g_assert_false(machine_realizes_with(env, "off", extra, &err));
        g_assert_nonnull(strstr(err, gone[i]));
        g_free(err);
        err = NULL;
    }
    g_strfreev(env);
}

/* The GPU back end runs no keep-warm thread any more. */
static void gpu_has_no_warm_thread(void)
{
    g_autofree char *dir = NULL;
    QTestState *qts;
    GDir *tasks;
    const char *tid;

    if (!need_gpu()) {
        return;
    }
    if (!g_file_test("/proc/self/task", G_FILE_TEST_IS_DIR)) {
        g_test_skip("no /proc/self/task");
        return;
    }
    qts = start_mode("gpu", "");
    dir = g_strdup_printf("/proc/%d/task", (int)qtest_pid(qts));
    tasks = g_dir_open(dir, 0, NULL);
    g_assert_nonnull(tasks);
    while ((tid = g_dir_read_name(tasks))) {
        g_autofree char *path = g_strdup_printf("%s/%s/comm", dir, tid);
        g_autofree char *comm = NULL;

        if (g_file_get_contents(path, &comm, NULL, NULL)) {
            g_assert_null(strstr(comm, "warm"));
        }
    }
    g_dir_close(tasks);
    qtest_quit(qts);
}

static void run_with(const void *fn, const char *mode)
{
    x_gpu = mode;
    ((void (*)(void))fn)();
    x_gpu = NULL;
}

static void run_smp2(const void *fn)
{
    smp2 = true;
    ((void (*)(void))fn)();
    smp2 = false;
}

/* The tests that need the GPU back end: every access waits for the thread. */
static void run_gpu_back(const void *fn)
{
    run_with(fn, "gpu");
}

/* An existing scenario on the GPU back end. */
static void run_gpu_scenario(const void *fn)
{
    if (need_gpu()) {
        run_with(fn, "gpu");
    }
}

/* Meson runs one group of the -groups.txt file per process, by --group-path. */
static GPtrArray *group_paths;

static void take_group_paths(int *argc, char **argv)
{
    int kept = 1;

    for (int i = 1; i < *argc; i++) {
        if (g_str_equal(argv[i], "--group-path") && i + 1 < *argc) {
            if (!group_paths) {
                group_paths = g_ptr_array_new();
            }
            g_ptr_array_add(group_paths, argv[++i]);
        } else {
            argv[kept++] = argv[i];
        }
    }
    argv[kept] = NULL;
    *argc = kept;
}

static bool in_group(const char *path)
{
    g_autofree char *full = g_strdup_printf("/%s/%s", qtest_get_arch(),
                                            path);
    g_autofree char *suite = g_path_get_dirname(full);

    if (!group_paths) {
        return true;
    }
    for (guint i = 0; i < group_paths->len; i++) {
        const char *taken = g_ptr_array_index(group_paths, i);

        if (g_str_equal(taken, full) || g_str_equal(taken, suite)) {
            return true;
        }
    }
    return false;
}

static void add_case(const char *path, void (*fn)(void))
{
    if (in_group(path)) {
        qtest_add_func(path, fn);
    }
}

static void add_data_case(const char *path, const void *data,
                          void (*fn)(const void *))
{
    if (in_group(path)) {
        qtest_add_data_func(path, data, fn);
    }
}

/*
 * A test of the default engine, with two vCPUs, and with the GPU back end
 * (which skips where no adapter opens).
 */
static void add_both(const char *name, void (*fn)(void))
{
    g_autofree char *path = g_strdup_printf("sgi-cobalt-engine/%s", name);
    g_autofree char *smp_path = g_strdup_printf("sgi-cobalt-engine/smp2/%s",
                                                name);
    g_autofree char *back_path =
        g_strdup_printf("sgi-cobalt-engine/x-gpu-gpu/scenario/%s", name);

    add_case(path, fn);
    add_data_case(smp_path, fn, run_smp2);
    add_data_case(back_path, fn, run_gpu_scenario);
}

/* A pool-window test on one vCPU and on two. */
static void add_ram(const char *name, void (*fn)(void))
{
    g_autofree char *path = g_strdup_printf("sgi-cobalt-engine/ram-window/%s",
                                            name);
    g_autofree char *smp_path =
        g_strdup_printf("sgi-cobalt-engine/smp2/ram-window/%s", name);

    add_case(path, fn);
    add_data_case(smp_path, fn, run_smp2);
}

int main(int argc, char **argv)
{
    int ret;

    take_group_paths(&argc, argv);
    g_test_init(&argc, &argv, NULL);
    qtest_gpu_software_default();
    tmp_dir = g_dir_make_tmp("sgi-cobalt-engine-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    add_both("registers", registers);
    add_both("driver-init", driver_init);
    add_both("apertures", apertures);
    add_both("aperture-sizes", aperture_sizes);
    add_both("fill-by-dma", fill_by_dma);
    add_both("clear-by-dma", clear_by_dma);
    add_both("triangle-by-dma", triangle_by_dma);
    add_both("lit-blended-triangle-by-dma", lit_blended_triangle_by_dma);
    add_both("textured-quad-by-dma", textured_quad_by_dma);
    add_both("interrupt-and-chain", interrupt_and_chain);
    add_both("parked-node", parked_node);
    add_both("trace-file", trace_file);
    add_both("parked-node-after-long-wait", parked_node_after_long_wait);
    add_both("parked-look-at-own-window", parked_look_at_own_window);
    add_both("bad-pool", bad_pool);
    add_both("reset", reset);
    add_both("migration", migration);
    add_both("migration-parked", migration_parked);
    add_both("gpu-property", gpu_property);
    add_case("sgi-cobalt-engine/vcpu-reads-while-parked",
             vcpu_reads_while_parked);
    add_data_case("sgi-cobalt-engine/kvm/line-follows-the-word-direct",
                  GINT_TO_POINTER(1), kvm_line_follows_the_word);
    add_data_case("sgi-cobalt-engine/kvm/line-follows-the-word-pump",
                  NULL, kvm_line_follows_the_word);
    add_case("sgi-cobalt-engine/smp2-polls", smp2_polls);
    add_case("sgi-cobalt-engine/smp4-polls", smp4_polls);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/smp2-polls", smp2_polls,
                  run_gpu_scenario);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/smp4-polls", smp4_polls,
                  run_gpu_scenario);
    add_case("sgi-cobalt-engine/worker-stop", worker_stop);
    add_case("sgi-cobalt-engine/worker-migration", worker_migration);
    add_case("sgi-cobalt-engine/worker-reset", worker_reset);
    add_case("sgi-cobalt-engine/x-gpu-gpu/software-is-refused",
             gpu_software_is_refused);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/refusals",
                  gpu_refusals, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/draws-like-the-cpu",
                  gpu_draws_like_the_cpu, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/sees-cpu-stores",
                  gpu_sees_cpu_stores, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/lazy-writeback",
                  gpu_lazy_writeback, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/reset",
                  gpu_reset, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/stop",
                  gpu_stop, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/no-warm-thread",
                  gpu_has_no_warm_thread, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/fault-stops-the-machine",
                  gpu_fault_stops_the_machine, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/loss-without-a-batch",
                  gpu_loss_without_a_batch, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/declined-stops-machine",
                  gpu_declined_stops_the_machine, run_gpu_back);
    add_data_case("sgi-cobalt-engine/x-gpu-gpu/migration",
                  gpu_migration, run_gpu_back);
    add_ram("register-page", register_page);
    add_ram("no-coalescing", no_coalescing);
    add_ram("tail-first", ram_tail_first);
    add_ram("doorbell-is-a-plain-store", ram_doorbell_is_a_plain_store);
    add_ram("stopped-engine", ram_stopped_engine);
    add_ram("tiles", ram_tiles);
    add_case("sgi-cobalt-engine/ram-window/trace", ram_trace);
    add_ram("finish-and-sync", ram_finish_and_sync);
    add_ram("reuse-after-clear", ram_reuse_after_clear);
    add_ram("reset", ram_reset);
    add_case("sgi-cobalt-engine/x-gpu-gpu/ram-window/fault",
             ram_gpu_fault);
    add_data_case("sgi-cobalt-engine/smp2/x-gpu-gpu/ram-window/fault",
                  ram_gpu_fault, run_smp2);
    add_case("sgi-cobalt-engine/ram-window/any-cpu-count",
             ram_with_any_cpu_count);
    add_case("sgi-cobalt-engine/ram-window/two-cpus-ring",
             ram_rings_from_two_cpus);
    add_case("sgi-cobalt-engine/render-threads",
             render_threads_property);
    add_case("sgi-cobalt-engine/removed-properties",
             removed_properties_are_refused);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);
        g_autofree char *errs = g_strdup_printf("%s/stderr-%u", tmp_dir, i);

        unlink(log);
        unlink(errs);
    }
    rmdir(tmp_dir);
    return ret;
}
