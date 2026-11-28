/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA fixed-function 3D qtests.
 *
 * Covers the GL client's 3D commands on the command page: that every
 * command of the 3D grammar frames with its word count, the packed
 * attribute forms included, and that the GL commands sharing the PROM
 * textport's numbers stay GL commands once a context is active.
 *
 * The fixture is KONA as a -device at the empty slot IO4, crossbow0's
 * widget 11, with fabric-hub-widget=9 so the board's writes reach node
 * 0's memory, on a machine with one node board.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qobject/qdict.h"
#include "migration/savevm.h"
#include <float.h>
#include <math.h>
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"
#include "prereq.h"
#include "sgi-raster-bands.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAILBOX         KONA_REG(0x800240)
#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)

#define INT_CAUSE_MAILBOX   0x10

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4,fabric-hub-widget=9"

/* Node 0 guest RAM: the GL context's save area and return page. */
#define SAVE_AREA   UINT64_C(0x340000)
#define RETURN_PAGE UINT64_C(0x320000)

/* IEEE single-precision 0.0 and 1.0, as the client stores them. */
#define F0 0x00000000u
#define F1 0x3f800000u

/* One command on the +0xc10000 port, as the GL client's doorbell sends. */
static void kona_command(QTestState *s, uint32_t token, const uint32_t *args,
                         unsigned argc)
{
    qtest_writel(s, REG_COMMAND, token);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(s, REG_COMMAND, args[i]);
    }
}

/* The kernel's bracket: kick 0x30000, token, kick 0x10000, words, kick 0. */
static void kona_command_kicked(QTestState *s, uint32_t token,
                                const uint32_t *args, unsigned argc)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, token);
    qtest_writel(s, REG_KICK, 0x10000);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(s, REG_COMMAND, args[i]);
    }
    qtest_writel(s, REG_KICK, 0);
}

/* A 0x1f2 or 0x1fd page word and tagged offset word for a physical page. */
static uint32_t physical_page_word(uint64_t addr)
{
    return 0x10000000 | (uint32_t)(addr >> 12);
}

static uint32_t tagged_offset_word(uint64_t addr)
{
    return 0x9000 | (uint32_t)(addr & 0xfff);
}

/*
 * The GL context's first make-current: the driver's context swap's 0x1fd
 * and 0x1f2, then the client's buffer configuration, single-buffered with
 * 12-bit components and `depth` depth bits, and the pack word. Four
 * commands.
 */
static void gl_make_current_depth(QTestState *s, uint32_t depth)
{
    uint32_t config[10] = { 0, 0xc, 0, 0, 0, 0, depth };

    kona_command_kicked(s, 0x1fd,
                        (uint32_t[]){ physical_page_word(SAVE_AREA),
                                      tagged_offset_word(SAVE_AREA),
                                      0x10000 }, 3);
    kona_command_kicked(s, 0x1f2,
                        (uint32_t[]){ physical_page_word(RETURN_PAGE),
                                      tagged_offset_word(RETURN_PAGE),
                                      0x4000 }, 3);
    kona_command(s, 1, config, 10);
    kona_command(s, 2, (uint32_t[]){ 0 }, 1);
}

static void gl_make_current(QTestState *s)
{
    gl_make_current_depth(s, 0);
}

/* The commands gl_make_current() frames, for the trace count. */
#define MAKE_CURRENT_COMMANDS 4

/*
 * The GL commands with a fixed count, the words after the selector word
 * with a double counting two, as the senders write them. Written out
 * again here rather than read from the model. The buffer configuration
 * and the commands with data runs are exercised separately.
 */
/* The probe's window: 128 pixels square, lower-left pixel (256, 640). */
#define PROBE_SIZE  128
#define PROBE_X     256
#define PROBE_Y     640
#define FB_WIDTH    1280
#define FB_HEIGHT   1024

/*
 * A pixel centre must lie at least this far, in pixels, from an edge that
 * could decide it, so neither a tie rule nor snapping the vertices to a
 * grid of 2^-8 pixel or finer, which moves an edge by at most 2^-9, can
 * change the expected image.
 */
#define EDGE_MARGIN (1.0 / 256)

/* A single float's bits, and a double as the two words it reaches. */
static uint32_t fbits(float f)
{
    uint32_t bits;

    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

static void dwords(double d, uint32_t *w)
{
    uint64_t bits;

    memcpy(&bits, &d, sizeof(bits));
    w[0] = bits >> 32;
    w[1] = (uint32_t)bits;
}

/* A command whose arguments are all doubles, high word first. */
static void kona_command_d(QTestState *s, uint32_t token, const double *v,
                           unsigned n)
{
    uint32_t w[32];

    for (unsigned i = 0; i < n; i++) {
        dwords(v[i], &w[2 * i]);
    }
    kona_command(s, token, w, 2 * n);
}

/* A command whose arguments are all floats. */
static void kona_command_f(QTestState *s, uint32_t token, const float *v,
                           unsigned n)
{
    uint32_t w[16];

    for (unsigned i = 0; i < n; i++) {
        w[i] = fbits(v[i]);
    }
    kona_command(s, token, w, n);
}

/*
 * The driver's context-activation 0x1f3 and 0x1ee for the probe's window,
 * as the GL suite sends them, then the client's viewport, flat shading and
 * a clear in the colour r, g, b.
 */
static void gl_window_cleared(QTestState *s, float r, float g, float b)
{
    kona_command_kicked(s, 0x1f3,
                        (uint32_t[]){ PROBE_X, PROBE_Y, 0x05670080,
                                      0x05670080, PROBE_X, PROBE_Y,
                                      PROBE_SIZE, PROBE_SIZE, 0, 0xd, 0 },
                        11);
    kona_command_kicked(s, 0x1ee, (uint32_t[]){ PROBE_X, PROBE_Y, 0 }, 3);
    kona_command(s, 0xe3, (uint32_t[]){ 0, 0, PROBE_SIZE, PROBE_SIZE }, 4);
    kona_command(s, 0x25, (uint32_t[]){ 0xbd0 }, 1);
    kona_command(s, 0xc0, (uint32_t[]){ 0x1d00 }, 1);
    kona_command_f(s, 0x1d, (float[]){ r, g, b, 1 }, 4);
    kona_command(s, 0x1a, (uint32_t[]){ 0x4000 }, 1);
}

/*
 * An expected window image: PROBE_SIZE square, three bytes a pixel, the
 * top row first as a screendump has it, so window row y is image row
 * PROBE_SIZE - 1 - y.
 */
typedef struct Expected {
    uint8_t rgb[PROBE_SIZE * PROBE_SIZE * 3];
} Expected;

/* Column-major 4x4 matrices and the OpenGL 1.2.1 ones of section 2.10. */
typedef struct Mat {
    double m[16];
} Mat;

static void gl_end(QTestState *s)
{
    kona_command(s, 0x71, (uint32_t[]){ 0 }, 1);
}

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

/* The client's wait: word 0 goes non-zero, and the client clears it. */
/*
 * A refused ReadPixels on the context's own page is answered: the whole
 * usable page zeroed after word 1, which keeps its canary, then the ready
 * word, so a client waiting on word 0 goes on (oglsnoop blocked there).
 */
static void assert_read_answered_zero(QTestState *s)
{
    uint8_t expected[0x4000 - 8], got[0x4000 - 8];

    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 4), ==, 0xa5a5a5a5);
    memset(expected, 0, sizeof(expected));
    kona_memread(s, RETURN_PAGE + 8, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), expected, sizeof(expected));
    qtest_memset(s, RETURN_PAGE, 0, 4);
}

static void assert_reply_posted(QTestState *s)
{
    g_assert_cmphex(guest_word(s, RETURN_PAGE), !=, 0);
    qtest_memset(s, RETURN_PAGE, 0, 4);
}

/*
 * A blue window with a red rectangle from window (11, 21) to (60, 70),
 * drawn by glRectf under glOrtho(0, 128, 0, 128, -1, 1), so object and
 * window coordinates agree.
 */
static void gl_rect_scene(QTestState *s)
{
    static const float rect[4][2] = {
        { 11, 21 }, { 60, 21 }, { 60, 70 }, { 11, 70 },
    };

    gl_window_cleared(s, 0, 0, 1);
    kona_command(s, 0xd0, (uint32_t[]){ 0x1701 }, 1);
    kona_command_d(s, 0xd7, (double[]){ 0, 128, 0, 128, -1, 1 }, 6);
    kona_command(s, 0xd0, (uint32_t[]){ 0x1700 }, 1);
    kona_command_f(s, 0x63, (float[]){ 1, 0, 0 }, 3);
    kona_command(s, 0x3, (uint32_t[]){ 14 }, 1);
    for (int k = 0; k < 4; k++) {
        kona_command_f(s, 0x8c, rect[k], 2);
    }
    gl_end(s);
}

/* Sentinels catch partial payload writes as well as a false ready word. */
static void prepare_refused_reply(QTestState *s)
{
    qtest_memset(s, RETURN_PAGE, 0xa5, 0x4000);
    qtest_memset(s, RETURN_PAGE, 0, 4);
}

/*
 * A read whose size the engine will not build is answered with zeros and
 * the ready word, so the client draws black, and costs the emulator
 * nothing: the width and height of 0xffffffff once made it allocate
 * until the host killed it.
 */
static void test_read_pixels_refused(gconstpointer opaque)
{
    const uint32_t *args = opaque;
    QTestState *s = qtest_init(MACHINE_ARGS);

    gl_make_current(s);
    gl_rect_scene(s);
    prepare_refused_reply(s);
    kona_command(s, 0x39, args, 7);
    assert_read_answered_zero(s);
    kona_command(s, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    assert_reply_posted(s);
    qtest_quit(s);
}


typedef struct NativeQueryState {
    uint32_t stencil[9];
    uint32_t clips[6];
    uint32_t lights[8];
} NativeQueryState;



/*
 * The library lays a volume out in mode two, a descriptor pair per two
 * levels, under a mipmapping filter and binds it with 0x17b. Under NEAREST
 * or LINEAR it uses mode one, one level at the first pair, and binds with
 * 0x17c. Mode one's family-one record byte is 0x13 and its tile minima are
 * S 3, T 2 and R 1, so a 2x2x2 volume has physical size 0x123.
 */
#define VOLUME_SINGLE_LAYOUT 0x9a1
#define VOLUME_SINGLE_PHYSICAL 0x123



typedef struct RendererGeneralSample {
    unsigned x, y;
    bool inside;
} RendererGeneralSample;

enum { RENDERER_GENERAL_NO_GPU = 10 };

/* Renderer cases with this flag make host renderer creation unavailable. */
#define RENDERER_CPU (1u << 16)

/*
 * SGI_color_table. A table is loaded as the IRIX client library loads it,
 * between 0x111 8 0x40000000 and 0x111 8 0: 0xe8 target, internal format,
 * width, width - 1 as a float, then DrawPixels' format and type codes (5
 * and 1, RGBA bytes), low bits, DMA and row flags, and the image's words.
 * The RGB table here is black, (0x11, 0x22, 0x33) and white.
 */
#define COLOUR_TABLE        0x80d0
#define POST_CONV_TABLE     0x80d1
#define POST_MATRIX_TABLE   0x80d2
#define PROXY_COLOUR_TABLE  0x80d3

/*
 * A selection or feedback pass's select feed. The library enters the
 * mode, opens the feed (0x1f5 and a six-word descriptor, here 256 bytes
 * at device page 0, which maps to 0x380000), draws, leaves the mode and
 * finishes the feed (0x1f6 0x100 and the context index). The kernel then
 * sleeps until the pipe posts reason 0x100, or kills the pipe at its
 * timeout (death reason 5). Word 2 of the completion is the bytes left
 * unwritten and bit 0x800 of word 3 an overflow.
 */
#define SELECT_FEED_TARGET 0x380000
#define SELECT_FEED_REASON 0x300000

/* gl_rect_scene()'s rectangle, under the name stack's top `name`. */
static void select_rect(QTestState *s, uint32_t name)
{
    static const float rect[4][2] = {
        { 11, 21 }, { 60, 21 }, { 60, 70 }, { 11, 70 },
    };

    kona_command(s, 0x10d, (uint32_t[]){ name }, 1);
    kona_command(s, 0x3, (uint32_t[]){ 14 }, 1);
    for (int k = 0; k < 4; k++) {
        kona_command_f(s, 0x8c, rect[k], 2);
    }
    gl_end(s);
}

/*
 * A selection pass's records are [tag, name count, nearest depth,
 * farthest depth, names], each with its own tag, counting from 1 in each
 * pass. The IRIX 6.5.23f KONA libGLcore.so (sha256 9a147647...) merges a
 * record whose tag repeats the one before it (0xd960358), so one tag for
 * all made every pass one hit, and a word left from a longer pass after
 * the last record read as its continuation and turned the hit count into
 * -1: Inferno 6.2.5 then picked nothing. Both rectangles lie at depth 0,
 * window depth 0.5. The second pass is shorter and finds the first one's
 * second tag after its record.
 */
static void test_selection_tags(void)
{
    const uint32_t half = 0x7fffff80;
    QTestState *s = qtest_init(MACHINE_ARGS);

    gl_make_current(s);
    gl_rect_scene(s);
    kona_command_kicked(s, 0x1f1,
                        (uint32_t[]){ physical_page_word(SELECT_FEED_REASON),
                                      tagged_offset_word(SELECT_FEED_REASON),
                                      0x4000 }, 3);
    qtest_writel(s, KONA_REG(0x100000),
                 0x20000000 | (SELECT_FEED_TARGET >> 12));
    qtest_memset(s, SELECT_FEED_TARGET, 0xa5, 0x100);
    for (unsigned pass = 0; pass < 2; pass++) {
        unsigned hits = pass ? 1 : 2;

        qtest_memset(s, SELECT_FEED_REASON, 0, 16);
        kona_command(s, 0x19, (uint32_t[]){ 0x1c02 }, 1);
        kona_command(s, 0x1f5, (uint32_t[]){ 0, 0x9000, 256, 256, 0, 0 }, 6);
        kona_command(s, 0x10c, (uint32_t[]){ 0 }, 1);
        kona_command(s, 0xc3, (uint32_t[]){ 0 }, 1);
        for (unsigned k = 0; k < hits; k++) {
            select_rect(s, 11 * (pass + 1) + k);
        }
        kona_command(s, 0x19, (uint32_t[]){ 0x1c00 }, 1);
        kona_command(s, 0x1f6, (uint32_t[]){ 0x100, 0x1234 }, 2);
        g_assert_cmphex(guest_word(s, SELECT_FEED_REASON), ==, 0x100);
        g_assert_cmphex(guest_word(s, SELECT_FEED_REASON + 4), ==, 0x1234);
        g_assert_cmphex(guest_word(s, SELECT_FEED_REASON + 8), ==,
                        256 - 20 * hits);
        g_assert_cmphex(guest_word(s, SELECT_FEED_REASON + 12), ==, 0);
        for (unsigned k = 0; k < hits; k++) {
            uint64_t record = SELECT_FEED_TARGET + 20 * k;

            g_assert_cmphex(guest_word(s, record), ==, k + 1);
            g_assert_cmphex(guest_word(s, record + 4), ==, 1);
            g_assert_cmphex(guest_word(s, record + 8), ==, half);
            g_assert_cmphex(guest_word(s, record + 12), ==, half);
            g_assert_cmphex(guest_word(s, record + 16), ==,
                            11 * (pass + 1) + k);
        }
    }
    g_assert_cmphex(guest_word(s, SELECT_FEED_TARGET + 20), ==, 2);
    qtest_quit(s);
}

/*
 * A read crossing the window's edge is answered, not refused: the pixels
 * inside the window and zeros outside it, which the engine documents for
 * a read (pixels outside the window read zero). The corner pixel is the
 * blue clear, so the 2 by 2 read is three zero pixels after one blue.
 */
static void test_read_clipped(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);
    uint8_t got[12];
    static const uint8_t expected[12] = { 0, 0, 0xff };

    gl_make_current(s);
    gl_rect_scene(s);
    prepare_refused_reply(s);
    kona_command(s, 0x39, (uint32_t[]){ 127, 127, 2, 2, 4, 1, 0 }, 7);
    assert_reply_posted(s);
    kona_memread(s, RETURN_PAGE + 8, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), expected, sizeof(expected));
    qtest_quit(s);
}

/*
 * A DrawPixels header whose height is 0xffffffff, with no data after it,
 * is refused before the engine sizes anything from it: it once allocated
 * until the host killed the emulator. The next query is still answered.
 */
static void test_draw_pixels_huge_height_refused(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    gl_make_current(s);
    gl_rect_scene(s);
    kona_command(s, 0x3a, (uint32_t[]){ 2, UINT32_MAX, 5, 1, 0, 0, 0, 0 }, 8);
    prepare_refused_reply(s);
    kona_command(s, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    assert_reply_posted(s);
    qtest_quit(s);
}

/* A read with no return page registered posts nothing and writes nothing. */
static void test_read_no_return_page(void)
{
    uint32_t config[10] = { 0, 0xc };
    QTestState *s = qtest_init(MACHINE_ARGS);

    kona_command_kicked(s, 0x1fd,
                        (uint32_t[]){ physical_page_word(SAVE_AREA),
                                      tagged_offset_word(SAVE_AREA),
                                      0x10000 }, 3);
    kona_command(s, 1, config, 10);
    kona_command(s, 2, (uint32_t[]){ 0 }, 1);
    gl_rect_scene(s);
    prepare_refused_reply(s);
    kona_command(s, 0x39, (uint32_t[]){ 10, 20, 3, 2, 4, 1, 0 }, 7);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 0);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 4), ==, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 0xa5a5a5a5);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        uint32_t args[7];
    } refused[] = {
        { "format", { 0, 0, 1, 1, 14, 1, 0 } },
        { "type", { 0, 0, 1, 1, 4, 7, 0 } },
        { "size", { 0, 0, 5457, 1, 4, 1, 0 } },
        { "huge-width", { 0, 0, UINT32_MAX, UINT32_MAX, 4, 1, 0 } },
        { "raw-enums", { 10, 20, 3, 2, 0x1907, 0x1401, 0 } },
        { "low-bits", { 10, 20, 3, 2, 4, 1, 4 } },
        { "zero-width", { 10, 20, 0, 2, 4, 1, 0 } },
        { "zero-height", { 10, 20, 3, 0, 4, 1, 0 } },
        { "negative-width", { 10, 20, -1, 2, 4, 1, 0 } },
    };

    g_test_init(&argc, &argv, NULL);
    for (size_t i = 0; i < ARRAY_SIZE(refused); i++) {
        g_autofree char *path = g_strdup_printf(
            "sn0/origin2000/kona-3d/read-%s-refused", refused[i].name);

        qtest_add_data_func(path, refused[i].args, test_read_pixels_refused);
    }
    qtest_add_func("sn0/origin2000/kona-3d/read-clipped", test_read_clipped);
    qtest_add_func("sn0/origin2000/kona-3d/selection-tags",
                   test_selection_tags);
    qtest_add_func("sn0/origin2000/kona-3d/read-no-return-page",
                   test_read_no_return_page);
    qtest_add_func("sn0/origin2000/kona-3d/draw-pixels-huge-height-refused",
                   test_draw_pixels_huge_height_refused);
    return g_test_run();
}
