/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for the X server's pixel writes: X pixel setup 0x136, X
 * pixel write 0x139 with its row data, X pixel finish 0x13a and X pixel copy
 * 0x137, as the X server sends them. The setup is seven words: mode, source
 * packing, destination packing, shift, width, height and left pad in bits. A
 * write is x, then y, then height rows of ceil((pad + bpp * width) / 32)
 * big-endian words.
 *
 * Source packing defines the framed payload size. Eight-bit writes stage X
 * indices and native RGB8 pixels until finish. Native 12-bit indices use
 * sixteen-bit source words. L16 conversion remains unsupported.
 * What 1-bit rows paint is the engine's own business, tested in
 * sgi-kona; here they are checked for framing only. These cases check that
 * rule and the framing, not the hardware. y counts down from the top display
 * line, as for boxes.
 *
 * The fixture is KONA as a -device at the empty slot IO4, crossbow0's
 * widget 11.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAILBOX         KONA_REG(0x800240)
#define REG_COMMAND         KONA_REG(0xc10000)
#define REG_COMMAND_DATA    KONA_REG(0xc1000c)
/* The slot store that opens token t: offset 0xc + 0x20 * t. */
#define REG_COMMAND_SLOT(t) KONA_REG(0xc1000c + 0x20 * (uint64_t)(t))

#define INT_CAUSE_MAILBOX   0x10

#define TOKEN_GC            0x129
#define TOKEN_POSITION      0x12a
#define TOKEN_CLIP          0x12b
#define TOKEN_COLOR_MAP     0x12e
#define TOKEN_PIXEL_SETUP   0x136
#define TOKEN_PIXEL_COPY    0x137
#define TOKEN_PIXEL_WRITE   0x139
#define TOKEN_PIXEL_FINISH  0x13a

/* Repeated as literals: a test that borrowed the model's could not fail. */
#define KONA_FB_WIDTH  1280
#define KONA_FB_HEIGHT 1024

#define PLANE_FRONT     0
#define PLANE_BACK      1
#define PLANE_FRONT_TAG 2
#define PLANE_BACK_TAG  3
#define TAG_DIRECT      0
#define TAG_X_INDEX     3
#define TAG_X_INDEX12   3

#define X_MAP_WINDOW    0x2d00
#define ENTRY_GREY_192  0x304c1304

#define KONA_QOM_PATH "/machine/module0/kona0"

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4," \
    "fabric-hub-widget=9"

#define MIGRATION_ARGS MACHINE_ARGS

static QTestState *qts;

/* The front colour word at X coordinates (x, y), y down from the top. */
/* One command as the KONA X module stores it: word 0 in the slot, rest data. */
static void x_command(QTestState *s, uint32_t token, const uint32_t *args,
                      unsigned argc)
{
    qtest_writel(s, REG_COMMAND_SLOT(token), args[0]);
    for (unsigned i = 1; i < argc; i++) {
        qtest_writel(s, REG_COMMAND_DATA, args[i]);
    }
}

static void data_words(QTestState *s, const uint32_t *words, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        qtest_writel(s, REG_COMMAND_DATA, words[i]);
    }
}

static void copy_rgb_gc(uint32_t *gc, uint32_t pixel, uint32_t mask,
                         unsigned gx);

static void seed_rgb(QTestState *s, unsigned x, unsigned y, uint32_t value)
{
    uint32_t gc[13];

    copy_rgb_gc(gc, value, 0xffffff, 3);
    x_command(s, TOKEN_GC, gc, ARRAY_SIZE(gc));
    x_command(s, 0x154,
              (uint32_t[]){ (x << 16) | y, ((x + 1) << 16) | (y + 1) }, 2);
}

static void pixel_setup(QTestState *s, uint32_t mode, uint32_t src_pack,
                        uint32_t width, uint32_t height, uint32_t pad)
{
    x_command(s, TOKEN_GC, (uint32_t[]){ 0, 0, 0, 0, 0xf00fff, 0,
                0x180c, 0x40001, 1, 6, 5, 1, 1 }, 13);
    x_command(s, TOKEN_PIXEL_SETUP,
              (uint32_t[]){ mode, src_pack, 1, 8, width, height, pad }, 7);
}

static void pixel_write(QTestState *s, int32_t x, int32_t y)
{
    x_command(s, TOKEN_PIXEL_WRITE, (uint32_t[]){ x, y }, 2);
}

static void pixel_finish(QTestState *s)
{
    x_command(s, TOKEN_PIXEL_FINISH, (uint32_t[]){ 0 }, 1);
}

#define READ_PAGE UINT64_C(0x320000)
#define READ_SAVE UINT64_C(0x340000)
#define TOKEN_PIXEL_READ 0x138

static uint32_t read_guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
           (uint32_t)bytes[2] << 8 | bytes[3];
}

static void read_activate(QTestState *s, uint64_t save, uint64_t page)
{
    x_command(s, 0x1fd,
              (uint32_t[]){ 0x10000000 | (save >> 12),
                            0x9000 | (save & 0xfff), 0x10000 }, 3);
    x_command(s, 0x1f2,
              (uint32_t[]){ 0x10000000 | (page >> 12),
                            0x9000 | (page & 0xfff), 0x4000 }, 3);
}

static void read_gc(QTestState *s)
{
    x_command(s, TOKEN_GC,
              (uint32_t[]){ 0, 0, 0, 0, 0, 0,
                            0x180c, 0x40001, 1, 6, 5, 1, 1 }, 13);
}

static void read_setup(QTestState *s, unsigned width, unsigned height)
{
    x_command(s, TOKEN_PIXEL_SETUP,
              (uint32_t[]){ 2, 1, 0, 8, width, height, 0 }, 7);
}

static void read_prepare(QTestState *s, uint64_t page)
{
    qtest_memset(s, page, 0xa5, 0x4000);
    qtest_memset(s, page, 0, 4);
}

static void read_unchanged(QTestState *s, uint64_t page)
{
    uint8_t got[0x4000], expected[0x4000];

    memset(expected, 0xa5, sizeof(expected));
    memset(expected, 0, 4);
    kona_memread(s, page, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), expected, sizeof(expected));
}

static uint8_t read_pattern(unsigned x, unsigned y)
{
    static const uint8_t first[] = { 0, 1, 0x80, 0xff };

    return x < 4 && y == 0 ? first[x] : 31 * y + 17 * x;
}

/* Write unequal normalized indices through the existing eight-bit path. */
static void read_write_pattern(QTestState *s, int x, int y,
                               unsigned width, unsigned height)
{
    unsigned pitch = (width + 3) & ~3;

    pixel_setup(s, 0, 0, width, height, 0);
    pixel_write(s, x, y);
    for (unsigned r = 0; r < height; r++) {
        for (unsigned c = 0; c < pitch; c += 4) {
            uint32_t word = 0;

            for (unsigned k = 0; k < 4; k++) {
                word |= (uint32_t)read_pattern(c + k, r) << (24 - 8 * k);
            }
            data_words(s, &word, 1);
        }
    }
    pixel_finish(s);
}

static void read_assert_pattern(QTestState *s, uint64_t page,
                                unsigned width, unsigned height)
{
    unsigned pitch = width;
    unsigned len = pitch * height;
    g_autofree uint8_t *got = g_malloc(len);

    g_assert_cmphex(read_guest_word(s, page), ==, 1);
    g_assert_cmphex(read_guest_word(s, page + 4), ==, 0xa5a5a5a5);
    kona_memread(s, page + 8, got, len);
    for (unsigned r = 0; r < height; r++) {
        for (unsigned c = 0; c < pitch; c++) {
            g_assert_cmphex(got[r * pitch + c], ==,
                            read_pattern(c, r));
        }
    }
    if (len < 0x4000 - 8) {
        g_assert_cmphex(read_guest_word(s, page + 8 + len), ==, 0xa5a5a5a5);
    }
}

static void read_scene(QTestState *s)
{
    read_activate(s, READ_SAVE, READ_PAGE);
    read_gc(s);
    read_write_pattern(s, 454, 700, 6, 20);
    read_setup(s, 6, 20);
}

/*
 * A refused read still completes, so the X server waiting on word 0 goes
 * on: every byte after the header is zero and word 0 is set. Word 1 is
 * not part of the reply.
 */
static void read_answered_zero(QTestState *s, uint64_t page)
{
    uint8_t got[0x4000], expected[0x4000];

    memset(expected, 0, sizeof(expected));
    expected[3] = 1;
    memset(expected + 4, 0xa5, 4);
    kona_memread(s, page, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), expected, sizeof(expected));
}

static void read_refused(QTestState *s, int32_t x, int32_t y)
{
    read_prepare(s, READ_PAGE);
    x_command(s, TOKEN_PIXEL_READ, (uint32_t[]){ x, y }, 2);
    read_answered_zero(s, READ_PAGE);
}

/* With no return page of its own the context's read is not answered. */
static void read_unanswered(QTestState *s, int32_t x, int32_t y)
{
    read_prepare(s, READ_PAGE);
    x_command(s, TOKEN_PIXEL_READ, (uint32_t[]){ x, y }, 2);
    read_unchanged(s, READ_PAGE);
}

static void read_supported(QTestState *s)
{
    read_prepare(s, READ_PAGE);
    x_command(s, TOKEN_PIXEL_READ, (uint32_t[]){ 454, 700 }, 2);
    read_assert_pattern(s, READ_PAGE, 6, 20);
}

static void test_read_shapes(void)
{
    static const unsigned shapes[][4] = {
        { 0, 0, 1, 3 }, { 1276, 0, 4, 2 }, { 0, 1022, 5, 2 },
        { 1273, 1021, 7, 3 }, { 193, 301, 184, 89 },
    };

    qtest_system_reset(qts);
    read_activate(qts, READ_SAVE, READ_PAGE);
    read_gc(qts);
    for (unsigned k = 0; k < ARRAY_SIZE(shapes); k++) {
        unsigned x = shapes[k][0], y = shapes[k][1];
        unsigned width = shapes[k][2], height = shapes[k][3];

        read_write_pattern(qts, x, y, width, height);
        read_setup(qts, width, height);
        read_prepare(qts, READ_PAGE);
        x_command(qts, TOKEN_PIXEL_READ, (uint32_t[]){ x, y }, 2);
        read_assert_pattern(qts, READ_PAGE, width, height);
    }
    read_setup(qts, 184, 90);
    read_refused(qts, 193, 301);
}

/* Source byte values remain independent of colour maps and write state. */
static void test_read_ignores_write_state(void)
{
    qtest_system_reset(qts);
    read_scene(qts);
    read_supported(qts);
    x_command(qts, TOKEN_COLOR_MAP,
              (uint32_t[]){ X_MAP_WINDOW, 1, 0x3ff00000 }, 3);
    x_command(qts, TOKEN_POSITION, (uint32_t[]){ 91, 37, 7, 9 }, 4);
    x_command(qts, TOKEN_CLIP, (uint32_t[]){ 1, 0, 0, 10, 10 }, 5);
    x_command(qts, 0x12d, (uint32_t[]){ 0, 0, 1, 1 }, 4);
    x_command(qts, 0x13d, (uint32_t[]){ 1, 6, 2, 0, 0 }, 5);
    x_command(qts, 0x13c, (uint32_t[]){ 1 }, 1);
    read_supported(qts);
}

static void test_read_gc_predicates(void)
{
    static const uint32_t forms[][13] = {
        { 0, 0, 0, 0, 0, 0, 0x180c, 0x40001, 1, 6, 5, 1, 1 },
        { 0, 0, 0, 0, 0, 0, 0xc, 1, 1, 6, 0, 1, 1 },
    };
    uint32_t gc[13];

    qtest_system_reset(qts);
    read_scene(qts);
    for (unsigned f = 0; f < ARRAY_SIZE(forms); f++) {
        x_command(qts, TOKEN_GC, forms[f], 13);
        read_supported(qts);
        for (unsigned k = 0; k < 6; k++) {
            memcpy(gc, forms[f], sizeof(gc));
            gc[k] = 0xdeadbeef;
            x_command(qts, TOKEN_GC, gc, 13);
            read_supported(qts);
        }
        for (unsigned k = 6; k < 13; k++) {
            memcpy(gc, forms[f], sizeof(gc));
            gc[k] ^= 2;
            x_command(qts, TOKEN_GC, gc, 13);
            read_refused(qts, 454, 700);
        }
    }
    read_gc(qts);
    read_supported(qts);
}

static void test_read_setup_refused(void)
{
    static const uint32_t changes[][2] = {
        { 0, 0 }, { 0, 0x12 }, { 1, 0 }, { 1, 2 }, { 2, 1 },
        { 3, 0 }, { 3, 16 }, { 4, 0 }, { 5, 0 }, { 6, 1 },
        { 4, UINT32_MAX }, { 5, UINT32_MAX }, { 4, 1280 },
    };
    uint32_t setup[7];

    qtest_system_reset(qts);
    read_scene(qts);
    for (unsigned k = 0; k < ARRAY_SIZE(changes); k++) {
        memcpy(setup, (uint32_t[]){ 2, 1, 0, 8, 6, 20, 0 }, sizeof(setup));
        setup[changes[k][0]] = changes[k][1];
        x_command(qts, TOKEN_PIXEL_SETUP, setup, 7);
        read_refused(qts, 454, 700);
    }
    read_setup(qts, 6, 20);
    read_supported(qts);
}

static void read_deactivate(QTestState *s)
{
    x_command(s, 0x1fc, (uint32_t[]){ 0 }, 1);
}

static void read_restore(QTestState *s, uint64_t save)
{
    x_command(s, 0x1f9,
              (uint32_t[]){ read_guest_word(s, save),
                            0x10000000 | (save >> 12),
                            0x9000 | (save & 0xfff), 0xedededed }, 4);
}

/*
 * Nine activations no longer evict the first context's record, so its
 * restored read returns to its own page.
 */
static void test_read_context_retained(void)
{
    qtest_system_reset(qts);
    read_scene(qts);
    read_deactivate(qts);
    for (unsigned k = 1; k < 9; k++) {
        read_activate(qts, READ_SAVE + k * 0x20000,
                       READ_PAGE + k * 0x10000);
        read_deactivate(qts);
    }
    read_restore(qts, READ_SAVE);
    read_gc(qts);
    read_setup(qts, 6, 20);
    read_supported(qts);
}

/* Selector-shaped programmed-I/O words remain pixel data until count zero. */
static void test_read_inside_write(void)
{
    static const uint8_t bytes[] = {
        0, 0, 1, 0x38, 0, 0, 1, 0x29, 0, 0, 1, 0x36,
    };
    uint8_t got[12];

    qtest_system_reset(qts);
    read_activate(qts, READ_SAVE, READ_PAGE);
    read_gc(qts);
    read_prepare(qts, READ_PAGE);
    pixel_setup(qts, 0, 0, 4, 3, 0);
    pixel_write(qts, 454, 700);
    data_words(qts, (uint32_t[]){ 0x138, 0x129, 0x136 }, 3);
    read_unchanged(qts, READ_PAGE);
    pixel_finish(qts);
    read_setup(qts, 4, 3);
    x_command(qts, TOKEN_PIXEL_READ, (uint32_t[]){ 454, 700 }, 2);
    g_assert_cmphex(read_guest_word(qts, READ_PAGE), ==, 1);
    kona_memread(qts, READ_PAGE + 8, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), bytes, sizeof(bytes));
}

static void test_read_open_dma_write_refused(void)
{
    qtest_system_reset(qts);
    read_scene(qts);
    pixel_setup(qts, 0x10, 0, 4, 2, 0);
    pixel_write(qts, 454, 700);
    read_refused(qts, 454, 700);
    pixel_finish(qts);
    read_gc(qts);
    read_setup(qts, 6, 20);
    read_supported(qts);
}

static void test_read_empty_bitmap_retains_state(void)
{
    qtest_system_reset(qts);
    read_scene(qts);
    qtest_writel(qts, REG_COMMAND, 1);
    qtest_writel(qts, REG_COMMAND, 0xa);
    for (unsigned i = 0; i < 6; i++) {
        qtest_writel(qts, REG_COMMAND, 0);
    }
    read_supported(qts);
}

static void test_read_state_migrates(gconstpointer opaque)
{
    unsigned state = GPOINTER_TO_UINT(opaque);
    g_autofree char *tmpfs = NULL, *uri = NULL, *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-read-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);
    from = qtest_init(MACHINE_ARGS);
    dest_args = g_strdup_printf(MACHINE_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);
    read_scene(from);
    read_prepare(from, READ_PAGE);
    if (state == 1) {
        qtest_writel(from, REG_COMMAND_SLOT(TOKEN_PIXEL_READ), 454);
    } else if (state == 2) {
        read_deactivate(from);
        read_restore(from, READ_SAVE);
    }
    sgi_migrate_stopped(from, uri);
    if (state == 1) {
        qtest_writel(to, REG_COMMAND_DATA, 700);
        read_assert_pattern(to, READ_PAGE, 6, 20);
    } else if (state == 2) {
        x_command(to, TOKEN_PIXEL_READ, (uint32_t[]){ 454, 700 }, 2);
        read_answered_zero(to, READ_PAGE);
        read_gc(to);
        read_setup(to, 6, 20);
        read_supported(to);
    } else {
        read_supported(to);
    }
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/* GL uses the ordinary command port; kernel transitions use kick framing. */
static void read_gl_command(QTestState *s, uint32_t token,
                            const uint32_t *args, unsigned count, bool kicked)
{
    if (kicked) {
        qtest_writel(s, KONA_REG(0xc00108), 0x30000);
    }
    qtest_writel(s, REG_COMMAND, token);
    if (kicked) {
        qtest_writel(s, KONA_REG(0xc00108), 0x10000);
    }
    for (unsigned i = 0; i < count; i++) {
        qtest_writel(s, REG_COMMAND, args[i]);
    }
    if (kicked) {
        qtest_writel(s, KONA_REG(0xc00108), 0);
    }
}

#define READ_OTHER_PAGE UINT64_C(0x360000)

static void test_read_reset_partial(void)
{
    qtest_system_reset(qts);
    read_scene(qts);
    qtest_writel(qts, REG_COMMAND_SLOT(TOKEN_PIXEL_READ), 454);
    qtest_system_reset(qts);
    read_unanswered(qts, 454, 700);
    read_scene(qts);
    read_supported(qts);
}

#define COPY_XY(x, y) (((uint32_t)(uint16_t)(x) << 16) | (uint16_t)(y))

/* Independently pack the reviewed RGB8 colour and component masks. */
static void copy_rgb_gc(uint32_t *gc, uint32_t rgb, uint32_t mask,
                         unsigned gx)
{
    uint64_t color = 0x1ffe;
    uint32_t fields[3];

    for (unsigned i = 0; i < 3; i++) {
        unsigned byte = (rgb >> (8 * i)) & 0xff;
        unsigned mask_byte = (mask >> (8 * i)) & 0xff;

        color |= (uint64_t)((byte << 4) | (byte >> 4)) << (14 + 13 * i);
        fields[i] = (mask_byte << 4) | (mask_byte >> 4);
    }
    memset(gc, 0, 13 * sizeof(*gc));
    gc[0] = color >> 32;
    gc[1] = color;
    gc[3] = 0x1ffe;
    gc[4] = fields[2] | (fields[1] << 12);
    gc[5] = 0xfff000 | fields[0];
    gc[6] = 4;
    gc[7] = gc[8] = 1;
    gc[9] = gx * 2;
}

static void index12_gc(QTestState *s, uint32_t mask, unsigned gx)
{
    uint32_t gc[13] = { 0x12300, 0, 0, 0, 0, 0,
                       0x180c, 0x40001, 1, 0, 5, 1, 1 };
    uint32_t native_mask = (mask << 4) | 15;

    gc[4] = (native_mask >> 4) | ((native_mask & 15) << 20);
    gc[9] = gx * 2;
    x_command(s, TOKEN_GC, gc, ARRAY_SIZE(gc));
}

static void read_dma_clear_notifications(QTestState *s, uint64_t page)
{
    uint8_t hub[8];

    read_prepare(s, page);
    qtest_writel(s, REG_INT_CAUSE, 0xffffffff);
    for (unsigned vector = 0x10; vector <= 0x11; vector++) {
        stq_be_p(hub, vector);
        g_assert_true(qtest_memwrite_cpu(s, 0, HUB_LOCAL + 0x90,
                                         hub, sizeof(hub)));
    }
}

static uint32_t read_rgb_pattern(unsigned x, unsigned y)
{
    static const uint32_t pixels[] = {
        0x000001, 0xff0000, 0x0080ff,
        0x962ca5, 0x01fe80, 0xfffefd,
        0x001122, 0x123456, 0xabcdef,
    };

    return pixels[y * 3 + x];
}

static void read_rgb_gc(QTestState *s)
{
    x_command(s, TOKEN_GC,
              (uint32_t[]) { 0, 0, 0, 0, 0, 0,
                             0x2804, 0x60001, 1, 6, 8, 0, 0 }, 13);
}

static void read_rgb_scene(QTestState *s)
{
    for (unsigned y = 0; y < 3; y++) {
        for (unsigned x = 0; x < 3; x++) {
            seed_rgb(s, 10 + x, 20 + y, read_rgb_pattern(x, y));
        }
    }
    read_rgb_gc(s);
    x_command(s, TOKEN_PIXEL_SETUP,
              (uint32_t[]) { 2, 2, 2, -8, 3, 3, 0 }, 7);
}

static void test_read_dma(gconstpointer opaque)
{
    unsigned value = GPOINTER_TO_UINT(opaque), mode = value % 32;
    bool rgb = value >= 32;
    bool halfword = !rgb && (mode == 2 || mode == 3 || mode == 10);
    bool strided = mode == 1 || mode == 3 || mode == 19;
    /* A refused source still completes, with zeros in the layout's bytes. */
    bool zeroed = mode == 14 || mode == 21 || mode == 23 || mode == 24 ||
                  (mode == 20 && !rgb);
    bool refused = mode >= 11 && mode != 25 && !zeroed;
    unsigned width = mode == 25 ? 1280 : 3;
    unsigned height = mode == 25 ? 16 : 3;
    unsigned bytes = rgb ? 4 : halfword ? 2 : 1;
    unsigned row_bytes = width * bytes, total = row_bytes * height;
    unsigned phase = mode == 4 ? 3 : 0;
    unsigned gap = mode == 19 ? 16384 - row_bytes : strided ? 5 : 0;
    unsigned pitch = strided ? row_bytes + gap : row_bytes;
    const uint64_t destination = 0x380000, reason_page = 0x300000;
    const uint32_t index = 0x13579bdf;
    uint32_t descriptor[] = { 0, 0x9000 | phase, total,
                             strided ? row_bytes : total, gap, 0 };
    uint32_t coordinates[] = { mode == 25 ? 0 : 10, 20 };
    static const uint32_t native[] = {
        0x00010123, 0x0abc0bad, 0x0fed0800,
        0x0fff0bad, 0x005609ab, 0x00000bad,
    };
    static const uint16_t indices[] = {
        1, 0x123, 0xabc, 0xfed, 0x800, 0xfff, 0x056, 0x9ab, 0,
    };
    g_autofree uint8_t *expected = g_malloc0(0x10000);
    g_autofree uint8_t *actual = g_malloc(0x10000);
    uint8_t reason[0x4000], got_reason[0x4000], hub[8];
    g_autofree char *dir = NULL, *uri = NULL;
    GError *error = NULL;
    bool migrates = mode == 6 || mode == 7 || mode == 8 || mode == 9 ||
                    mode == 10;
    QTestState *from = migrates ? qtest_init(MACHINE_ARGS) : NULL;
    QTestState *to = NULL, *s = migrates ? from : qts;

    if (!migrates) {
        qtest_system_reset(qts);
    }

    read_activate(s, READ_SAVE, READ_PAGE);
    if (rgb) {
        read_rgb_scene(s);
    } else if (halfword) {
        index12_gc(s, 0xfff, 3);
        x_command(s, TOKEN_PIXEL_SETUP,
                  (uint32_t[]){ 0, 1, 1, 4, 3, 3, 0 }, 7);
        pixel_write(s, 10, 20);
        data_words(s, native, ARRAY_SIZE(native));
        pixel_finish(s);
    } else {
        read_write_pattern(s, coordinates[0], 20, width, height);
    }
    if (rgb) {
        read_rgb_gc(s);
    } else {
        read_gc(s);
    }
    x_command(s, TOKEN_PIXEL_SETUP,
              (uint32_t[]) { 2, rgb ? 2 : 1, rgb ? 2 : halfword ? 1 : 0,
                             rgb ? -8 : halfword ? 12 : 8,
                             width, height, 0 }, 7);
    read_gl_command(s, 0x1f1,
                    (uint32_t[]){ 0x10000300, 0x9000, 0x4000 }, 3, true);
    qtest_writel(s, KONA_REG(0x000034), 0x98000);
    qtest_writel(s, KONA_REG(0x00003c), 0x1800090);
    qtest_writel(s, KONA_REG(0x00005c), 0x3e2210);
    qtest_writel(s, KONA_REG(0x100000), mode == 18 ? 0 : 0x20000380);
    if (mode == 25) {
        qtest_writel(s, KONA_REG(0x100004), 0x20000384);
    }
    read_prepare(s, READ_PAGE);
    read_dma_clear_notifications(s, reason_page);
    qtest_memset(s, destination, 0xa5, 0x10000);
    if (mode == 11) {
        descriptor[2]--;
    } else if (mode == 12) {
        descriptor[3] = 1;
    } else if (mode == 13) {
        descriptor[5] = 0x100;
    } else if (mode == 14) {
        if (rgb) {
            read_write_pattern(s, 12, 22, 1, 1);
            read_rgb_gc(s);
            x_command(s, TOKEN_PIXEL_SETUP,
                      (uint32_t[]) { 2, 2, 2, -8, 3, 3, 0 }, 7);
        } else {
            seed_rgb(s, 12, 22, 0xabcdef);
            read_gc(s);
        }
    } else if (mode == 20) {
        x_command(s, TOKEN_PIXEL_SETUP,
                  (uint32_t[]){ 2, 1, 0, 9, 3, 3, 0 }, 7);
    } else if (mode == 21) {
        x_command(s, TOKEN_GC, (uint32_t[13]) { 0 }, 13);
    } else if (mode == 22) {
        x_command(s, 0x1f2, (uint32_t[]){ 0x100003c0, 0x9000, 0x4000 }, 3);
    } else if (mode == 23) {
        coordinates[0] = -1;
    } else if (mode == 24) {
        coordinates[0] = 1279;
    }
    read_gl_command(s, 0x1f5, descriptor, 6, true);
    if (mode == 8) {
        x_command(s, TOKEN_PIXEL_READ, coordinates, 1);
    }
    if (mode == 7 || mode == 8) {
        dir = g_dir_make_tmp("kona-x-read-dma-XXXXXX", &error);
        g_assert_no_error(error);
        uri = g_strdup_printf("unix:%s/migrate.sock", dir);
        to = qtest_initf("%s -incoming %s", MACHINE_ARGS, uri);
        sgi_migrate_stopped(from, uri);
        s = to;
    }
    if (mode == 8) {
        qtest_writel(s, REG_COMMAND_DATA, coordinates[1]);
    } else if (mode != 26) {
        x_command(s, TOKEN_PIXEL_READ, coordinates, 2);
    }
    read_unchanged(s, READ_PAGE);
    kona_memread(s, destination, actual, 0x10000);
    memset(expected, 0xa5, 0x10000);
    g_assert_cmpmem(actual, 0x10000, expected, 0x10000);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & 0x20, ==, 0);
    if (mode == 5) {
        read_write_pattern(s, 10, 20, 1, 1);
        seed_rgb(s, 12, 22, 0x123456);
    } else if (mode == 15) {
        x_command(s, 0x1fc, (uint32_t[]){ 0 }, 1);
        read_activate(s, READ_SAVE, READ_PAGE);
    } else if (mode == 16) {
        x_command(s, TOKEN_PIXEL_READ, coordinates, 2);
    } else if (mode == 17) {
        read_gl_command(s, 0x39, (uint32_t[]){ 0, 0, 3, 3, 4, 1, 0 },
                        7, false);
    } else if (mode == 27) {
        x_command(s, TOKEN_PIXEL_READ, coordinates, 1);
        x_command(s, 0x1fc, (uint32_t[]){ 0 }, 1);
        read_activate(s, READ_SAVE, READ_PAGE);
    }
    if (mode == 15 || mode == 27) {
        g_assert_cmphex(read_guest_word(s, reason_page), ==, 0x101);
        read_dma_clear_notifications(s, reason_page);
    }
    if (mode == 9) {
        read_gl_command(s, 0x1f6, (uint32_t[]){ 0x100 }, 1, true);
    }
    if (mode == 6 || mode == 9 || mode == 10) {
        dir = g_dir_make_tmp("kona-x-read-staged-XXXXXX", &error);
        g_assert_no_error(error);
        uri = g_strdup_printf("unix:%s/migrate.sock", dir);
        to = qtest_initf("%s -incoming %s", MACHINE_ARGS, uri);
        sgi_migrate_stopped(from, uri);
        s = to;
    }
    if (mode == 9) {
        qtest_writel(s, REG_COMMAND, index);
    } else {
        read_gl_command(s, 0x1f6, (uint32_t[]){ 0x100, index }, 2, true);
    }
    if (!refused) {
        for (unsigned r = 0; r < height; r++) {
            for (unsigned c = 0; c < width; c++) {
                uint8_t *out = expected + phase + r * pitch + c * bytes;

                if (zeroed) {
                    memset(out, 0, bytes);
                } else if (rgb) {
                    stl_be_p(out, read_rgb_pattern(c, r));
                } else if (halfword) {
                    stw_be_p(out, indices[r * width + c]);
                } else {
                    *out = read_pattern(c, r);
                }
            }
        }
    }
    kona_memread(s, destination, actual, 0x10000);
    g_assert_cmpmem(actual, 0x10000, expected, 0x10000);
    memset(reason, 0xa5, sizeof(reason));
    memset(reason, 0, 4);
    if (!refused) {
        stl_be_p(reason, 0x100);
        stl_be_p(reason + 4, index);
        stl_be_p(reason + 8, 0);
        stl_be_p(reason + 12, 0);
    }
    kona_memread(s, reason_page, got_reason, sizeof(got_reason));
    g_assert_cmpmem(got_reason, sizeof(got_reason), reason, sizeof(reason));
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & 0x20, ==,
                    refused ? 0 : 0x20);
    g_assert_true(qtest_memread_cpu(s, 0, HUB_LOCAL + PI_INT_PEND0,
                                   hub, sizeof(hub)));
    g_assert_cmphex(ldq_be_p(hub) & (UINT64_C(1) << 0x11), ==,
                    refused ? 0 : UINT64_C(1) << 0x11);
    g_assert_cmphex(ldq_be_p(hub) & (UINT64_C(1) << 0x10), ==, 0);
    read_unchanged(s, READ_PAGE);
    if (to) {
        qtest_quit(to);
        g_rmdir(dir);
    }
    if (from) {
        qtest_quit(from);
    }
}

static void test_read_rgb(gconstpointer opaque)
{
    unsigned mode = GPOINTER_TO_UINT(opaque);
    bool refused = mode >= 1 && mode <= 3;
    bool migrates = mode == 4 || mode == 5;
    uint8_t got[0x4000], expected[0x4000];
    g_autofree char *dir = NULL, *uri = NULL;
    GError *error = NULL;
    QTestState *from = migrates ? qtest_init(MACHINE_ARGS) : NULL;
    QTestState *to = NULL, *s = migrates ? from : qts;

    if (!migrates) {
        qtest_system_reset(qts);
    }

    read_activate(s, READ_SAVE, READ_PAGE);
    read_rgb_scene(s);
    if (mode == 1) {
        read_write_pattern(s, 12, 22, 1, 1);
        read_rgb_gc(s);
        x_command(s, TOKEN_PIXEL_SETUP,
                  (uint32_t[]) { 2, 2, 2, -8, 3, 3, 0 }, 7);
    } else if (mode == 2) {
        x_command(s, TOKEN_PIXEL_SETUP,
                  (uint32_t[]) { 2, 2, 2, 8, 3, 3, 0 }, 7);
    } else if (mode == 3) {
        read_gc(s);
    } else if (mode == 6) {
        x_command(s, TOKEN_POSITION, (uint32_t[]) { 90, 70, 1, 1 }, 4);
        x_command(s, TOKEN_CLIP, (uint32_t[]) { 1, 0, 0, 1, 1 }, 5);
    } else if (mode == 7) {
        x_command(s, TOKEN_COLOR_MAP,
                  (uint32_t[]) { X_MAP_WINDOW, 1, 0x3ff00000 }, 3);
    }
    read_prepare(s, READ_PAGE);
    if (mode == 4) {
        x_command(s, TOKEN_PIXEL_READ, (uint32_t[]) { 10 }, 1);
    }
    if (mode == 4 || mode == 5) {
        dir = g_dir_make_tmp("kona-rgb-read-XXXXXX", &error);
        g_assert_no_error(error);
        uri = g_strdup_printf("unix:%s/migrate.sock", dir);
        to = qtest_initf("%s -incoming %s", MACHINE_ARGS, uri);
        sgi_migrate_stopped(from, uri);
        s = to;
    }
    if (mode == 4) {
        qtest_writel(s, REG_COMMAND_DATA, 20);
    } else {
        x_command(s, TOKEN_PIXEL_READ, (uint32_t[]) { 10, 20 }, 2);
    }
    memset(expected, 0xa5, sizeof(expected));
    memset(expected, 0, 4);
    if (refused) {
        /* Answered all the same, with zeros after the header. */
        memset(expected + 8, 0, sizeof(expected) - 8);
        stl_be_p(expected, 1);
    } else {
        stl_be_p(expected, 1);
        for (unsigned y = 0; y < 3; y++) {
            for (unsigned x = 0; x < 3; x++) {
                stl_be_p(expected + 8 + 4 * (y * 3 + x),
                         read_rgb_pattern(x, y));
            }
        }
    }
    kona_memread(s, READ_PAGE, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), expected, sizeof(expected));
    if (to) {
        qtest_quit(to);
        g_rmdir(dir);
    }
    if (from) {
        qtest_quit(from);
    }
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    qts = qtest_init(MACHINE_ARGS);
    static const char *read_dma_cases[] = {
        "contiguous-byte", "strided-byte", "contiguous-halfword",
        "strided-halfword", "unaligned", "captured-source", "staged-migrates",
        "descriptor-migrates", "partial-read-migrates",
        "partial-finish-migrates", "halfword-migrates", "wrong-total",
        "wrong-line", "nonzero-final-word", "late-source-tag",
        "context-changed", "duplicate-read", "mixed-gl-read", "missing-map",
        "late-missing-map", "bad-setup", "bad-gc", NULL, "negative-source",
        "outside-source",
        "larger-than-return-page", "missing-read", "framing-abort",
    };
    for (unsigned mode = 0; mode < ARRAY_SIZE(read_dma_cases); mode++) {
        g_autofree char *name = NULL;

        if (!read_dma_cases[mode]) {
            continue;
        }
        name = g_strdup_printf("sn0/origin2000/kona-pixel/read-dma/%s",
                               read_dma_cases[mode]);

        qtest_add_data_func(name, GUINT_TO_POINTER(mode),
                            test_read_dma);
    }
    for (unsigned mode = 0; mode < ARRAY_SIZE(read_dma_cases); mode++) {
        g_autofree char *name = NULL;

        if (!read_dma_cases[mode] || mode == 2 || mode == 3 || mode == 10 ||
            mode == 14 || mode == 25) {
            continue;
        }
        name = g_strdup_printf("sn0/origin2000/kona-pixel/read-rgb-dma/%s",
                               read_dma_cases[mode]);

        qtest_add_data_func(name, GUINT_TO_POINTER(32 + mode),
                            test_read_dma);
    }
    static const char *read_rgb_cases[] = {
        "rows", NULL, "wrong-shift", "indexed-gc", "partial-migrates",
        "state-migrates",
        "ignores-write-state", "ignores-colour-map",
    };
    for (unsigned mode = 0; mode < ARRAY_SIZE(read_rgb_cases); mode++) {
        g_autofree char *name = NULL;

        if (!read_rgb_cases[mode]) {
            continue;
        }
        name = g_strdup_printf("sn0/origin2000/kona-pixel/read-rgb/%s",
                               read_rgb_cases[mode]);

        qtest_add_data_func(name, GUINT_TO_POINTER(mode), test_read_rgb);
    }
    qtest_add_func("sn0/origin2000/kona-pixel/read-shapes", test_read_shapes);
    qtest_add_func("sn0/origin2000/kona-pixel/read-write-state",
                   test_read_ignores_write_state);
    qtest_add_func("sn0/origin2000/kona-pixel/read-gc-predicates",
                   test_read_gc_predicates);
    qtest_add_func("sn0/origin2000/kona-pixel/read-setup-refused",
                   test_read_setup_refused);
    qtest_add_func("sn0/origin2000/kona-pixel/read-context-retained",
                   test_read_context_retained);
    qtest_add_func("sn0/origin2000/kona-pixel/read-inside-write",
                   test_read_inside_write);
    qtest_add_func("sn0/origin2000/kona-pixel/read-dma-write-refused",
                   test_read_open_dma_write_refused);
    qtest_add_data_func("sn0/origin2000/kona-pixel/read-state-migrates",
                        GUINT_TO_POINTER(0), test_read_state_migrates);
    qtest_add_func("sn0/origin2000/kona-pixel/read-reset-partial",
                   test_read_reset_partial);




    qtest_add_func("sn0/origin2000/kona-pixel/read-empty-bitmap-retains-state",
                   test_read_empty_bitmap_retains_state);

    ret = g_test_run();
    qtest_quit(qts);
    return ret;
}
