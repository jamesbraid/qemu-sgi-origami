/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "crime-engine-pair.h"
#include "frozen_crime_engine.h"

uint64_t pair_rng(Pair *p)
{
    uint64_t z = (p->seed += 0x9e3779b97f4a7c15ULL);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

unsigned pair_below(Pair *p, unsigned n)
{
    return pair_rng(p) % n;
}

bool pair_chance(Pair *p, unsigned percent)
{
    return pair_below(p, 100) < percent;
}

static void side_init(Side *s, bool legacy, uint64_t ram_size)
{
    memset(&s->e, 0, sizeof(s->e));
    s->e.legacy_software = legacy;
    s->e.functional = true;
    crime_test_host_init(&s->host, ram_size);
}

void pair_init(Pair *p, uint64_t seed, bool legacy, uint64_t ram_size,
               bool random_ram)
{
    memset(p, 0, sizeof(*p));
    p->seed = seed;
    p->ram_size = ram_size;
    p->reasons = g_hash_table_new(g_str_hash, g_str_equal);
    p->noisy = pair_chance(p, 35);
    side_init(&p->live, legacy, ram_size);
    side_init(&p->frozen, legacy, ram_size);
    /* The same non-trivial RAM on both sides. */
    for (uint64_t i = 0; random_ram && i < p->ram_size; i += 8) {
        uint64_t v = pair_rng(p);

        memcpy(p->live.host.ram + i, &v, 8);
        memcpy(p->frozen.host.ram + i, &v, 8);
    }
    if (random_ram) {
        crime_test_host_touch(&p->live.host, 0, ram_size);
        crime_test_host_touch(&p->frozen.host, 0, ram_size);
    }
}

void pair_free(Pair *p)
{
    crime_test_host_free(&p->live.host);
    crime_test_host_free(&p->frozen.host);
    g_hash_table_destroy(p->reasons);
}

void pair_block(Pair *p, uint64_t start, uint64_t end)
{
    p->live.host.block_start = p->frozen.host.block_start = start;
    p->live.host.block_end = p->frozen.host.block_end = end;
    crime_test_host_update_runs(&p->live.host);
}

/* Fail resolve, read or write from the given call number on, on both sides. */
void pair_fail(Pair *p, unsigned resolve, unsigned read, unsigned write)
{
    p->live.host.fail_resolve = p->frozen.host.fail_resolve = resolve;
    p->live.host.fail_read = p->frozen.host.fail_read = read;
    p->live.host.fail_write = p->frozen.host.fail_write = write;
    crime_test_host_update_runs(&p->live.host);
}

/*
 * Same resolves, reads and writes in the same order: a reordered or dropped
 * call changes which one an injected failure hits.
 */
static void compare_calls(GArray *a, GArray *b)
{
    g_assert_cmpuint(a->len, ==, b->len);
    for (unsigned i = 0; i < a->len; i++) {
        CrimeTestCall *x = &g_array_index(a, CrimeTestCall, i);
        CrimeTestCall *y = &g_array_index(b, CrimeTestCall, i);

        g_assert_cmpint(x->kind, ==, y->kind);
        g_assert_cmphex(x->bus, ==, y->bus);
        g_assert_cmpuint(x->length, ==, y->length);
    }
}

static void compare(Pair *p)
{
    Side *a = &p->live, *b = &p->frozen;
    GArray *aw = a->host.writes, *bw = b->host.writes;

    /* First, so a refusal only one side makes is named when they differ. */
    g_assert_cmpstr(a->ref.reason, ==, b->ref.reason);
    g_assert_cmpint(a->result, ==, b->result);
    if (a->ref.reason) {
        g_assert_cmphex(a->ref.offset, ==, b->ref.offset);
    }
    g_assert_cmpuint(a->host.notes->len, ==, b->host.notes->len);
    g_assert(!memcmp(a->host.notes->data, b->host.notes->data,
                     a->host.notes->len * sizeof(CrimeTestNote)));
    /* A host that serves runs makes fewer, longer stores. */
    if (!a->host.runs) {
        g_assert_cmpuint(aw->len, ==, bw->len);
        g_assert_cmpuint(a->host.bytes->len, ==, b->host.bytes->len);
    }
    for (unsigned i = 0; !a->host.runs && i < aw->len; i++) {
        CrimeTestWrite *x = &g_array_index(aw, CrimeTestWrite, i);
        CrimeTestWrite *y = &g_array_index(bw, CrimeTestWrite, i);

        g_assert_cmphex(x->bus, ==, y->bus);
        g_assert_cmpuint(x->length, ==, y->length);
        g_assert_cmpuint(x->data, ==, y->data);
    }
    g_assert(a->host.runs || !memcmp(a->host.bytes->data, b->host.bytes->data,
                                     a->host.bytes->len));
    if (!p->ignore_calls && !a->host.runs) {
        compare_calls(a->host.calls, b->host.calls);
    }
    g_assert(!memcmp(&a->e, &b->e, sizeof(a->e)));
    if (bw->len && !p->ram_at_end_only) {
        g_assert(crime_test_host_ram_equal(&a->host, &b->host));
    }

    p->ops++;
    p->writes += bw->len;
    p->notes += a->host.notes->len;
    if (a->result != MEMTX_OK) {
        if (a->ref.reason) {
            p->refused++;
            g_hash_table_add(p->reasons, (gpointer)a->ref.reason);
        } else {
            p->soft++;
        }
    }
}

/* Clear the logs after a comparison but keep failure injection running. */
static void finish_op(Pair *p, bool compared)
{
    CrimeTestHost *h = &p->live.host;
    unsigned fr = h->fail_resolve, fd = h->fail_read, fw = h->fail_write;
    unsigned rs = h->resolves, rd = h->reads, wc = h->write_calls;

    if (compared) {
        compare(p);
    }
    crime_test_host_clear_log(&p->live.host);
    crime_test_host_clear_log(&p->frozen.host);
    pair_fail(p, fr, fd, fw);
    p->live.host.resolves = p->frozen.host.resolves = rs;
    p->live.host.reads = p->frozen.host.reads = rd;
    p->live.host.write_calls = p->frozen.host.write_calls = wc;
}

/* Guest states the live engine skips; the frozen one stops on them. */
static const char *const skippable[] = {
    "AA START requires native GL line", "CLIP destination aliases itself",
    "GL linear transfer overlaps", "GL transfer destination aliases",
    "GL transfer plan exceeds limit", "SZ memory validation failed",
    "color destination aliases", "color source overlaps destination",
    "depth arithmetic overflow", "destination START requires download",
    "destination aliases itself", "invalid CLIP destination",
    "invalid GL download envelope", "invalid GL line producer",
    "invalid GL source coordinates", "invalid GL transfer clipping",
    "invalid GL transfer mapping", "invalid GL transfer source RAM",
    "invalid GL upload envelope", "invalid SZ mapping",
    "invalid color destination envelope", "invalid color mapping",
    "invalid color screen mask", "invalid color source envelope",
    "invalid color tiled source", "invalid destination translation or bounds",
    "invalid indexed download", "invalid indexed linear envelope",
    "invalid primitive mapping", "invalid renderer state read",
    "invalid renderer state write", "invalid scissor", "invalid screen mask",
    "invalid source rectangle", "invalid source translation or bounds",
    "invalid stipple mode", "invalid texture sample", "invalid tiled mapping",
    "invalid tiled source bounds", "primitive memory validation failed",
    "shade arithmetic overflow", "source and destination overlap",
    "stipple START requires tiled clear", "unsupported CLIP clear",
    "unsupported GL download stride", "unsupported GL pixel transfer",
    "unsupported GL tiled source", "unsupported GL transfer START",
    "unsupported GL transfer color state", "unsupported GL upload steps",
    "unsupported alpha comparison", "unsupported alpha primitive",
    "unsupported blend function", "unsupported clip mode",
    "unsupported color clipping", "unsupported color raster operation",
    "unsupported color source step", "unsupported color transfer",
    "unsupported composed GL line START",
    "unsupported depth/stencil state: GL line phase",
    "unsupported depth/stencil state: GL line plane",
    "unsupported depth/stencil state: GL line geometry",
    "unsupported depth/stencil state: coefficients",
    "unsupported depth/stencil state: controls",
    "unsupported depth/stencil state: triangle sample range",
    "unsupported depth/stencil state: triangle plane",
    "unsupported destination mode", "unsupported indexed transfer",
    "unsupported primitive state", "unsupported raster operation",
    "unsupported rectangle layout", "unsupported rectangle source",
    "unsupported screen mask union", "unsupported stipple or primitive copy",
    "unsupported texture primitive", "unsupported texture state",
    "unsupported tiled alias or overlap", "unsupported tiled transfer",
    "unsupported transfer mode or mask", "unsupported transfer register read",
    "unsupported transfer register write", "unsupported upload source step",
    NULL,
};

/* The registers a skipped write keeps: those of the command it started. */
static void keep_written(CrimeEngine *e, hwaddr offset, uint64_t value,
                         unsigned size)
{
    /* Only the legacy profile has the renderer's registers. */
    if (e->legacy_software && offset >= 0x1002800 && offset < 0x1003000) {
        unsigned reg = offset - 0x1002800, width;

        if (!crime_engine_register(reg, &width)) {
            return;
        }
        if (size == width) {
            e->render.parameter[reg / 4] = value;
        } else if (size == 8 && width == 4 &&
                   (reg == 0x70 || reg == 0x80 || reg == 0x88 ||
                    reg == 0x90 || reg == 0xa8 || reg == 0xc0 ||
                    reg == 0x190)) {
            e->render.parameter[reg / 4] = value >> 32;
            e->render.parameter[reg / 4 + 1] = (uint32_t)value;
        }
    } else if (offset >= 0x1003800 && offset < 0x1003850 && size == 4) {
        e->transfer.parameter[(offset - 0x1003800) / 8] = value;
    }
}

/* The live engine skipped: no store, and only the started registers changed. */
static void assert_skip(Pair *p, const CrimeEngine *before, hwaddr offset,
                        uint64_t value, unsigned size, bool kept)
{
    CrimeEngine want = *before;
    const CrimeEngine *got = &p->live.e;

    g_assert_cmpint(p->live.result, ==, MEMTX_OK);
    g_assert_true(p->live.ref.skipped);
    g_assert_cmpuint(p->live.host.writes->len, ==, 0);
    if (kept) {
        keep_written(&want, offset, value, size);
    }
    g_assert(!memcmp(got->render.parameter, want.render.parameter,
                     sizeof(want.render.parameter)));
    g_assert(!memcmp(got->render.tlb, want.render.tlb,
                     sizeof(want.render.tlb)));
    g_assert(!memcmp(&got->transfer, &want.transfer, sizeof(want.transfer)));
}

/* True if the live engine made its allowed refusal and the access ends. */
static bool live_only_refusal(Pair *p, const CrimeEngine *before)
{
    Side *a = &p->live;

    if (!p->live_only_reason || !a->ref.reason ||
        strcmp(a->ref.reason, p->live_only_reason)) {
        return false;
    }
    assert_skip(p, before, p->offset, p->value, p->size, true);
    g_assert_cmpuint(a->host.calls->len, ==, 0);
    g_assert_cmpuint(a->host.notes->len, ==, 0);
    p->frozen.e = a->e;
    p->live_only++;
    g_hash_table_add(p->reasons, (gpointer)a->ref.reason);
    return true;
}

/* A footprint the filters never read, or Q that can pass 32 bits on screen. */
static bool texture_beyond_old_rules(const uint64_t *r)
{
    unsigned min = (r[0x110 / 4] >> 7) & 7, mag = (r[0x110 / 4] >> 6) & 1;
    int64_t reach = 4096 * (llabs((int32_t)r[0x158 / 4]) +
                            llabs((int32_t)r[0x15c / 4]));

    return (min < 2 && mag == (min == 1)) ||
           llabs((int32_t)r[0x130 / 4]) + reach > INT32_MAX;
}

/* The frozen engine, depth control bits 31:28 clear, draws the live pixels. */
static bool depth_nibble_means_clear(Pair *p, const CrimeEngine *before,
                                     hwaddr offset, uint64_t value,
                                     unsigned size)
{
    CrimeTestHost *h = &p->live.host;
    unsigned fr = h->fail_resolve, fd = h->fail_read, fw = h->fail_write;
    CrimeRefusal ref = {};
    bool same;

    if ((before->render.parameter[0x1c0 / 4] >> 28) != 0xf) {
        return true;    /* this write set the bits: nothing to re-run */
    }
    p->frozen.e = *before;
    p->frozen.e.render.parameter[0x1c0 / 4] &= ~(0xfULL << 28);
    pair_fail(p, CRIME_TEST_NEVER, CRIME_TEST_NEVER, CRIME_TEST_NEVER);
    p->frozen.result = frozen_crime_engine_write(&p->frozen.e,
                                                 &p->frozen.host.ops, offset,
                                                 value, size, &ref);
    same = p->frozen.result == MEMTX_OK &&
           crime_test_host_ram_equal(&p->live.host, &p->frozen.host);
    pair_fail(p, fr, fd, fw);
    return same;
}

/* Alpha-tested triangle, RGBA buffer, no texture, depth or stencil. */
static bool flat_alpha_triangle(const uint64_t *r)
{
    uint32_t draw = r[0x18 / 4], dst = r[0x8 / 4];

    return (r[0x60 / 4] >> 24) == 2 && (draw & 0x800) &&
           ((dst & 0x3ff) == 0x228 || (dst & 0x3fe) == 0x226) &&
           !(draw & (0x8000 | 5));
}

/* Fog on a triangle with a factor other than one, no anti-aliased bit. */
static bool fog_triangle(const uint64_t *r)
{
    uint32_t draw = r[0x18 / 4];
    bool identity = r[0x178 / 4] == 0xff000 && !r[0x180 / 4] && !r[0x188 / 4];

    return (r[0x60 / 4] >> 24) == 2 && (draw & 0x4000) && !(draw & 0x1000) &&
           !identity;
}

/*
 * The frozen engine predates 2D triangles, signed X vertices, the measured
 * line coverage and the stipple wrap to 0. The state is taken with the write
 * applied: a refused start rolls its registers back.
 */
static bool beyond_frozen_2d(const uint64_t *before, hwaddr offset,
                             uint64_t value, unsigned size)
{
    uint64_t r[0x100 / 4], corners;
    unsigned at = (offset & 0x7ff) / 4;
    uint32_t opcode;

    if (!(offset & 0x800)) {
        return false;
    }
    memcpy(r, before, sizeof(r));
    if (size == 8 && at + 1 < ARRAY_SIZE(r)) {
        r[at] = value >> 32;
        r[at + 1] = (uint32_t)value;
    } else if (size == 4 && at < ARRAY_SIZE(r)) {
        r[at] = (uint32_t)value;
    }
    opcode = r[0x60 / 4] >> 24;
    corners = r[0x70 / 4] << 32 | (uint32_t)r[0x74 / 4];
    if (((opcode == 1 && (r[0x18 / 4] & 0x80000)) ||
         (opcode == 3 && (r[0x18 / 4] & 0x40000))) &&
        ((r[0xc0 / 4] >> 24) & 31)) {
        return true;
    }
    if (r[0x18 / 4] & 0x400000) {
        return opcode == 1 && (r[0x18 / 4] & 0x1000);
    }
    return opcode == 2 ||
           (opcode < 2 && (corners & 0x8000800080008000ULL)) ||
           (opcode == 3 && (corners & 0xf800f800f800f800ULL));
}

/* An ABGR upload, or a transfer inside a union of screen masks. */
static bool beyond_frozen_transfer(const uint64_t *r)
{
    uint32_t source = r[0], clip = r[0x10 / 4], screens = (clip >> 5) & 31;

    if (!(r[0x18 / 4] & 0x200000)) {
        return false;
    }
    return ((r[0x18 / 4] & 0x400000) && ((source >> 10) & 7) >= 4 &&
            ((source >> 4) & 15) == 3) ||
           (ctpop32(screens) > 1 && (clip & 31) == screens);
}

/*
 * Whether depth leaves plus or minus `limit` within `span` pixels of its
 * start, in either axis. A span of 0 asks about the three words alone.
 */
static bool depth_beyond(const uint64_t *r, int64_t limit, int span)
{
    int64_t reach = 0;

    for (unsigned reg = 0x1c8; reg <= 0x1d8; reg += 8) {
        int64_t v = r[reg / 4];

        if (v > limit || v < -limit) {
            return true;
        }
        reach += llabs(v) * (reg == 0x1c8 ? 1 : span);
    }
    return span && reach > limit;
}

/* A GL draw into colour indexes, which the frozen engine predates. */
static bool gl_index_target(const uint64_t *r)
{
    uint32_t dst = r[0x8 / 4] & 0x3ff;

    return (r[0x18 / 4] & 0x400000) &&
           (dst == 0 || dst == 0x100 || dst == 0x200 || dst == 0x104 ||
            (dst >= 0x204 && dst <= 0x208));
}

/* A download from a tiled buffer: unmapped source tiles read as zero. */
static bool tiled_download(const uint64_t *r)
{
    return (r[0x18 / 4] & 0x200000) && ((r[0] >> 10) & 7) < 3 &&
           ((r[0x8 / 4] >> 10) & 7) >= 4;
}

/*
 * A command the live engine draws and the frozen one refuses, in a state the
 * live rules admit: computed from the state words, not the reason alone.
 */
static bool live_admits_old_refusal(Pair *p, const CrimeEngine *before,
                                    hwaddr offset, uint64_t value,
                                    unsigned size)
{
    const char *why = p->frozen.ref.reason;
    const uint64_t *r = p->live.e.render.parameter;
    uint32_t draw = r[0x18 / 4], dst = r[0x8 / 4];
    bool rgba = (dst & 0x3ff) == 0x228 || (dst & 0x3fe) == 0x226;

    if (beyond_frozen_2d(before->render.parameter, offset, value, size)) {
        return true;
    }
    /* It refuses a start on a GL vertex except a point's. */
    if (why && (offset & ~0x3fULL) == 0x1002880 &&
        (r[0x18 / 4] & 0x400000)) {
        return true;
    }
    /* The frozen engine has no clip-ID plane. */
    if (why && ((r[0x10 / 4] | before->render.parameter[0x10 / 4]) & 0x800)) {
        return true;
    }
    if (why && !p->live.ref.skipped && p->live.result == MEMTX_OK &&
        (!strcmp(why, "unsupported GL pixel transfer") ||
         !strcmp(why, "unsupported screen mask union")) &&
        beyond_frozen_transfer(r)) {
        return true;
    }
    /* It refuses depth beyond 2^36; the live stepper reads 38 bits. */
    if (why && (draw & 4) && !p->live.ref.skipped &&
        (!strcmp(why, "unsupported depth/stencil state: coefficients") ||
         !strcmp(why, "unsupported depth/stencil state: GL line phase") ||
         !strcmp(why, "unsupported depth/stencil state: "
                      "triangle sample range") ||
         !strcmp(why, "depth arithmetic overflow"))) {
        return true;
    }
    if (why && (draw & 4) && !p->live.ref.skipped &&
        !strcmp(why, "invalid GL line producer") &&
        depth_beyond(r, INT64_C(1) << 36, 4096)) {
        return true;
    }
    /* Past 38 bits the two read a depth word differently. */
    if (!why && p->frozen.result == MEMTX_OK && p->live.result == MEMTX_OK &&
        (draw & 4) && depth_beyond(r, INT64_C(1) << 37, 0)) {
        return true;
    }
    /* An admitted index draw may still hit an injected RAM failure. */
    if (why && !strcmp(why, "unsupported primitive state") &&
        gl_index_target(r) && !p->live.ref.skipped) {
        return true;
    }
    if (why && (!strcmp(why, "invalid color mapping") ||
                !strcmp(why, "invalid primitive mapping")) &&
        p->live.result == MEMTX_OK && !p->live.ref.skipped &&
        tiled_download(r)) {
        return true;
    }
    /* It failed some accesses softly, with a bus error and no reason. */
    if (!why && p->frozen.result != MEMTX_OK && p->live.ref.skipped) {
        g_assert_cmpstr(p->live.ref.reason, ==,
                        "unsupported transfer register write");
        assert_skip(p, before, offset, value, size, false);
        p->soft++;
        return true;
    }
    if (p->live.result != MEMTX_OK || p->frozen.result == MEMTX_OK || !why) {
        return false;
    }
    if (g_strv_contains(skippable, why) && p->live.ref.skipped &&
        !p->live.host.writes->len) {
        /* A refused access, unlike a refused command, keeps nothing. */
        /* The live engine also stores a START it does not start from. */
        bool start = offset >= 0x1002800 && offset < 0x1003000;

        assert_skip(p, before, offset, value, size,
                    (start ||
                     strcmp(why, "unsupported transfer register write")) &&
                    strcmp(why, "invalid renderer state write"));
        return true;
    }
    if (!strcmp(why, "unsupported primitive state") ||
        !strcmp(why, "unsupported alpha primitive")) {
        return ((r[0x60 / 4] >> 24) == 2 && (draw & 0x800) && rgba &&
                (draw & (0x8000 | 5))) || flat_alpha_triangle(r) ||
               fog_triangle(r);
    }
    if (!strcmp(why, "invalid texture sample")) {
        return (draw & 0x8000) && texture_beyond_old_rules(r);
    }
    return !strcmp(why, "unsupported depth/stencil state: controls") &&
           (r[0x1c0 / 4] >> 28) == 0xf && (draw & 4) &&
           depth_nibble_means_clear(p, before, offset, value, size);
}

/*
 * The live engine ignores clip table bit 15 and treats a zero tile as
 * unloaded; give the frozen one the flags that make it decide the same.
 */
static void flag_clip_like_live(uint64_t *clip)
{
    for (unsigned i = 0; i < 16; i++) {
        unsigned shift = 48 - 16 * (i % 4);
        uint64_t *word = &clip[i / 4];

        *word &= ~(0x8000ULL << shift);
        if ((*word >> shift) & 0x7fff) {
            *word |= 0x8000ULL << shift;
        }
    }
}

void pair_write(Pair *p, hwaddr offset, uint64_t value, unsigned size)
{
    CrimeEngine before = p->live.e;
    uint64_t clip[4], flagged[4];

    memset(&p->live.ref, 0, sizeof(p->live.ref));
    memset(&p->frozen.ref, 0, sizeof(p->frozen.ref));
    p->live.result = crime_engine_write(&p->live.e, &p->live.host.ops, offset,
                                        value, size, &p->live.ref);
    /* The frozen engine keeps no log: every skip must name its reason. */
    memset(p->live.e.skip_seen, 0, sizeof(p->live.e.skip_seen));
    p->live.e.skip_count = 0;
    p->offset = offset;
    p->value = value;
    p->size = size;
    if (live_only_refusal(p, &before)) {
        return;
    }
    memcpy(clip, p->frozen.e.transfer.clip, sizeof(clip));
    flag_clip_like_live(p->frozen.e.transfer.clip);
    memcpy(flagged, p->frozen.e.transfer.clip, sizeof(clip));
    p->frozen.result = frozen_crime_engine_write(&p->frozen.e,
                                                 &p->frozen.host.ops, offset,
                                                 value, size, &p->frozen.ref);
    for (unsigned i = 0; i < 4; i++) {
        /* Keep what this write stored; put back what it did not touch. */
        if (p->frozen.e.transfer.clip[i] == flagged[i]) {
            p->frozen.e.transfer.clip[i] = clip[i];
        }
    }
    if (live_admits_old_refusal(p, &before, offset, value, size)) {
        /* Nothing was compared; the reference takes the live state. */
        CrimeTestRamImage *image = crime_test_host_save_ram(&p->live.host);

        p->frozen.e = p->live.e;
        crime_test_host_load_ram(&p->frozen.host, image);
        crime_test_ram_image_free(image);
        p->live_admitted++;
        if (p->frozen.ref.reason) {
            g_hash_table_add(p->reasons, (gpointer)p->frozen.ref.reason);
        }
        finish_op(p, false);
        return;
    }
    finish_op(p, true);
}

uint64_t pair_read(Pair *p, hwaddr offset, unsigned size)
{
    uint64_t lv = 0, fv = 0;

    memset(&p->live.ref, 0, sizeof(p->live.ref));
    memset(&p->frozen.ref, 0, sizeof(p->frozen.ref));
    p->live.result = crime_engine_read(&p->live.e, &p->live.host.ops, offset,
                                       &lv, size, &p->live.ref);
    memset(p->live.e.skip_seen, 0, sizeof(p->live.e.skip_seen));
    p->live.e.skip_count = 0;
    p->frozen.result = frozen_crime_engine_read(&p->frozen.e,
                                                &p->frozen.host.ops, offset,
                                                &fv, size, &p->frozen.ref);
    if (!p->frozen.ref.reason && p->frozen.result != MEMTX_OK &&
        p->live.result == MEMTX_OK) {
        g_assert_true(p->live.ref.skipped);
        g_assert_cmpstr(p->live.ref.reason, ==,
                        "unsupported transfer register read");
        g_assert_cmphex(lv, ==, 0);
        p->soft++;
        p->frozen.e = p->live.e;
        finish_op(p, false);
        return lv;
    }
    if (p->frozen.ref.reason && p->live.result == MEMTX_OK) {
        /* A skipped read gives zero and changes nothing. */
        g_assert_true(g_strv_contains(skippable, p->frozen.ref.reason));
        g_assert_true(p->live.ref.skipped);
        g_assert_cmphex(lv, ==, 0);
        g_assert_cmpuint(p->live.host.writes->len, ==, 0);
        g_hash_table_add(p->reasons, (gpointer)p->frozen.ref.reason);
        p->refused++;
        p->frozen.e = p->live.e;
        finish_op(p, false);
        return lv;
    }
    if (offset == CRIME_RE_ABS(CRIME_RE_IB_CTL) && size == 4) {
        /* Live reads revision C's bit 0; the frozen reference reads 0. */
        g_assert_cmphex(lv, ==, 1);
        g_assert_cmphex(fv, ==, 0);
    } else {
        g_assert_cmphex(lv, ==, fv);
    }
    finish_op(p, true);
    return lv;
}

void pair_reset(Pair *p)
{
    memset(&p->live.ref, 0, sizeof(p->live.ref));
    memset(&p->frozen.ref, 0, sizeof(p->frozen.ref));
    p->live.result = p->frozen.result = MEMTX_OK;
    crime_engine_reset(&p->live.e);
    frozen_crime_engine_reset(&p->frozen.e);
    finish_op(p, true);
}

void pair_end(Pair *p)
{
    g_assert(crime_test_host_ram_equal(&p->live.host, &p->frozen.host));
}
