/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What a machine reset visits on the IA-64 machines, read from the log
 * backend's reset trace events.
 */
#ifndef SGI_IA64_RESET_WALK_H
#define SGI_IA64_RESET_WALK_H

#include "libqtest.h"

typedef struct ResetWalk {
    GPtrArray *enter;        /* object types the last reset entered, in order */
    unsigned cpu_resets;     /* cpu_reset() calls before it: the realizes */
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
    int last = -1;

    qts = qtest_initf("%s -trace enable=resettable_reset "
                      "-trace enable=resettable_phase_enter_exec "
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
    for (int i = 0; lines[i]; i++) {
        g_autofree char *obj = NULL;
        char *type = NULL;

        if (g_str_has_prefix(lines[i], "cpu_reset ")) {
            w->cpu_resets += i < last;
        } else if (i > last && reset_walk_parse(lines[i],
                       "resettable_phase_enter_exec ", &obj, &type)) {
            g_ptr_array_add(w->enter, type);
        }
    }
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

#endif
