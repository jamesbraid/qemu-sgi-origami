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

    g_assert_cmpint(a->result, ==, b->result);
    g_assert_cmpstr(a->ref.reason, ==, b->ref.reason);
    if (a->ref.reason) {
        /* Only the live engine dumps the state of a texture refusal. */
        bool live_dump = a->ref.dump && !b->ref.dump &&
            (!strcmp(a->ref.reason, "invalid texture sample") ||
             !strcmp(a->ref.reason, "unsupported texture state"));

        if (!live_dump) {
            g_assert_cmpint(a->ref.dump, ==, b->ref.dump);
        }
        g_assert_cmphex(a->ref.offset, ==, b->ref.offset);
        if (a->ref.dump && !live_dump) {
            g_assert_cmphex(a->ref.value, ==, b->ref.value);
            g_assert_cmpuint(a->ref.size, ==, b->ref.size);
            g_assert(!memcmp(a->ref.params, b->ref.params,
                             sizeof(a->ref.params)));
        }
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
static void finish_op(Pair *p)
{
    CrimeTestHost *h = &p->live.host;
    unsigned fr = h->fail_resolve, fd = h->fail_read, fw = h->fail_write;
    unsigned rs = h->resolves, rd = h->reads, wc = h->write_calls;

    compare(p);
    crime_test_host_clear_log(&p->live.host);
    crime_test_host_clear_log(&p->frozen.host);
    pair_fail(p, fr, fd, fw);
    p->live.host.resolves = p->frozen.host.resolves = rs;
    p->live.host.reads = p->frozen.host.reads = rd;
    p->live.host.write_calls = p->frozen.host.write_calls = wc;
}

/* True if the live engine made its allowed refusal and the access ends. */
static bool live_only_refusal(Pair *p, const CrimeEngine *before)
{
    Side *a = &p->live;

    if (!p->live_only_reason || !a->ref.reason ||
        strcmp(a->ref.reason, p->live_only_reason)) {
        return false;
    }
    g_assert_cmpint(a->result, ==, MEMTX_ERROR);
    g_assert_false(a->ref.dump);
    g_assert_cmpuint(a->host.calls->len, ==, 0);
    g_assert_cmpuint(a->host.notes->len, ==, 0);
    g_assert(!memcmp(&a->e, before, sizeof(*before)));
    p->live_only++;
    g_hash_table_add(p->reasons, (gpointer)a->ref.reason);
    return true;
}

void pair_write(Pair *p, hwaddr offset, uint64_t value, unsigned size)
{
    CrimeEngine before = p->live.e;

    memset(&p->live.ref, 0, sizeof(p->live.ref));
    memset(&p->frozen.ref, 0, sizeof(p->frozen.ref));
    p->live.result = crime_engine_write(&p->live.e, &p->live.host.ops, offset,
                                        value, size, &p->live.ref);
    if (live_only_refusal(p, &before)) {
        return;
    }
    p->frozen.result = frozen_crime_engine_write(&p->frozen.e,
                                                 &p->frozen.host.ops, offset,
                                                 value, size, &p->frozen.ref);
    finish_op(p);
}

uint64_t pair_read(Pair *p, hwaddr offset, unsigned size)
{
    uint64_t lv = 0, fv = 0;

    memset(&p->live.ref, 0, sizeof(p->live.ref));
    memset(&p->frozen.ref, 0, sizeof(p->frozen.ref));
    p->live.result = crime_engine_read(&p->live.e, &p->live.host.ops, offset,
                                       &lv, size, &p->live.ref);
    p->frozen.result = frozen_crime_engine_read(&p->frozen.e,
                                                &p->frozen.host.ops, offset,
                                                &fv, size, &p->frozen.ref);
    g_assert_cmphex(lv, ==, fv);
    finish_op(p);
    return lv;
}

void pair_reset(Pair *p)
{
    memset(&p->live.ref, 0, sizeof(p->live.ref));
    memset(&p->frozen.ref, 0, sizeof(p->frozen.ref));
    p->live.result = p->frozen.result = MEMTX_OK;
    crime_engine_reset(&p->live.e);
    frozen_crime_engine_reset(&p->frozen.e);
    finish_op(p);
}

void pair_end(Pair *p)
{
    g_assert(crime_test_host_ram_equal(&p->live.host, &p->frozen.host));
}
