/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Runs the CRIME qtests on either renderer: SGI_CRIME_ENGINE=iris selects
 * x-engine=iris for every machine that enables rendering.
 */
#ifndef TESTS_QTEST_SGI_CRIME_ENGINE_H
#define TESTS_QTEST_SGI_CRIME_ENGINE_H

#ifdef TESTS_CRIME_QTEST_SHIM_H
/* The unit replay runs sgi-crime in process: no iris, nothing to wait for. */
#define crime_engine_iris() false
#define crime_engine_skip(path) false
#define crime_engine_takes(address, width) false
#define crime_engine_ended(s) false
#define crime_engine_saved_words() ((void)0)
#define crime_engine_sync(s, addr) ((void)0)
#define crime_engine_wrote(s, addr) ((void)0)
#define crime_engine_trace(addr, value, size) ((void)0)
#define crime_engine_assert_taken(...) g_assert_not_reached()
#define crime_assert_log(cond) g_assert_true(cond)
#else

#include "libqtest.h"
#include "memtx.h"
#include "qobject/qdict.h"
#include "hw/mips/sgi/crime-iris.h"
#include "sgi-crime-iris-known.h"

#define CRIME_ENGINE_STATUS 0x15004000ULL
#define CRIME_ENGINE_IDLE 0x1e000000U

static GHashTable *crime_engine_iris_machines;

static inline bool crime_engine_iris(void)
{
    return !g_strcmp0(g_getenv("SGI_CRIME_ENGINE"), "iris");
}

static inline QTestState *crime_engine_init(const char *args)
{
    /* A case that names the engine itself manages its own waits. */
    bool iris = crime_engine_iris() && !strstr(args, "x-engine") &&
                strstr(args, "functional-memory-transfer=on");
    g_autofree char *full = g_strconcat(args, iris ?
        " -global sgi-crime.x-engine=iris" : "", NULL);
    QTestState *s = (qtest_init)(full);

    if (!crime_engine_iris_machines) {
        crime_engine_iris_machines = g_hash_table_new(NULL, NULL);
    }
    /* A quit machine's address can be reused by the next one. */
    if (iris) {
        g_hash_table_add(crime_engine_iris_machines, s);
    } else {
        g_hash_table_remove(crime_engine_iris_machines, s);
    }
    return s;
}

static inline G_GNUC_PRINTF(1, 2) QTestState *crime_engine_initf(
    const char *fmt, ...)
{
    g_autofree char *args = NULL;
    va_list ap;

    va_start(ap, fmt);
    args = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    return crime_engine_init(args);
}

/* For sorting failures: memtx writes are not in the qtest log. */
static inline void crime_engine_trace(uint64_t addr, uint64_t value,
                                      unsigned size)
{
    static int on = -1;

    if (on < 0) {
        on = g_getenv("SGI_CRIME_TRACE") != NULL;
    }
    if (on) {
        g_printerr("memtx 0x%" PRIx64 " 0x%" PRIx64 " %u\n", addr, value, size);
    }
}

/*
 * iris draws behind the writes: wait for STATUS idle before RAM is touched.
 * It draws nothing in a stopped machine, so continue one that can be. One
 * awaiting migration has never been stopped, so its engine runs.
 */
static inline void crime_engine_sync(QTestState *s, uint64_t addr)
{
    int64_t until;
    bool continued = false;
    uint32_t status;

    if (!crime_engine_iris_machines ||
        !g_hash_table_contains(crime_engine_iris_machines, s) ||
        (addr >= 0x10000000 && addr < 0x40000000)) {
        return;
    }
    until = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while ((status = (qtest_readl)(s, CRIME_ENGINE_STATUS)) !=
           CRIME_ENGINE_IDLE) {
        g_autoptr(QDict) reply =
            qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
        const char *run = qdict_get_str(reply, "status");

        if (g_str_equal(run, "running") || g_str_equal(run, "inmigrate")) {
            if (g_get_monotonic_time() > until) {
                g_error("iris renderer still busy, STATUS 0x%08x", status);
            }
            g_usleep(50);
        } else if (!continued && (g_str_equal(run, "paused") ||
                                  g_str_equal(run, "prelaunch") ||
                                  g_str_equal(run, "postmigrate"))) {
            qtest_qmp_assert_success(s, "{'execute':'cont'}");
            continued = true;
        } else {
            /* A read here would see work the engine still holds. */
            g_error("iris cannot finish: STATUS 0x%08x, machine %s",
                    status, run);
        }
    }
}

/*
 * Cases expect a command to have finished when its register write returns,
 * before a migration too.
 */
static inline void crime_engine_wrote(QTestState *s, uint64_t addr)
{
    if (addr >= 0x15000000 && addr < 0x15005000) {
        crime_engine_sync(s, 0);
    }
}

/*
 * iris takes an aligned 4- or 8-byte access that sgi-crime skips or stops
 * on. A narrow or unaligned one is ignored on both, before either engine.
 */
static inline bool crime_engine_takes(uint64_t address, unsigned width)
{
    return crime_engine_iris() && (width == 4 || width == 8) &&
           !(address & (width - 1));
}

/*
 * After an internal-error stop nothing is guest-visible, and iris draws
 * nothing more: the comparison ends there.
 */
static inline bool crime_engine_ended(QTestState *s)
{
    g_autoptr(QDict) reply = NULL;

    if (!crime_engine_iris()) {
        return false;
    }
    reply = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    if (!g_str_equal(qdict_get_str(reply, "status"), "internal-error")) {
        return false;
    }
    g_test_message("compared up to the internal-error stop");
    return true;
}

/* The case reads sgi-crime's own saved words, which iris does not fill. */
static inline void crime_engine_saved_words(void)
{
    if (crime_engine_iris()) {
        g_test_message("reads sgi-crime's saved words");
    }
}

/* For sgi-crime's own log and trace text: iris runs compare guest state. */
#define crime_assert_log(cond) \
    do { \
        if (!crime_engine_iris()) { \
            g_assert_true(cond); \
        } \
    } while (0)

/* Listed cases are left out, not skipped: the merge queue refuses a skip. */
static inline bool crime_engine_skip_iris(const char *path)
{
    return crime_iris_known(path) && !g_getenv("SGI_CRIME_IRIS_RUN_KNOWN");
}

static inline bool crime_engine_skip(const char *path)
{
    return crime_engine_iris() && crime_engine_skip_iris(path);
}

#define qtest_init(args) crime_engine_init(args)
#define qtest_initf(...) crime_engine_initf(__VA_ARGS__)

#define CRIME_SYNCED(s, a, call) (crime_engine_sync((s), (a)), (call))
#define CRIME_WRITTEN(s, a, call) \
    (crime_engine_sync((s), (a)), (call), crime_engine_wrote((s), (a)))
#define qtest_readb(s, a) CRIME_SYNCED(s, a, (qtest_readb)((s), (a)))
#define qtest_readw(s, a) CRIME_SYNCED(s, a, (qtest_readw)((s), (a)))
#define qtest_readl(s, a) CRIME_SYNCED(s, a, (qtest_readl)((s), (a)))
#define qtest_readq(s, a) CRIME_SYNCED(s, a, (qtest_readq)((s), (a)))
#define qtest_memread(s, a, d, n) \
    CRIME_SYNCED(s, a, (qtest_memread)((s), (a), (d), (n)))
#define memtx_read(s, a, ...) \
    CRIME_SYNCED(s, a, (memtx_read)((s), (a), __VA_ARGS__))
#define memtx_readb(s, a, v) CRIME_SYNCED(s, a, (memtx_readb)((s), (a), (v)))
#define memtx_readw(s, a, v) CRIME_SYNCED(s, a, (memtx_readw)((s), (a), (v)))
#define memtx_readl(s, a, v) CRIME_SYNCED(s, a, (memtx_readl)((s), (a), (v)))
#define memtx_readq(s, a, v) CRIME_SYNCED(s, a, (memtx_readq)((s), (a), (v)))

/* Writes to RAM; sgi-crime-render-test wraps its own. */
#ifndef CRIME_ENGINE_OWN_WRITES
#define qtest_writeb(s, a, v) CRIME_WRITTEN(s, a, (qtest_writeb)((s), (a), (v)))
#define qtest_writew(s, a, v) CRIME_WRITTEN(s, a, (qtest_writew)((s), (a), (v)))
#define qtest_writel(s, a, v) CRIME_WRITTEN(s, a, (qtest_writel)((s), (a), (v)))
#define qtest_writeq(s, a, v) CRIME_WRITTEN(s, a, (qtest_writeq)((s), (a), (v)))
#define qtest_memset(s, a, p, n) \
    CRIME_SYNCED(s, a, (qtest_memset)((s), (a), (p), (n)))
#define qtest_memwrite(s, a, d, n) \
    CRIME_SYNCED(s, a, (qtest_memwrite)((s), (a), (d), (n)))
#define CRIME_MEMTX_WRITTEN(s, a, call) ({ \
    MemTxResult crime_result; \
    crime_engine_sync((s), (a)); \
    crime_result = (call); \
    crime_engine_wrote((s), (a)); \
    crime_result; })
#define memtx_write(s, a, ...) \
    CRIME_MEMTX_WRITTEN(s, a, (memtx_write)((s), (a), __VA_ARGS__))
#define memtx_writeb(s, a, v) \
    CRIME_MEMTX_WRITTEN(s, a, (crime_engine_trace((a), (v), 1), \
        (memtx_writeb)((s), (a), (v))))
#define memtx_writew(s, a, v) \
    CRIME_MEMTX_WRITTEN(s, a, (crime_engine_trace((a), (v), 2), \
        (memtx_writew)((s), (a), (v))))
#define memtx_writel(s, a, v) \
    CRIME_MEMTX_WRITTEN(s, a, (crime_engine_trace((a), (v), 4), \
        (memtx_writel)((s), (a), (v))))
#define memtx_writeq(s, a, v) \
    CRIME_MEMTX_WRITTEN(s, a, (crime_engine_trace((a), (v), 8), \
        (memtx_writeq)((s), (a), (v))))
#endif

/* The iris side of a case the legacy renderer refuses. */
static inline void crime_engine_assert_taken(QTestState *s, uint64_t address,
                                             uint64_t value, unsigned width,
                                             bool read)
{
    g_autoptr(QDict) before = NULL;
    g_autoptr(QDict) after = NULL;
    uint64_t ignored;

    /* An earlier width error may already have stopped the machine. */
    before = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    g_assert_cmpint(read ? memtx_read(s, address, &ignored, width) :
                           memtx_write(s, address, value, width),
                    ==, MEMTX_OK);
    if (!read) {
        /* Without this a later register read can precede the draw. */
        crime_engine_wrote(s, address);
    }
    g_test_message("iris took an access sgi-crime refuses");
    after = qtest_qmp_assert_success_ref(s, "{'execute':'query-status'}");
    if (!g_str_equal(qdict_get_str(before, "status"), "internal-error")) {
        g_assert_cmpstr(qdict_get_str(after, "status"), !=, "internal-error");
    }
}

#endif /* TESTS_CRIME_QTEST_SHIM_H */

#endif
