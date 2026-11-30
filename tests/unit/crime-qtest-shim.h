/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Stands in for libqtest.h, memtx.h and sgi-migrate.h so an unchanged CRIME
 * qtest source runs in-process against the live and the frozen engine.
 */
#ifndef TESTS_CRIME_QTEST_SHIM_H
#define TESTS_CRIME_QTEST_SHIM_H

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/cutils.h"
#include "qemu/host-utils.h"
#include "exec/memattrs.h"
#include "qobject/qdict.h"
#include "crime-engine-pair.h"
#include "../qtest/prereq.h"
#include <setjmp.h>

/* A source uses only some of what it asks for. */
#pragma GCC diagnostic ignored "-Wunused-function"

/* The real headers' guards: the sources then include these instead. */
#define LIBQTEST_H
#define QTEST_MEMTX_H
#define SGI_MIGRATE_H

#define MEMTX_TEST_DEVICE " -device memory-transaction-test,id=memtx "
#define MEMTX_TEST_PATH "/machine/peripheral/memtx"
#define MEMTX_DMA_AS -2

/* State files live for one case; g_file_set_contents syncs each rewrite. */
#define g_file_set_contents(file, contents, length, error) \
    g_file_set_contents_full(file, contents, length, G_FILE_SET_CONTENTS_NONE, \
                             0666, error)

#define SGI_MIGRATION_WAIT_MIN_S 120
#define SGI_MIGRATION_WAIT_LOG_S 15

#define CRIME_BASE 0x14000000ULL
#define CRIME_SPAN 0x2000000ULL
#define CRIME_ENGINE_FROM 0x1000000ULL

typedef struct QTestState {
    Pair pair;
    bool stopped;       /* a refusal stopped the VM */
    bool running;
    uint64_t mask;      /* the interrupt mask, CRIME+0x18 */
    uint32_t inputs, latched, software;
    bool ip[5];         /* the CPU interrupt outputs */
    bool migrate_ram;   /* the memory-transaction-test device migrates RAM */
    bool incoming;      /* started with -incoming defer */
    bool postmigrate;   /* migrated away and not resumed */
    char *listen;       /* migrate-incoming URI, once given */
    const char *migration;  /* migration status, NULL before any */
    const char *error;  /* why a load failed */
} QTestState;

/* Every state of the running case, so a skip can release them all. */
static GPtrArray *shim_states;
static sigjmp_buf shim_skip;
static const char *shim_skip_reason;

/* Abandon the running test case; the wrapper reports it skipped. */
static G_GNUC_NORETURN void shim_unsupported(const char *what)
{
    shim_skip_reason = what;
    siglongjmp(shim_skip, 1);
}

static bool shim_has(const char *text, const char *option)
{
    return strstr(text, option) != NULL;
}

/* Accepts only the command lines the engine tests use for their profile. */
static QTestState *qtest_initf(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static QTestState *qtest_initf(const char *fmt, ...)
{
    g_autofree char *line = NULL;
    g_auto(GStrv) tokens = NULL;
    uint64_t ram = 0;
    bool legacy = false, functional = false, profile = false;
    bool incoming = false, migrate_ram = false;
    QTestState *s;
    va_list ap;

    va_start(ap, fmt);
    line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    tokens = g_strsplit(line, " ", -1);
    for (char **t = tokens; *t; t++) {
        g_auto(GStrv) props = NULL;

        if (!g_strcmp0(*t, "-incoming") && t[1] && !g_strcmp0(t[1], "defer")) {
            incoming = true;
            t++;
            continue;
        }
        if (!**t || !g_strcmp0(*t, "-S") || !g_strcmp0(*t, "-M") ||
            !g_strcmp0(*t, "none") || !g_strcmp0(*t, "-cpu") ||
            !g_strcmp0(*t, "R10000") || !g_strcmp0(*t, "-d") ||
            !g_strcmp0(*t, "guest_errors,unimp") ||
            !g_strcmp0(*t, "-device") || !g_strcmp0(*t, "-object")) {
            continue;
        }
        props = g_strsplit(*t, ",", -1);
        if (!g_strcmp0(props[0], "memory-transaction-test")) {
            for (char **p = props + 1; *p; p++) {
                migrate_ram |= g_str_has_prefix(*p, "migrate-ram=");
            }
            continue;
        }
        if (!g_strcmp0(props[0], "memory-backend-ram")) {
            for (char **p = props + 1; *p; p++) {
                if (g_str_has_prefix(*p, "size=")) {
                    char *end;

                    ram = g_ascii_strtoull(*p + 5, &end, 10);
                    ram *= *end == 'G' ? GiB : MiB;
                }
            }
            continue;
        }
        if (!g_strcmp0(props[0], "sgi-crime")) {
            for (char **p = props + 1; *p; p++) {
                if (g_str_has_prefix(*p, "crime-profile=")) {
                    legacy = g_str_has_suffix(*p, "=legacy-software");
                    profile = true;
                } else if (g_str_has_prefix(*p, "functional-memory-"
                                            "transfer=")) {
                    functional = g_str_has_suffix(*p, "=on");
                } else if (!g_str_has_prefix(*p, "id=") &&
                           !g_str_has_prefix(*p, "ram=")) {
                    shim_unsupported(g_strdup_printf("property %s", *p));
                }
            }
            continue;
        }
        shim_unsupported(g_strdup_printf("option %s", *t));
    }
    if (!profile || !functional) {
        shim_unsupported("profile without the functional engine");
    }
    if (ram < MiB || ram > 128 * MiB) {
        shim_unsupported("banked or unusual RAM size");
    }
    s = g_new0(QTestState, 1);
    pair_init(&s->pair, 1, legacy, ram, false);
    s->pair.ram_at_end_only = true;
    s->incoming = incoming;
    s->migrate_ram = migrate_ram;
    if (!shim_states) {
        shim_states = g_ptr_array_new();
    }
    g_ptr_array_add(shim_states, s);
    return s;
}

static unsigned shim_ops, shim_writes, shim_notes, shim_refused, shim_cases;
static unsigned shim_migrations, shim_load_failures;
static GHashTable *shim_reasons;

static void shim_totals(QTestState *s)
{
    GHashTableIter it;
    gpointer key;

    if (!shim_reasons) {
        shim_reasons = g_hash_table_new(g_str_hash, g_str_equal);
    }
    shim_cases++;
    shim_ops += s->pair.ops;
    shim_writes += s->pair.writes;
    shim_notes += s->pair.notes;
    shim_refused += s->pair.refused;
    g_hash_table_iter_init(&it, s->pair.reasons);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        g_hash_table_add(shim_reasons, key);
    }
}

/* What the cases compared, shown with the TAP output. */
static void shim_report(void) __attribute__((destructor));
static void shim_report(void)
{
    if (shim_cases) {
        printf("# replayed %u cases: %u accesses compared, %u RAM writes, "
               "%u notes, %u refusals, %u distinct refusal reasons\n",
               shim_cases, shim_ops, shim_writes, shim_notes, shim_refused,
               g_hash_table_size(shim_reasons));
        printf("# migrations: %u streams loaded, %u refused\n",
               shim_migrations, shim_load_failures);
    }
}

static void shim_release(QTestState *s)
{
    g_ptr_array_remove(shim_states, s);
    pair_free(&s->pair);
    g_free(s->listen);
    g_free(s);
}

static void qtest_quit(QTestState *s)
{
    shim_totals(s);
    pair_end(&s->pair);
    shim_release(s);
}

static void qtest_sysbus_mmio_map(QTestState *s, const char *path, int index,
                                  uint64_t addr)
{
    if (addr != CRIME_BASE) {
        shim_unsupported("CRIME mapped elsewhere");
    }
}

static const char *qtest_get_arch(void)
{
    return "mips64";
}

static bool qtest_big_endian(QTestState *s)
{
    return true;
}

static bool in_engine(uint64_t addr)
{
    return addr >= CRIME_BASE + CRIME_ENGINE_FROM &&
           addr < CRIME_BASE + CRIME_SPAN;
}

static void shim_note_result(QTestState *s)
{
    if (s->pair.live.result != MEMTX_OK && s->pair.live.ref.reason) {
        s->stopped = true;
        s->running = false;
    }
}

/* The interrupt controller of hw/mips/sgi/crime.c, with no software bits. */
#define SHIM_LATCH_MASK 0x41cf0000U
#define SHIM_LEGACY_LATCH_MASK 0x81cf0000U
#define SHIM_SOFTWARE_MASK 0x30000000U
#define SHIM_LEGACY_SOFTWARE_MASK 0x70000000U

static uint32_t shim_latch_mask(const QTestState *s)
{
    return s->pair.live.e.legacy_software ? SHIM_LEGACY_LATCH_MASK :
                                            SHIM_LATCH_MASK;
}

static uint32_t shim_software_mask(const QTestState *s)
{
    return s->pair.live.e.legacy_software ? SHIM_LEGACY_SOFTWARE_MASK :
                                            SHIM_SOFTWARE_MASK;
}

static uint32_t shim_hardware(const QTestState *s)
{
    bool legacy = s->pair.live.e.legacy_software;
    uint32_t latch = legacy ? SHIM_LEGACY_LATCH_MASK : SHIM_LATCH_MASK;

    return (s->inputs & ~(legacy ? SHIM_LEGACY_SOFTWARE_MASK :
                                   SHIM_SOFTWARE_MASK) & ~latch) |
           s->latched;
}

static void shim_irq_update(QTestState *s)
{
    static const uint32_t ip[5] = {
        0x8fc00038U, 0x000fff07U, 1U << 28, (1U << 6) | (1U << 29),
        0x40300080U,
    };
    bool legacy = s->pair.live.e.legacy_software;
    uint32_t pending;

    s->latched |= s->inputs &
                  (legacy ? SHIM_LEGACY_LATCH_MASK : SHIM_LATCH_MASK);
    pending = (shim_hardware(s) | s->software) & s->mask;
    for (unsigned i = 0; i < ARRAY_SIZE(ip); i++) {
        s->ip[i] = legacy ? i == 0 && pending : !!(pending & ip[i]);
    }
}

/* The 64-bit registers at +0x10 to +0x28; the rest of the block is not. */
static MemTxResult shim_irq_register(QTestState *s, unsigned offset,
                                     uint64_t *value, bool write)
{
    bool legacy = s->pair.live.e.legacy_software;

    if (!write) {
        *value = offset == 0x10 ? shim_hardware(s) | s->software :
                 offset == 0x18 ? s->mask :
                 offset == 0x20 ? s->software : shim_hardware(s);
        return MEMTX_OK;
    }
    if (offset == 0x18 && (legacy || !(*value >> 32))) {
        s->mask = legacy ? (uint32_t)*value : *value;
    } else if (offset == 0x20 && !(*value & ~(uint64_t)shim_software_mask(s))) {
        s->software = *value;
    } else if (offset == 0x28 && !(*value >> 32)) {
        s->latched &= *value;
    } else {
        shim_unsupported(g_strdup_printf("CRIME register 0x%x", offset));
    }
    shim_irq_update(s);
    return MEMTX_OK;
}

static MemTxResult shim_access(QTestState *s, uint64_t addr, uint64_t *value,
                               unsigned size, bool write)
{
    uint8_t *ram;

    /* A store of a narrow width keeps only that many bytes of the value. */
    if (write && size < 8) {
        *value &= (1ULL << (8 * size)) - 1;
    }
    if (addr >= CRIME_BASE && addr < CRIME_BASE + CRIME_SPAN) {
        if (size == 8 && ((addr - CRIME_BASE >= 0x18 &&
                           addr - CRIME_BASE <= 0x28 &&
                           !((addr - CRIME_BASE) & 7)) ||
                          (addr - CRIME_BASE == 0x10 && !write))) {
            return shim_irq_register(s, addr - CRIME_BASE, value, write);
        }
        /*
         * The rest of the memory controller is not modelled: its error
         * registers read the idle zero.
         */
        if (!write &&
            ((addr - CRIME_BASE >= 0x10 && addr - CRIME_BASE + size <= 0x20) ||
             (size == 8 && (addr - CRIME_BASE == 0x40 ||
                            addr - CRIME_BASE == 0x250 ||
                            addr - CRIME_BASE == 0x258 ||
                            (addr - CRIME_BASE == 0x48 &&
                             s->pair.live.e.legacy_software))))) {
            *value = 0;
            return MEMTX_OK;
        }
        if (write && size == 8 && !*value && s->pair.live.e.legacy_software &&
            (addr - CRIME_BASE == 0x48 || addr - CRIME_BASE == 0x250)) {
            return MEMTX_OK;
        }
        if (!in_engine(addr)) {
            shim_unsupported(g_strdup_printf("CRIME register 0x%" PRIx64,
                                             (uint64_t)(addr - CRIME_BASE)));
        }
        if (write) {
            pair_write(&s->pair, addr - CRIME_BASE, *value, size);
        } else {
            *value = pair_read(&s->pair, addr - CRIME_BASE, size);
        }
        shim_note_result(s);
        return s->pair.live.result;
    }
    ram = crime_test_host_ptr(&s->pair.live.host, addr, size);
    if (!ram) {
        shim_unsupported("address outside the modelled RAM");
    }
    /* RAM holds target (big endian) byte order. */
    if (write) {
        uint8_t *other = crime_test_host_ptr(&s->pair.frozen.host, addr, size);

        for (unsigned i = 0; i < size; i++) {
            ram[i] = other[i] = *value >> (8 * (size - 1 - i));
        }
    } else {
        *value = 0;
        for (unsigned i = 0; i < size; i++) {
            *value = *value << 8 | ram[i];
        }
    }
    return MEMTX_OK;
}

static uint64_t shim_read(QTestState *s, uint64_t addr, unsigned size)
{
    uint64_t v = 0;

    shim_access(s, addr, &v, size, false);
    return v;
}

static void shim_write(QTestState *s, uint64_t addr, uint64_t v, unsigned size)
{
    shim_access(s, addr, &v, size, true);
}

static uint8_t qtest_readb(QTestState *s, uint64_t a)
{
    return shim_read(s, a, 1);
}

static uint16_t qtest_readw(QTestState *s, uint64_t a)
{
    return shim_read(s, a, 2);
}

static uint32_t qtest_readl(QTestState *s, uint64_t a)
{
    return shim_read(s, a, 4);
}

static uint64_t qtest_readq(QTestState *s, uint64_t a)
{
    return shim_read(s, a, 8);
}

static void qtest_writeb(QTestState *s, uint64_t a, uint8_t v)
{
    shim_write(s, a, v, 1);
}

static void qtest_writew(QTestState *s, uint64_t a, uint16_t v)
{
    shim_write(s, a, v, 2);
}

static void qtest_writel(QTestState *s, uint64_t a, uint32_t v)
{
    shim_write(s, a, v, 4);
}

static void qtest_writeq(QTestState *s, uint64_t a, uint64_t v)
{
    shim_write(s, a, v, 8);
}

static void qtest_memread(QTestState *s, uint64_t addr, void *data,
                          size_t len)
{
    uint8_t *ram;

    if (in_engine(addr)) {
        /* The bus splits it into aligned reads of at most 8 bytes. */
        for (size_t done = 0; done < len;) {
            unsigned size = pow2floor(MIN(len - done, 8));
            uint64_t value = 0;

            shim_access(s, addr + done, &value, size, false);
            for (unsigned i = 0; i < size; i++) {
                ((uint8_t *)data)[done + i] = value >> (8 * (size - 1 - i));
            }
            done += size;
        }
        return;
    }
    ram = crime_test_host_ptr(&s->pair.live.host, addr, len);
    if (!ram) {
        shim_unsupported("address outside the modelled RAM");
    }
    memcpy(data, ram, len);
}

static void qtest_memwrite(QTestState *s, uint64_t addr, const void *data,
                           size_t len)
{
    uint8_t *a, *b;

    if (in_engine(addr)) {
        shim_unsupported("memory write of the engine window");
    }
    a = crime_test_host_ptr(&s->pair.live.host, addr, len);
    b = crime_test_host_ptr(&s->pair.frozen.host, addr, len);
    if (!a) {
        shim_unsupported("address outside the modelled RAM");
    }
    memcpy(a, data, len);
    memcpy(b, data, len);
}

static void qtest_memset(QTestState *s, uint64_t addr, uint8_t pattern,
                         size_t len)
{
    g_autofree uint8_t *data = g_malloc(len);

    memset(data, pattern, len);
    qtest_memwrite(s, addr, data, len);
}

static void qtest_system_reset(QTestState *s)
{
    s->mask = s->latched = s->software = 0;
    shim_irq_update(s);
    pair_reset(&s->pair);
}

/*
 * Migration: writes and reads the layout crime.c saves for the engine and
 * repeats its checks; a stream with timer or error state is skipped.
 */
#define SHIM_INTERFACE_REVISION 1

typedef struct ShimWriter {
    GByteArray *out;
} ShimWriter;

static void shim_put(ShimWriter *w, uint64_t value, unsigned bytes)
{
    for (unsigned i = bytes; i--;) {
        g_byte_array_append(w->out, (uint8_t[]){ value >> (8 * i) }, 1);
    }
}

static void shim_put_words(ShimWriter *w, const uint64_t *words, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        shim_put(w, words[i], 8);
    }
}

static void shim_put_subsection(ShimWriter *w, const char *name)
{
    shim_put(w, 5, 1);
    shim_put(w, strlen(name), 1);
    g_byte_array_append(w->out, (const uint8_t *)name, strlen(name));
    shim_put(w, 1, 4);
}

static GByteArray *shim_save(QTestState *s)
{
    ShimWriter w = { g_byte_array_new() };
    const CrimeEngine *e = &s->pair.live.e;
    unsigned i;

    shim_put(&w, 4, 1);
    shim_put(&w, 0, 4);
    shim_put(&w, strlen("sgi-crime"), 1);
    g_byte_array_append(w.out, (const uint8_t *)"sgi-crime", 9);
    shim_put(&w, 0, 4);
    shim_put(&w, 2, 4);
    shim_put(&w, shim_hardware(s), 4);
    shim_put(&w, s->mask, 4);
    shim_put(&w, s->software, 4);
    shim_put(&w, 0, 4 * 2);     /* timer base and fraction */

    shim_put_subsection(&w, "sgi-crime/linear-transfer");
    shim_put(&w, 1, 1);                         /* functional */
    shim_put(&w, SHIM_INTERFACE_REVISION, 1);
    shim_put_words(&w, e->transfer.tlb, 32);
    for (i = 0; i < 10; i++) {
        shim_put(&w, e->transfer.parameter[i], 4);
    }
    shim_put(&w, e->transfer.ecc_enable, 8);
    shim_put(&w, 0, 4 * 2);     /* memory error status and address */
    shim_put_words(&w, e->transfer.clip, 4);

    shim_put_subsection(&w, "sgi-crime/profile");
    shim_put(&w, e->legacy_software, 1);
    shim_put(&w, 1, 1);
    shim_put(&w, 0, 1);         /* configuration */
    shim_put(&w, s->inputs, 4);
    shim_put(&w, s->latched, 4);
    shim_put(&w, 0, 8 + 4 * 3); /* error registers */

    shim_put_subsection(&w, "sgi-crime/renderer");
    shim_put_words(&w, e->render.tlb, 192);
    shim_put_words(&w, e->render.parameter, 128);
    shim_put_words(&w, e->render.texture, 28);
    shim_put_words(&w, e->render.ifb_data, 64);
    shim_put_words(&w, e->render.ifb_address, 64);
    shim_put(&w, e->render.ifb_head, 1);

    shim_put_subsection(&w, "sgi-crime/ecc-replacement");
    shim_put(&w, 0, 8);
    shim_put(&w, 0, 1);         /* end of stream */
    return w.out;
}

typedef struct ShimReader {
    const uint8_t *at, *end;
    bool short_read;
} ShimReader;

static uint64_t shim_get(ShimReader *r, unsigned bytes)
{
    uint64_t value = 0;

    if (r->end - r->at < bytes) {
        r->short_read = true;
        r->at = r->end;
        return 0;
    }
    while (bytes--) {
        value = value << 8 | *r->at++;
    }
    return value;
}

static void shim_get_words(ShimReader *r, uint64_t *words, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        words[i] = shim_get(r, 8);
    }
}

/* What a stream holds before the shell's checks have accepted it. */
typedef struct ShimImage {
    uint32_t hardware, enable, software, timer_fraction;
    uint32_t inputs, latched;
    CrimeTransferState transfer;
    CrimeRenderState render;
    bool got_transfer, got_profile, got_render, got_ecc;
} ShimImage;

static bool shim_check_transfer(const QTestState *s, const ShimImage *im)
{
    const CrimeEngine *e = &s->pair.live.e;

    return im->transfer.ecc_enable <= 1 &&
           (e->legacy_software || !im->transfer.parameter[2]) &&
           (e->legacy_software ||
            !(im->transfer.clip[0] | im->transfer.clip[1] |
              im->transfer.clip[2] | im->transfer.clip[3]));
}

static bool shim_check_render(const QTestState *s, const ShimImage *im)
{
    const CrimeRenderState *r = &im->render;
    bool active = s->pair.live.e.legacy_software;

    for (unsigned i = 0; i < ARRAY_SIZE(r->parameter); i++) {
        unsigned size = 0;
        bool known = crime_engine_register(i * 4, &size);

        if ((!active && r->parameter[i]) || (!known && r->parameter[i]) ||
            (known && size == 4 && r->parameter[i] >> 32)) {
            return false;
        }
    }
    for (unsigned i = 0; i < 64; i++) {
        if (!active && (r->ifb_data[i] || r->ifb_address[i])) {
            return false;
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(r->tlb); i++) {
        if (!active && r->tlb[i]) {
            return false;
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(r->texture); i++) {
        if (!active && r->texture[i]) {
            return false;
        }
    }
    return r->ifb_head < 64 && (active || !r->ifb_head);
}

static const char *shim_parse(QTestState *s, ShimReader *r, ShimImage *im)
{
    const CrimeEngine *e = &s->pair.live.e;
    uint32_t error_words = 0;
    uint64_t error_words64 = 0;
    unsigned idlen;

    if (shim_get(r, 1) != 4) {
        return "bad section type";
    }
    shim_get(r, 4);
    idlen = shim_get(r, 1);
    if (r->short_read || r->end - r->at < idlen ||
        idlen != 9 || memcmp(r->at, "sgi-crime", 9)) {
        return "unknown section";
    }
    r->at += idlen;
    shim_get(r, 4);
    if (shim_get(r, 4) != 2) {
        return "bad version";
    }
    im->hardware = shim_get(r, 4);
    im->enable = shim_get(r, 4);
    im->software = shim_get(r, 4);
    shim_get(r, 4);
    im->timer_fraction = shim_get(r, 4);
    while (!r->short_read && r->at < r->end && *r->at == 5) {
        unsigned len;
        g_autofree char *name = NULL;

        r->at++;
        len = shim_get(r, 1);
        if (r->end - r->at < len) {
            return "truncated stream";
        }
        name = g_strndup((const char *)r->at, len);
        r->at += len;
        if (shim_get(r, 4) != 1) {
            return "bad subsection version";
        }
        if (!g_strcmp0(name, "sgi-crime/linear-transfer")) {
            if (shim_get(r, 1) != 1 ||
                shim_get(r, 1) != SHIM_INTERFACE_REVISION) {
                return "transfer policy differs";
            }
            shim_get_words(r, im->transfer.tlb, 32);
            for (unsigned i = 0; i < 10; i++) {
                im->transfer.parameter[i] = shim_get(r, 4);
            }
            im->transfer.ecc_enable = shim_get(r, 8);
            error_words |= shim_get(r, 4) | shim_get(r, 4);
            shim_get_words(r, im->transfer.clip, 4);
            if (r->short_read || !shim_check_transfer(s, im)) {
                return "invalid transfer state";
            }
            im->got_transfer = true;
        } else if (!g_strcmp0(name, "sgi-crime/profile")) {
            if (shim_get(r, 1) != e->legacy_software || shim_get(r, 1) != 1 ||
                shim_get(r, 1) != 0) {
                return "profile differs";
            }
            im->inputs = shim_get(r, 4);
            im->latched = shim_get(r, 4);
            error_words64 |= shim_get(r, 8);
            error_words |= shim_get(r, 4) | shim_get(r, 4) | shim_get(r, 4);
            if (r->short_read || (im->latched & ~shim_latch_mask(s))) {
                return "invalid profile state";
            }
            im->got_profile = true;
        } else if (!g_strcmp0(name, "sgi-crime/renderer")) {
            shim_get_words(r, im->render.tlb, 192);
            shim_get_words(r, im->render.parameter, 128);
            shim_get_words(r, im->render.texture, 28);
            shim_get_words(r, im->render.ifb_data, 64);
            shim_get_words(r, im->render.ifb_address, 64);
            im->render.ifb_head = shim_get(r, 1);
            if (r->short_read || !shim_check_render(s, im)) {
                return "invalid renderer state";
            }
            im->got_render = true;
        } else if (!g_strcmp0(name, "sgi-crime/ecc-replacement")) {
            error_words64 |= shim_get(r, 8);
            im->got_ecc = true;
        } else {
            return "unknown subsection";
        }
    }
    if (r->short_read || r->at == r->end || *r->at != 0) {
        return "truncated stream";
    }
    if (error_words || error_words64) {
        shim_unsupported("migrated error or ECC state");
    }
    if (!im->got_transfer || !im->got_profile || !im->got_render ||
        !im->got_ecc) {
        return "missing section";
    }
    if (im->timer_fraction >= 1000000000U ||
        (im->hardware & shim_software_mask(s)) ||
        (im->software & ~shim_software_mask(s))) {
        return "bad interrupt or timer state";
    }
    im->latched |= im->inputs & shim_latch_mask(s);
    if (im->hardware != ((im->inputs & ~shim_software_mask(s) &
                          ~shim_latch_mask(s)) | im->latched)) {
        return "inconsistent interrupt state";
    }
    return NULL;
}

/* Load a stream into a state waiting for one; false leaves it unchanged. */
static void shim_load(QTestState *to, const uint8_t *data, size_t length)
{
    ShimReader r = { data, data + length, false };
    ShimImage *im = g_new0(ShimImage, 1);
    const char *error = shim_parse(to, &r, im);

    if (!error) {
        Side *sides[2] = { &to->pair.live, &to->pair.frozen };

        for (unsigned i = 0; i < 2; i++) {
            sides[i]->e.transfer = im->transfer;
            sides[i]->e.render = im->render;
            sides[i]->e.healthy_memory_reported = false;
            sides[i]->e.render_mode_reported = 0;
        }
        to->mask = im->enable;
        to->software = im->software;
        to->inputs = im->inputs;
        to->latched = im->latched;
        shim_irq_update(to);
        shim_migrations++;
    } else {
        shim_load_failures++;
    }
    to->migration = error ? "failed" : "completed";
    to->error = error;
    g_free(im);
}

/* RAM saved with a file stream, which the shim's streams do not carry. */
static GHashTable *shim_saved_ram;

static void shim_copy_ram(QTestState *to, const CrimeTestRamImage *img)
{
    crime_test_host_load_ram(&to->pair.live.host, img);
    crime_test_host_load_ram(&to->pair.frozen.host, img);
}

static void shim_forget_ram(void)
{
    if (shim_saved_ram) {
        g_hash_table_remove_all(shim_saved_ram);
    }
}

static const char *shim_exec_path(const char *uri, bool outgoing,
                                  char **path)
{
    const char *prefix = outgoing ? "exec:cat > " : "exec:cat ";

    if (!g_str_has_prefix(uri, prefix)) {
        return NULL;
    }
    *path = g_shell_unquote(uri + strlen(prefix), NULL);
    return *path;
}

/* Where an incoming stream is read from: the file now, or a socket later. */
static void shim_listen(QTestState *to, const char *uri)
{
    g_autofree char *path = NULL;

    if (!to->incoming) {
        shim_unsupported("migrate-incoming on a running machine");
    }
    g_free(to->listen);
    to->listen = g_strdup(uri);
    if (shim_exec_path(uri, false, &path)) {
        g_autofree char *stream = NULL;
        gsize length;

        const CrimeTestRamImage *ram;

        g_assert_true(g_file_get_contents(path, &stream, &length, NULL));
        shim_load(to, (const uint8_t *)stream, length);
        ram = shim_saved_ram ? g_hash_table_lookup(shim_saved_ram, path) :
                               NULL;
        if (!to->error && ram && to->migrate_ram &&
            ram->size == to->pair.ram_size) {
            shim_copy_ram(to, ram);
        }
    } else if (!g_str_has_prefix(uri, "unix:")) {
        shim_unsupported("migration URI");
    }
}

/* Send a source's state to a file or to the state listening on a socket. */
static void shim_migrate(QTestState *from, const char *uri)
{
    g_autoptr(GByteArray) stream = shim_save(from);
    g_autofree char *path = NULL;
    QTestState *to = NULL;

    if (shim_exec_path(uri, true, &path)) {
        g_assert_true(g_file_set_contents(path, (const char *)stream->data,
                                          stream->len, NULL));
        if (!shim_saved_ram) {
            shim_saved_ram = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                   g_free,
                                                   (GDestroyNotify)
                                                   crime_test_ram_image_free);
        }
        g_hash_table_replace(shim_saved_ram, g_strdup(path),
                             crime_test_host_save_ram(&from->pair.live.host));
    } else if (g_str_has_prefix(uri, "unix:")) {
        for (unsigned i = 0; shim_states && i < shim_states->len; i++) {
            QTestState *s = g_ptr_array_index(shim_states, i);

            if (s != from && s->listen && !s->migration &&
                !strcmp(s->listen, uri)) {
                to = s;
            }
        }
        if (!to) {
            shim_unsupported("migration without a listening destination");
        }
        shim_load(to, stream->data, stream->len);
        if (!to->error && to->migrate_ram && from->migrate_ram) {
            CrimeTestRamImage *img =
                crime_test_host_save_ram(&from->pair.live.host);

            shim_copy_ram(to, img);
            crime_test_ram_image_free(img);
        }
    } else {
        shim_unsupported("migration URI");
    }
    from->migration = "completed";
    from->postmigrate = true;
    from->running = false;
}

/* The URI of a migrate request, as the test formatted it. */
static char *shim_request_uri(const char *request)
{
    const char *start = strstr(request, "'uri':");
    const char *end;

    g_assert_nonnull(start);
    start += strlen("'uri':");
    end = strstr(start, ",'exit-on-error'");
    if (!end) {
        end = strchr(start, '}');
    }
    g_assert_nonnull(end);
    while (end > start && end[-1] == ' ') {
        end--;
    }
    return g_strndup(start, end - start);
}

/* Run state, a refusal that stops the VM, and migration. */
static QDict *shim_reply(QTestState *s, const char *request)
{
    QDict *reply = qdict_new();
    QDict *status = qdict_new();

    if (shim_has(request, "'cont'")) {
        if (s->postmigrate) {
            s->postmigrate = s->stopped = false;
        }
        s->running = !s->stopped;
    } else if (shim_has(request, "'stop'")) {
        s->running = false;
    } else if (shim_has(request, "'migrate-incoming'")) {
        g_autofree char *uri = shim_request_uri(request);

        shim_listen(s, uri);
    } else if (shim_has(request, "'migrate'")) {
        g_autofree char *uri = shim_request_uri(request);

        shim_migrate(s, uri);
    } else if (shim_has(request, "'query-migrate'")) {
        if (s->migration) {
            qdict_put_str(status, "status", s->migration);
        }
        if (s->error) {
            qdict_put_str(status, "error-desc", s->error);
        }
    } else if (!shim_has(request, "query-status")) {
        shim_unsupported(g_strdup_printf("QMP %s", request));
    }
    if (shim_has(request, "query-status")) {
        qdict_put_str(status, "status", s->postmigrate ? "postmigrate" :
                      s->stopped ? "internal-error" :
                      s->running ? "running" : "prelaunch");
        qdict_put_bool(status, "running", s->running);
    }
    qdict_put(reply, "return", status);
    qobject_ref(status);
    return reply;
}

static QDict *qtest_qmp_assert_success_ref(QTestState *s, const char *fmt, ...)
    G_GNUC_PRINTF(2, 3);
static QDict *qtest_qmp_assert_success_ref(QTestState *s, const char *fmt, ...)
{
    g_autofree char *request = NULL;
    QDict *reply;
    QDict *status;
    va_list ap;

    va_start(ap, fmt);
    request = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    reply = shim_reply(s, request);
    status = qdict_get_qdict(reply, "return");
    qobject_ref(status);
    qobject_unref(reply);
    return status;
}

static void qtest_qmp_assert_success(QTestState *s, const char *fmt, ...)
    G_GNUC_PRINTF(2, 3);
static void qtest_qmp_assert_success(QTestState *s, const char *fmt, ...)
{
    g_autofree char *request = NULL;
    va_list ap;

    va_start(ap, fmt);
    request = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    qobject_unref(shim_reply(s, request));
}

static QDict *qtest_qmp(QTestState *s, const char *fmt, ...)
    G_GNUC_PRINTF(2, 3);
static QDict *qtest_qmp(QTestState *s, const char *fmt, ...)
{
    g_autofree char *request = NULL;
    va_list ap;

    va_start(ap, fmt);
    request = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    return shim_reply(s, request);
}

/* No board: cases that need the o2 machine are not registered. */
static bool qtest_has_machine(const char *name)
{
    return false;
}

static bool qtest_get_irq(QTestState *s, int n)
{
    return s->ip[n];
}

/* Only the two input banks the engine tests drive. */
static void qtest_set_irq_in(QTestState *s, const char *path, const char *name,
                             int n, int level)
{
    unsigned bit = n + (!g_strcmp0(name, "external") ? 16 : 0);

    if (g_strcmp0(name, "mace") && g_strcmp0(name, "external")) {
        shim_unsupported("IRQ input");
    }
    s->inputs = (s->inputs & ~(1U << bit)) | (!!level << bit);
    shim_irq_update(s);
}

static void qtest_irq_intercept_out_named(QTestState *s, const char *path,
                                          const char *name)
{
}

/* The engine has no timer: virtual time passing changes nothing. */
static int64_t qtest_clock_step(QTestState *s, int64_t step)
{
    return 0;
}

/* Anything else a case reaches is outside the engine. */
#define SHIM_UNSUPPORTED(ret, name, args, what) \
    static ret name args { shim_unsupported(what); }
SHIM_UNSUPPORTED(int, qtest_pid, (QTestState *s), "process id")
#undef SHIM_UNSUPPORTED

/* The migration is over by the time the call returns. */
static void sgi_wait_migration(QTestState *s, const char *status)
{
    g_assert_cmpstr(s->migration, ==, status);
}

static void sgi_wait_postmigrate(QTestState *s)
{
    g_assert_true(s->postmigrate);
}

static void sgi_migrate_stopped(QTestState *from, const char *uri)
{
    shim_migrate(from, uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_postmigrate(from);
}

static void sgi_migrate_resume(QTestState *to)
{
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{ 'execute': 'cont' }");
    g_assert_true(to->running);
}

/* memtx_*: the same accesses as a CPU would issue, answered by the pair. */
static MemTxResult memtx_read(QTestState *s, uint64_t addr, uint64_t *value,
                              unsigned size)
{
    return shim_access(s, addr, value, size, false);
}

static MemTxResult memtx_write(QTestState *s, uint64_t addr, uint64_t value,
                               unsigned size)
{
    return shim_access(s, addr, &value, size, true);
}

static MemTxResult memtx_load(QTestState *s, uint64_t addr, uint64_t *value,
                              unsigned size)
{
    return memtx_read(s, addr, value, size);
}

static MemTxResult memtx_store(QTestState *s, uint64_t addr, uint64_t value,
                               unsigned size)
{
    return memtx_write(s, addr, value, size);
}

#define MEMTX_ADAPTER(suffix, type, size) \
static MemTxResult memtx_read##suffix(QTestState *s, uint64_t addr, \
                                      type *value) \
{ \
    uint64_t wide; \
    MemTxResult result = memtx_read(s, addr, &wide, size); \
    *value = wide; \
    return result; \
} \
static MemTxResult memtx_write##suffix(QTestState *s, uint64_t addr, \
                                       type value) \
{ \
    return memtx_write(s, addr, value, size); \
}
MEMTX_ADAPTER(b, uint8_t, 1)
MEMTX_ADAPTER(w, uint16_t, 2)
MEMTX_ADAPTER(l, uint32_t, 4)
MEMTX_ADAPTER(q, uint64_t, 8)
#undef MEMTX_ADAPTER

/*
 * A skipped case is declared in CI as unavailable, so a source defines the
 * least share of its cases that must still run. Without one, none may skip.
 */
#ifndef CRIME_REPLAY_MIN_RUN_PERCENT
#define CRIME_REPLAY_MIN_RUN_PERCENT 100
#endif

static unsigned shim_ran, shim_skipped;

/* Registration: each case runs under a skip handler. */
typedef struct ShimCase {
    void (*plain)(void);
    void (*data)(const void *);
    const void *arg;
} ShimCase;

static void shim_run(gconstpointer opaque)
{
    const ShimCase *c = opaque;

    shim_skip_reason = NULL;
    if (sigsetjmp(shim_skip, 1) == 0) {
        if (c->plain) {
            c->plain();
        } else {
            c->data(c->arg);
        }
        shim_ran++;
        shim_forget_ram();
        return;
    }
    shim_skipped++;
    shim_forget_ram();
    while (shim_states && shim_states->len) {
        shim_release(g_ptr_array_index(shim_states, 0));
    }
    qtest_prereq_missing("CRIME_REPLAY_MODEL", shim_skip_reason);
}

static void shim_floor(void)
{
    g_assert_cmpuint(shim_ran * 100, >=,
                     (shim_ran + shim_skipped) * CRIME_REPLAY_MIN_RUN_PERCENT);
}

/*
 * CRIME_REPLAY_SHARD=K/N registers every Nth case from the Kth, so N Meson
 * tests split one binary's cases and each case runs exactly once.
 */
static void shim_add(const char *path, ShimCase c)
{
    static unsigned int index, shard, shards = 1;
    static bool parsed, floor_added;
    g_autofree char *full = g_strdup_printf("/mips64/%s", path);

    if (!parsed) {
        const char *spec = g_getenv("CRIME_REPLAY_SHARD");

        parsed = true;
        if (spec && (sscanf(spec, "%u/%u", &shard, &shards) != 2 ||
                     shards == 0 || shard >= shards)) {
            g_error("bad CRIME_REPLAY_SHARD '%s'", spec);
        }
    }
    if (index++ % shards == shard) {
        g_test_add_data_func(full, g_memdup2(&c, sizeof(c)), shim_run);
        /* Its own group, added after the first case's, so it runs last. */
        if (!floor_added) {
            floor_added = true;
            g_test_add_func("/mips64/replay-floor/min-run", shim_floor);
        }
    }
}

static void qtest_add_func(const char *path, void (*fn)(void))
{
    shim_add(path, (ShimCase) { .plain = fn });
}

static void qtest_add_data_func(const char *path, const void *data,
                                void (*fn)(const void *))
{
    shim_add(path, (ShimCase) { .data = fn, .arg = data });
}

static void qtest_add_data_func_full(const char *path, void *data,
                                     void (*fn)(const void *),
                                     GDestroyNotify destroy)
{
    shim_add(path, (ShimCase) { .data = fn, .arg = data });
}

#endif
