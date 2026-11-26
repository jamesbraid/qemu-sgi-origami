/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What a machine reset visits on the IA-64 machines, read from the log
 * backend's reset trace events.
 */
#ifndef SGI_IA64_RESET_WALK_H
#define SGI_IA64_RESET_WALK_H

#include "libqtest.h"
#include "qemu/bswap.h"

typedef struct ResetWalk {
    GPtrArray *enter;        /* object types the last reset entered, in order */
    unsigned cpu_resets;     /* cpu_reset() calls before it: the realizes */
    unsigned cpu_holds;      /* processors the last reset's hold phase ran */
    unsigned cpu_held;       /* how many of those are distinct objects */
} ResetWalk;

/* "<event> obj=0x1234(type) ..." gives "0x1234" and "type". */
static inline bool reset_walk_parse(const char *line, const char *event,
                                    char **obj, char **type)
{
    const char *at = strstr(line, "obj=");
    const char *open = at ? strchr(at, '(') : NULL;

    if (!g_str_has_prefix(line, event) || !open) {
        return false;
    }
    *obj = g_strndup(at + 4, open - at - 4);
    *type = g_strndup(open + 1, strchr(open, ')') - open - 1);
    return true;
}

/* Starts @args, resets it once and reads back what that reset entered. */
static inline void reset_walk_run(const char *args, ResetWalk *w)
{
    g_autofree char *dir = g_dir_make_tmp("reset-walk-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "trace.log", NULL);
    g_autofree char *trace = NULL;
    g_autofree char *root = NULL;
    g_auto(GStrv) lines = NULL;
    QTestState *qts;
    g_autoptr(GHashTable) held = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                       g_free, NULL);
    int last = -1;

    qts = qtest_initf("%s -trace enable=resettable_reset "
                      "-trace enable=resettable_phase_enter_exec "
                      "-trace enable=resettable_phase_hold_exec "
                      "-trace enable=cpu_reset,file=%s", args, path);
    qtest_system_reset(qts);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &trace, NULL, NULL));
    lines = g_strsplit(trace, "\n", -1);
    /* The root container is the last object a reset enters. */
    for (unsigned i = 0; lines[i]; i++) {
        g_autofree char *obj = NULL;
        g_autofree char *type = NULL;

        if (reset_walk_parse(lines[i], "resettable_phase_enter_exec ", &obj,
                             &type) && !strcmp(type, "resettable-container")) {
            g_free(root);
            root = g_steal_pointer(&obj);
        }
    }
    g_assert_nonnull(root);
    for (int i = 0; lines[i]; i++) {
        g_autofree char *needle = g_strdup_printf("obj=%s ", root);

        if (g_str_has_prefix(lines[i], "resettable_reset ") &&
            strstr(lines[i], needle)) {
            last = i;
        }
    }
    g_assert_cmpint(last, >=, 0);
    w->enter = g_ptr_array_new_with_free_func(g_free);
    w->cpu_resets = 0;
    w->cpu_holds = 0;
    for (int i = 0; lines[i]; i++) {
        g_autofree char *obj = NULL;
        char *type = NULL;

        if (g_str_has_prefix(lines[i], "cpu_reset ")) {
            w->cpu_resets += i < last;
        } else if (i > last && reset_walk_parse(lines[i],
                       "resettable_phase_enter_exec ", &obj, &type)) {
            g_ptr_array_add(w->enter, type);
        } else if (i > last && reset_walk_parse(lines[i],
                       "resettable_phase_hold_exec ", &obj, &type)) {
            if (g_pattern_match_simple("*-ia64-cpu", type)) {
                w->cpu_holds++;
                g_hash_table_add(held, g_steal_pointer(&obj));
            }
            g_free(type);
        }
    }
    w->cpu_held = g_hash_table_size(held);
    g_unlink(path);
    g_rmdir(dir);
}

/* How many of @list match @pattern, a glob. */
static inline unsigned reset_walk_count(GPtrArray *list, const char *pattern)
{
    unsigned n = 0;

    for (unsigned i = 0; i < list->len; i++) {
        n += g_pattern_match_simple(pattern, g_ptr_array_index(list, i));
    }
    return n;
}

/* Where the @nth match of @pattern sits in @list; fails the test if absent. */
static inline unsigned reset_walk_at(GPtrArray *list, const char *pattern,
                                     unsigned nth)
{
    for (unsigned i = 0; i < list->len; i++) {
        if (g_pattern_match_simple(pattern, g_ptr_array_index(list, i)) &&
            !nth--) {
            return i;
        }
    }
    g_test_message("no %s in the reset walk", pattern);
    g_assert_not_reached();
}

/* A processor's cr.iva, from the all-processor register dump. */
static inline uint64_t reset_walk_iva(QTestState *qts, unsigned cpu)
{
    g_autofree char *regs = qtest_hmp(qts, "info registers -a");
    g_autofree char *tag = g_strdup_printf("CPU#%u", cpu);
    const char *line = strstr(regs, tag);

    g_assert_nonnull(line);
    line = strstr(line, "IVA: ");
    g_assert_nonnull(line);
    return g_ascii_strtoull(line + strlen("IVA: "), NULL, 16);
}

#define RESET_WALK_IVA 0x8000
#define RESET_WALK_NOP (UINT64_C(1) << 27)

static inline void reset_walk_bundle(uint8_t *at, unsigned template,
                                     uint64_t a, uint64_t b, uint64_t c)
{
    stq_le_p(at, template | (a << 5) | (b << 46));
    stq_le_p(at + 8, (b >> 18) | (c << 23));
}

/* The program every processor runs from its reset vector: set cr.iva, spin. */
static inline void reset_walk_program(uint8_t prog[48])
{
    const uint64_t v = RESET_WALK_IVA;
    /* addl r5 = RESET_WALK_IVA, r0 ; mov cr.iva = r5 ; br.cond self */
    const uint64_t addl = (UINT64_C(9) << 37) | (((v >> 7) & 0x1ff) << 27) |
                          ((v & 0x7f) << 13) | (5 << 6);
    const uint64_t to_cr = (UINT64_C(1) << 37) | (UINT64_C(0x2c) << 27) |
                           (2 << 20) | (5 << 13);

    reset_walk_bundle(prog, 1, addl, RESET_WALK_NOP, RESET_WALK_NOP);
    reset_walk_bundle(prog + 16, 1, to_cr, RESET_WALK_NOP, RESET_WALK_NOP);
    reset_walk_bundle(prog + 32, 0x11, RESET_WALK_NOP, RESET_WALK_NOP,
                      UINT64_C(4) << 37);
}

/* Needs the program in flash: a loader device resets its CPU by itself. */
static inline void reset_walk_state_check(const char *args, unsigned cpus)
{
    QTestState *qts = qtest_initf("%s -accel tcg -S", args);
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    bool all;

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    for (;;) {
        all = true;
        for (unsigned i = 0; i < cpus; i++) {
            all &= reset_walk_iva(qts, i) == RESET_WALK_IVA;
        }
        if (all || g_get_monotonic_time() > deadline) {
            break;
        }
        g_usleep(1000);
    }
    g_assert_true(all);
    qtest_qmp_assert_success(qts, "{'execute': 'stop'}");
    qtest_system_reset(qts);
    for (unsigned i = 0; i < cpus; i++) {
        g_assert_cmphex(reset_walk_iva(qts, i), ==, 0);
    }
    qtest_quit(qts);
}

#endif
