/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#include "qemu/osdep.h"
#include "crime-engine-host.h"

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
    memcpy(h->ram + id, data, length);
    return true;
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

    return decode(h, bus, length, &id) ? h->ram + id : NULL;
}

void crime_test_host_init(CrimeTestHost *h, uint64_t size)
{
    *h = (CrimeTestHost) {
        .ops = {
            .opaque = h,
            .resolve = test_resolve,
            .read = test_read,
            .write = test_write,
            .note = test_note,
        },
        .ram = g_malloc0(size),
        .size = size,
        .writes = g_array_new(false, false, sizeof(CrimeTestWrite)),
        .bytes = g_byte_array_new(),
        .notes = g_array_new(false, false, sizeof(CrimeTestNote)),
        .calls = g_array_new(false, false, sizeof(CrimeTestCall)),
    };
    crime_test_host_clear_log(h);
}

void crime_test_host_free(CrimeTestHost *h)
{
    g_free(h->ram);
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
}
