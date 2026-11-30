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
    uint32_t inputs, latched;
    bool ip[5];         /* the CPU interrupt outputs */
} QTestState;

static QTestState *shim_current;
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
    QTestState *s;
    va_list ap;

    va_start(ap, fmt);
    line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    tokens = g_strsplit(line, " ", -1);
    for (char **t = tokens; *t; t++) {
        g_auto(GStrv) props = NULL;

        if (!**t || !g_strcmp0(*t, "-S") || !g_strcmp0(*t, "-M") ||
            !g_strcmp0(*t, "none") || !g_strcmp0(*t, "-cpu") ||
            !g_strcmp0(*t, "R10000") || !g_strcmp0(*t, "-d") ||
            !g_strcmp0(*t, "guest_errors,unimp") ||
            !g_strcmp0(*t, "-device") || !g_strcmp0(*t, "-object")) {
            continue;
        }
        props = g_strsplit(*t, ",", -1);
        if (!g_strcmp0(props[0], "memory-transaction-test")) {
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
    shim_current = s;
    return s;
}

static unsigned shim_ops, shim_writes, shim_notes, shim_refused, shim_cases;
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
    }
}

static void qtest_quit(QTestState *s)
{
    shim_totals(s);
    pair_end(&s->pair);
    pair_free(&s->pair);
    g_free(s);
    shim_current = NULL;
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
    pending = shim_hardware(s) & s->mask;
    for (unsigned i = 0; i < ARRAY_SIZE(ip); i++) {
        s->ip[i] = legacy ? i == 0 && pending : !!(pending & ip[i]);
    }
}

/* 64-bit stores to the mask and reads of the pending bits; the rest is not. */
static MemTxResult shim_irq_register(QTestState *s, unsigned offset,
                                     uint64_t *value, bool write)
{
    if (offset == 0x10 && !write) {
        *value = shim_hardware(s);
    } else if (offset == 0x18 && !write) {
        *value = s->mask;
    } else if (offset == 0x18 && s->pair.live.e.legacy_software) {
        s->mask = (uint32_t)*value;
    } else if (offset == 0x18 && !(*value >> 32)) {
        s->mask = *value;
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

    if (addr >= CRIME_BASE && addr < CRIME_BASE + CRIME_SPAN) {
        if (size == 8 && (addr - CRIME_BASE == 0x18 ||
                          (addr - CRIME_BASE == 0x10 && !write))) {
            return shim_irq_register(s, addr - CRIME_BASE, value, write);
        }
        /*
         * The rest of the memory controller is not modelled. Its CPU error
         * status (0x10 to 0x1f) reads as the idle zero the engine must leave.
         */
        if (!write && addr - CRIME_BASE >= 0x10 &&
            addr - CRIME_BASE + size <= 0x20) {
            *value = 0;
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
        shim_unsupported("memory read of the engine window");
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
    s->mask = s->latched = 0;
    shim_irq_update(s);
    pair_reset(&s->pair);
}

/* Only the run state is modelled: a refusal stops the VM. */
static QDict *shim_reply(QTestState *s, const char *request)
{
    QDict *reply = qdict_new();
    QDict *status = qdict_new();

    if (shim_has(request, "'cont'")) {
        s->running = !s->stopped;
    } else if (!shim_has(request, "query-status")) {
        shim_unsupported(g_strdup_printf("QMP %s", request));
    }
    qdict_put_str(status, "status", s->stopped ? "internal-error" :
                  s->running ? "running" : "prelaunch");
    qdict_put_bool(status, "running", s->running);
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
SHIM_UNSUPPORTED(void, sgi_wait_migration,
                 (QTestState *s, const char *status), "migration")
SHIM_UNSUPPORTED(void, sgi_migrate_stopped, (QTestState *s, const char *u),
                 "migration")
SHIM_UNSUPPORTED(void, sgi_migrate_resume, (QTestState *s), "migration")
#undef SHIM_UNSUPPORTED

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
        return;
    }
    shim_skipped++;
    if (shim_current) {
        pair_free(&shim_current->pair);
        g_free(shim_current);
        shim_current = NULL;
    }
    qtest_prereq_missing("CRIME_REPLAY_MODEL", shim_skip_reason);
}

static void shim_floor(void)
{
    g_assert_cmpuint(shim_ran * 100, >=,
                     (shim_ran + shim_skipped) * CRIME_REPLAY_MIN_RUN_PERCENT);
}

static void shim_add(const char *path, ShimCase c)
{
    static bool floor_added;
    g_autofree char *full = g_strdup_printf("/mips64/%s", path);

    g_test_add_data_func(full, g_memdup2(&c, sizeof(c)), shim_run);
    /* Its own group, added after the first case's, so it runs last. */
    if (!floor_added) {
        floor_added = true;
        g_test_add_func("/mips64/replay-floor/min-run", shim_floor);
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
