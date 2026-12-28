/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "qemu/bitmap.h"
#include "qemu/units.h"
#include "crime-engine-host.h"

/* Dirty tracking granularity; untouched pages stay zero and are never read. */
#define RAM_PAGE_SHIFT 12

/* Small RAMs kept for the next case: mapping them afresh dominated the run. */
#define SPARE_MAX (4 * MiB)
static struct {
    uint8_t *ram;
    uint64_t size;
} spare[2];

/*
 * Anonymous mappings: pages cost nothing until written, and unlike calloc
 * they ignore MALLOC_PERTURB_, which Meson sets and which touches every page.
 */
static uint8_t *ram_alloc(uint64_t size)
{
    uint64_t align;
    void *p;

    for (unsigned i = 0; i < ARRAY_SIZE(spare); i++) {
        if (spare[i].ram && spare[i].size == size) {
            return memset(g_steal_pointer(&spare[i].ram), 0, size);
        }
    }
    p = qemu_anon_ram_alloc(size, &align, false, false);
    g_assert(p);
    return p;
}

static void ram_free(uint8_t *ram, uint64_t size)
{
    for (unsigned i = 0; size <= SPARE_MAX && i < ARRAY_SIZE(spare); i++) {
        if (!spare[i].ram) {
            spare[i].ram = ram;
            spare[i].size = size;
            return;
        }
    }
    qemu_anon_ram_free(ram, size);
}

static const uint64_t windows[] = { 0, 0x40000000ULL, 0x80000000ULL };

static bool decode(CrimeTestHost *h, uint64_t bus, unsigned length,
                   uint64_t *identity)
{
    for (unsigned i = 0; i < ARRAY_SIZE(windows); i++) {
        if (bus >= windows[i] && bus - windows[i] + length <= h->size) {
            *identity = bus - windows[i];
            return true;
        }
    }
    return false;
}

static void log_call(CrimeTestHost *h, char kind, uint64_t bus,
                     unsigned length)
{
    CrimeTestCall c = { kind, bus, length };

    g_array_append_val(h->calls, c);
}

static bool test_resolve(void *opaque, uint64_t bus, unsigned length,
                         uint64_t *identity)
{
    CrimeTestHost *h = opaque;
    uint64_t id;

    log_call(h, 'r', bus, length);
    if (h->resolves++ >= h->fail_resolve || !decode(h, bus, length, &id) ||
        (id < h->block_end && h->block_start < id + length)) {
        return false;
    }
    *identity = id;
    return true;
}

static bool test_read(void *opaque, uint64_t bus, void *data, unsigned length)
{
    CrimeTestHost *h = opaque;
    uint64_t id;

    log_call(h, 'R', bus, length);
    if (h->reads++ >= h->fail_read || !decode(h, bus, length, &id)) {
        return false;
    }
    memcpy(data, h->ram + id, length);
    return true;
}

static bool test_write(void *opaque, uint64_t bus, const void *data,
                       unsigned length)
{
    CrimeTestHost *h = opaque;
    CrimeTestWrite w = { bus, length, h->bytes->len };
    uint64_t id;

    log_call(h, 'w', bus, length);
    if (h->write_calls++ >= h->fail_write || !decode(h, bus, length, &id)) {
        return false;
    }
    g_byte_array_append(h->bytes, data, length);
    g_array_append_val(h->writes, w);
    crime_test_host_touch(h, id, length);
    memcpy(h->ram + id, data, length);
    return true;
}

static bool test_read_run(void *opaque, uint64_t bus, void *data,
                          unsigned length)
{
    CrimeTestHost *h = opaque;
    uint64_t id;

    if (!decode(h, bus, length, &id)) {
        return false;
    }
    memcpy(data, h->ram + id, length);
    return true;
}

static bool test_write_run(void *opaque, uint64_t bus, const void *data,
                           unsigned length)
{
    CrimeTestHost *h = opaque;
    uint64_t id;

    if (!decode(h, bus, length, &id)) {
        return false;
    }
    crime_test_host_touch(h, id, length);
    memcpy(h->ram + id, data, length);
    return true;
}

static uint8_t *test_ram_base(void *opaque, uint64_t *size)
{
    CrimeTestHost *h = opaque;

    *size = h->size;
    return h->ram;
}

static void test_mark(void *opaque, uint64_t ram, uint64_t length)
{
    crime_test_host_touch(opaque, ram, length);
}

static void test_note(void *opaque, CrimeNote note, uint64_t a, uint64_t b,
                      uint64_t c)
{
    CrimeTestHost *h = opaque;
    CrimeTestNote n = { note, a, b, c };

    g_array_append_val(h->notes, n);
}

uint8_t *crime_test_host_ptr(CrimeTestHost *h, uint64_t bus, unsigned length)
{
    uint64_t id;

    if (!decode(h, bus, length, &id)) {
        return NULL;
    }
    crime_test_host_touch(h, id, length);
    return h->ram + id;
}

void crime_test_host_touch(CrimeTestHost *h, uint64_t offset, uint64_t length)
{
    if (length) {
        bitmap_set(h->dirty, offset >> RAM_PAGE_SHIFT,
                   ((offset + length - 1) >> RAM_PAGE_SHIFT) -
                   (offset >> RAM_PAGE_SHIFT) + 1);
    }
}

static bool dirty_pages_equal(CrimeTestHost *a, CrimeTestHost *b)
{
    unsigned long pages = DIV_ROUND_UP(a->size, 1UL << RAM_PAGE_SHIFT);

    for (unsigned long p = find_first_bit(a->dirty, pages); p < pages;
         p = find_next_bit(a->dirty, pages, p + 1)) {
        uint64_t at = (uint64_t)p << RAM_PAGE_SHIFT;
        uint64_t n = MIN(1ULL << RAM_PAGE_SHIFT, a->size - at);

        if (memcmp(a->ram + at, b->ram + at, n)) {
            return false;
        }
    }
    return true;
}

bool crime_test_host_ram_equal(CrimeTestHost *a, CrimeTestHost *b)
{
    return a->size == b->size && dirty_pages_equal(a, b) &&
           dirty_pages_equal(b, a);
}

CrimeTestRamImage *crime_test_host_save_ram(CrimeTestHost *h)
{
    CrimeTestRamImage *img = g_new0(CrimeTestRamImage, 1);
    unsigned long pages = DIV_ROUND_UP(h->size, 1UL << RAM_PAGE_SHIFT);

    img->size = h->size;
    img->data = ram_alloc(h->size);
    img->dirty = bitmap_new(pages);
    bitmap_copy(img->dirty, h->dirty, pages);
    for (unsigned long p = find_first_bit(h->dirty, pages); p < pages;
         p = find_next_bit(h->dirty, pages, p + 1)) {
        uint64_t at = (uint64_t)p << RAM_PAGE_SHIFT;

        memcpy(img->data + at, h->ram + at,
               MIN(1ULL << RAM_PAGE_SHIFT, h->size - at));
    }
    return img;
}

void crime_test_host_load_ram(CrimeTestHost *h, const CrimeTestRamImage *img)
{
    unsigned long pages = DIV_ROUND_UP(h->size, 1UL << RAM_PAGE_SHIFT);
    g_autofree unsigned long *both = bitmap_new(pages);

    g_assert_cmpuint(img->size, ==, h->size);
    bitmap_or(both, h->dirty, img->dirty, pages);
    for (unsigned long p = find_first_bit(both, pages); p < pages;
         p = find_next_bit(both, pages, p + 1)) {
        uint64_t at = (uint64_t)p << RAM_PAGE_SHIFT;

        memcpy(h->ram + at, img->data + at,
               MIN(1ULL << RAM_PAGE_SHIFT, h->size - at));
    }
    bitmap_copy(h->dirty, both, pages);
}

void crime_test_host_copy_ram(CrimeTestHost *to, const CrimeTestHost *from)
{
    unsigned long pages = DIV_ROUND_UP(to->size, 1UL << RAM_PAGE_SHIFT);

    g_assert_cmpuint(from->size, ==, to->size);
    bitmap_or(to->dirty, to->dirty, from->dirty, pages);
    for (unsigned long p = find_first_bit(to->dirty, pages); p < pages;
         p = find_next_bit(to->dirty, pages, p + 1)) {
        uint64_t at = (uint64_t)p << RAM_PAGE_SHIFT;

        memcpy(to->ram + at, from->ram + at,
               MIN(1ULL << RAM_PAGE_SHIFT, to->size - at));
    }
}

void crime_test_ram_image_free(CrimeTestRamImage *img)
{
    ram_free(img->data, img->size);
    g_free(img->dirty);
    g_free(img);
}

void crime_test_host_init(CrimeTestHost *h, uint64_t size)
{
    uint8_t *ram = ram_alloc(size);

    *h = (CrimeTestHost) {
        .ops = {
            .opaque = h,
            .resolve = test_resolve,
            .read = test_read,
            .write = test_write,
            .note = test_note,
        },
        .ram = ram,
        .size = size,
        .runs = g_getenv("CRIME_TEST_RUNS"),
        .dirty = bitmap_new(DIV_ROUND_UP(size, 1UL << RAM_PAGE_SHIFT)),
        .writes = g_array_new(false, false, sizeof(CrimeTestWrite)),
        .bytes = g_byte_array_new(),
        .notes = g_array_new(false, false, sizeof(CrimeTestNote)),
        .calls = g_array_new(false, false, sizeof(CrimeTestCall)),
    };
    crime_test_host_clear_log(h);
}

/* Runs only while nothing is armed to fail, so a failure hits the same call. */
void crime_test_host_update_runs(CrimeTestHost *h)
{
    bool on = h->runs && h->fail_resolve == CRIME_TEST_NEVER &&
              h->fail_read == CRIME_TEST_NEVER &&
              h->fail_write == CRIME_TEST_NEVER &&
              h->block_start == h->block_end;

    h->ops.read_run = on ? test_read_run : NULL;
    h->ops.write_run = on ? test_write_run : NULL;
    h->ops.ram_base = on ? test_ram_base : NULL;
    h->ops.mark = on ? test_mark : NULL;
}

void crime_test_host_free(CrimeTestHost *h)
{
    ram_free(h->ram, h->size);
    g_free(h->dirty);
    g_array_free(h->writes, true);
    g_byte_array_free(h->bytes, true);
    g_array_free(h->notes, true);
    g_array_free(h->calls, true);
}

void crime_test_host_clear_log(CrimeTestHost *h)
{
    g_array_set_size(h->writes, 0);
    g_byte_array_set_size(h->bytes, 0);
    g_array_set_size(h->notes, 0);
    g_array_set_size(h->calls, 0);
    h->resolves = h->reads = h->write_calls = 0;
    h->fail_resolve = h->fail_read = h->fail_write = CRIME_TEST_NEVER;
    crime_test_host_update_runs(h);
}
