/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Rust GBE row resolver against a frozen C copy of the old resolver, over
 * seeded random states and RAM: rows, final state and log must match.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/rcu.h"
#include "hw/display/sgi/gbe-scan.h"
#include "gbe-scan-reference.h"

#define RAM_LIMIT 0x180000u
#define DID_PAGE 0x40u
#define MAX_WIDTH 96
#define MAX_ROWS 20

typedef struct Ram {
    uint64_t seed;
    uint8_t did[65536];
} Ram;

typedef struct Opts {
    bool clean;             /* no invalid state: every register is usable */
    int depth;              /* -1: random */
    int mode;
    int buffer;
    int gamma_bypass;
    int cursor;             /* 0 off, 1 crosshair, 2 glyph, -1 random */
} Opts;

typedef struct Totals {
    uint64_t pixels, lit, log_lines;
} Totals;

static const Opts random_opts = { false, -1, -1, -1, -1, -1 };

static uint64_t mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

static bool ram_read(void *opaque, uint64_t addr, void *buf, size_t len)
{
    Ram *ram = opaque;
    uint64_t did = (uint64_t)DID_PAGE << 16;
    uint8_t *out = buf;

    if (addr >= did && addr + len <= did + sizeof(ram->did)) {
        memcpy(buf, ram->did + (addr - did), len);
        return true;
    }
    if (addr + len > RAM_LIMIT) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        out[i] = mix(ram->seed ^ (addr + i) >> 3) >> (((addr + i) & 7) * 8);
    }
    return true;
}

static void log_unsupported(void *opaque, const char *what)
{
    gbe_unsupported(what);
}

static unsigned rnd(GRand *r, unsigned lo, unsigned hi)
{
    return g_rand_int_range(r, lo, hi + 1);
}

static bool chance(GRand *r, unsigned percent)
{
    return g_rand_int_range(r, 0, 100) < percent;
}

static void build_did(GRand *r, Ram *ram, bool clean)
{
    unsigned rows = rnd(r, 1, 6), end = 0;

    memset(ram->did, 0, sizeof(ram->did));
    for (unsigned i = 0; i < rows; i++) {
        unsigned runs = rnd(r, 1, 4), x_end = 0;
        uint32_t row;

        end = i == rows - 1 ? 2047 : MIN(end + rnd(r, 1, 6), 2046);
        row = end | (i + 1) << 19;
        stl_be_p(ram->did + i * 4, row);
        for (unsigned j = 0; j < runs; j++) {
            x_end = j == runs - 1 ? 2047 : MIN(x_end + rnd(r, 1, 60), 2046);
            stw_be_p(ram->did + (i + 1) * 512 + j * 2,
                     x_end | rnd(r, 0, 31) << 11);
        }
        if (!clean && chance(r, 4)) {
            /* A run that ends before the previous one: malformed. */
            stw_be_p(ram->did + (i + 1) * 512 + (runs > 1 ? 2 : 0), 0);
        }
    }
    if (!clean && chance(r, 4)) {
        stl_be_p(ram->did, 0);
    }
}

static void fill_plane(GRand *r, GBEScan *s, unsigned plane, uint32_t shape,
                       bool clean)
{
    unsigned tiles = ((shape >> 5) & 255) + !!(shape & 31);
    unsigned height = s->frm[1] >> 16;
    unsigned count = tiles * DIV_ROUND_UP(height, 128);

    if (!clean && chance(r, 8)) {
        count = rnd(r, 0, count);
    }
    s->list_count[plane] = count;
    for (unsigned i = 0; i < count; i++) {
        s->lists[plane][i] = chance(r, 8) ? 0 : rnd(r, 1, 0x17);
        if (!clean && chance(r, 3)) {
            s->lists[plane][i] = 0x19;      /* beyond RAM */
        }
    }
}

static void fill_state(GRand *r, GBEScan *s, Ram *ram, const Opts *o,
                       unsigned *width, unsigned *rows)
{
    bool clean = o->clean;
    unsigned xp = rnd(r, 120, 300), yp = rnd(r, 30, 64);
    unsigned start = rnd(r, 0, 40), len = rnd(r, 50, 100);
    unsigned depth = o->depth >= 0 ? o->depth : rnd(r, 0, chance(r, 4) ? 3 : 2);
    unsigned whole = rnd(r, 0, 2), rhs = rnd(r, 0, 3);
    unsigned height = rnd(r, clean ? 8 : 1, 40);

    memset(s, 0, sizeof(*s));
    ram->seed = g_rand_int(r);
    if (!clean && chance(r, 6)) {
        xp = rnd(r, 0, 54);
    }
    if (!whole && !rhs) {
        whole = 1;
    }
    *width = rnd(r, 40, MAX_WIDTH);
    *rows = rnd(r, 6, MAX_ROWS);

    s->vt[1] = yp << 12 | xp;
    s->vt[4] = rnd(r, 0, yp - 1) << 12;
    s->vt[13] = rnd(r, 0, xp / 4) << 12;
    s->vt[13] |= MIN(gbe_hi(s->vt[13]) + len, xp);
    s->vt[14] = rnd(r, 0, yp / 4) << 12;
    s->vt[14] |= MIN(gbe_hi(s->vt[14]) + rnd(r, 4, 24), yp);
    s->vt[15] = start;
    s->vt[16] = rnd(r, 0, 6);
    s->vt[17] = (rnd(r, 0, 5) & 4095) << 12 | rnd(r, 0, 40);
    s->vt[18] = (rnd(r, 0, 5) & 4095) << 12 | rnd(r, 0, 20);
    if (!clean && chance(r, 5)) {
        s->vt[13] = g_rand_int(r) & 0xffffff;
    }
    if (!clean && chance(r, 5)) {
        s->vt[14] = g_rand_int(r) & 0xffffff;
    }
    if (!clean && chance(r, 20)) {
        s->invalid_timing_reported = g_rand_int(r) & 0xfffff;
    }

    s->frm[0] = depth << 13 | whole << 5 | rhs;
    s->frm[1] = height << 16;
    s->frm[2] = 1;
    if (!clean && chance(r, 4)) {
        s->frm[0] |= BIT(15);
    }
    if (!clean && chance(r, 4)) {
        s->frm[2] = 0;
    }
    fill_plane(r, s, 0, s->frm[0], clean);
    if (chance(r, 50)) {
        s->ovr[0] = rnd(r, 0, 1) << 5 | rnd(r, 0, 3);
        s->ovr[1] = 1;
        if (!s->ovr[0]) {
            s->ovr[0] = 1 << 5;
        }
        if (!clean && chance(r, 5)) {
            s->ovr[0] |= BIT(13);
        }
        fill_plane(r, s, 1, s->ovr[0], clean);
    }

    for (unsigned i = 0; i < 32; i++) {
        unsigned mode = o->mode >= 0 ? o->mode : rnd(r, 0, clean ? 5 : 7);
        unsigned buffer = o->buffer >= 0 ? o->buffer :
                          rnd(r, clean ? 1 : 0, 3);
        unsigned bypass = o->gamma_bypass >= 0 ? o->gamma_bypass :
                          rnd(r, 0, 1);

        s->wid[i] = rnd(r, 0, clean ? 17 : 31) << 5 | bypass << 10 |
                    mode << 2 | buffer;
        s->wid_written[i] = chance(r, 90);
    }
    for (unsigned i = 0; i < GBE_CMAP_COUNT; i++) {
        s->cmap[i] = g_rand_int(r) & 0xffffff00u;
        s->cmap_written[i] = clean || chance(r, 90);
    }
    for (unsigned i = 0; i < 256; i++) {
        s->gmap[i] = g_rand_int(r) & 0xffffff00u;
        s->gmap_written[i] = clean || chance(r, 90);
    }
    s->crs[0] = rnd(r, 0, 0x60) | rnd(r, 0, 20) << 16;
    s->crs[1] = o->cursor >= 0 ? (o->cursor == 1 ? 3 : o->cursor == 2 ? 1 : 0) :
                rnd(r, 0, 3);
    for (unsigned i = 2; i < 5; i++) {
        s->crs[i] = g_rand_int(r) & 0xffffff00u;
    }
    for (unsigned i = 0; i < 64; i++) {
        s->glyph[i] = g_rand_int(r);
    }

    s->fetched_did = DID_PAGE | BIT(16);
    if (!clean && chance(r, 8)) {
        s->fetched_did &= ~BIT(16);
    }
    s->did_fault = !clean && chance(r, 3);
    s->plane_fault[0] = !clean && chance(r, 3);
    build_did(r, ram, clean);
    if (!clean && chance(r, 15)) {
        /* A cache left by earlier rows, some of it stale. */
        for (unsigned i = 0; i < 4096; i++) {
            unsigned at = rnd(r, 0, 65535);

            s->did_cache[at] = g_rand_int(r);
            s->did_valid[at] = chance(r, 50);
        }
    }
}

static char *read_log(const char *path)
{
    char *text = NULL;

    qemu_set_log_filename_flags(NULL, 0, &error_abort);
    drain_call_rcu();
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    return text;
}

typedef void (*Resolve)(GBEScan *scan, const GBEScanHost *host, unsigned y,
                        uint32_t *dst);

static char *run(Resolve resolve, GBEScan *s, Ram *ram, unsigned width,
                 unsigned rows, bool clocked, uint32_t out[][MAX_WIDTH],
                 const char *path)
{
    GBEScanHost host = {
        .dma_read = ram_read, .unsupported = log_unsupported, .opaque = ram,
        .width = width, .clocked = clocked,
    };

    qemu_set_log_filename_flags(path, LOG_UNIMP, &error_abort);
    for (unsigned y = 0; y < rows; y++) {
        resolve(s, &host, y, out[y]);
    }
    return read_log(path);
}

static void compare_one(GRand *r, const Opts *o, const char *dir,
                        Totals *totals)
{
    static uint32_t prod_rows[MAX_ROWS][MAX_WIDTH];
    static uint32_t ref_rows[MAX_ROWS][MAX_WIDTH];
    static GBEScan prod, ref, start;
    static Ram ram;
    g_autofree char *prod_path = g_build_filename(dir, "prod", NULL);
    g_autofree char *ref_path = g_build_filename(dir, "ref", NULL);
    g_autofree char *prod_log = NULL;
    g_autofree char *ref_log = NULL;
    unsigned width, rows;
    bool clocked = !(!o->clean && chance(r, 5));

    fill_state(r, &start, &ram, o, &width, &rows);
    prod = start;
    ref = start;
    memset(prod_rows, 0xa5, sizeof(prod_rows));
    memset(ref_rows, 0xa5, sizeof(ref_rows));
    prod_log = run(sgi_crime_gbe_resolve_row, &prod, &ram, width, rows, clocked,
                   prod_rows, prod_path);
    ref_log = run(frozen_gbe_scan_resolve_row, &ref, &ram, width, rows,
                  clocked, ref_rows, ref_path);

    for (unsigned y = 0; y < rows; y++) {
        g_assert_cmpmem(prod_rows[y], width * 4, ref_rows[y], width * 4);
        totals->pixels += width;
        for (unsigned x = 0; x < width; x++) {
            totals->lit += prod_rows[y][x] != 0;
        }
    }
    g_assert_cmpstr(prod_log, ==, ref_log);
    g_assert_cmpmem(&prod, sizeof(prod), &ref, sizeof(ref));
    for (const char *p = prod_log; *p; p++) {
        totals->log_lines += *p == '\n';
    }
    unlink(prod_path);
    unlink(ref_path);
}

static char *make_dir(void)
{
    char *dir = g_dir_make_tmp("test-sgi-gbe-scan.XXXXXX", NULL);

    g_assert_nonnull(dir);
    return dir;
}

static void test_random_states(void)
{
    g_autofree char *dir = make_dir();
    GRand *r = g_rand_new_with_seed(0x67626531);
    Totals totals = { 0 };

    for (unsigned i = 0; i < 300; i++) {
        compare_one(r, &random_opts, dir, &totals);
    }
    /* The comparison must see both pictures and refusals. */
    g_assert_cmpuint(totals.lit, >, totals.pixels / 20);
    g_assert_cmpuint(totals.log_lines, >, 100);
    g_test_message("pixels %" PRIu64 ", lit %" PRIu64 ", log lines %" PRIu64,
                   totals.pixels, totals.lit, totals.log_lines);
    g_rand_free(r);
    g_rmdir(dir);
}

static void test_formats(void)
{
    g_autofree char *dir = make_dir();
    GRand *r = g_rand_new_with_seed(0x67626532);
    unsigned admitted = 0;

    for (int depth = 0; depth < 3; depth++) {
        for (int mode = 0; mode < 6; mode++) {
            for (int buffer = 1; buffer < 4; buffer++) {
                for (int bypass = 0; bypass < 2; bypass++) {
                    for (int cursor = 0; cursor < 3; cursor++) {
                        Opts o = { true, depth, mode, buffer, bypass, cursor };
                        Totals totals = { 0 };
                        static const unsigned need[] = { 8, 16, 8, 16, 16, 32 };
                        unsigned bits = (8u << depth) / (buffer == 3 ? 1 : 2);

                        compare_one(r, &o, dir, &totals);
                        if (bits >= need[mode]) {
                            admitted++;
                            g_assert_cmpuint(totals.lit, >, 0);
                        }
                    }
                }
            }
        }
    }
    g_assert_cmpuint(admitted, >, 100);
    g_rand_free(r);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi/gbe-scan/random-states", test_random_states);
    g_test_add_func("/sgi/gbe-scan/formats", test_formats);
    return g_test_run();
}
