/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Huge pages on the TCG code buffer can stall a vCPU in compaction.
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#ifdef CONFIG_LINUX
static void test_code_buffer_has_no_huge_page_advice(void)
{
    g_autofree char *path = NULL;
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    QTestState *s;
    bool jit = false;
    int seen = 0;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("no TCG");
        return;
    }
    /* split-wx names both views "tcg-jit", so each can be found and checked */
    s = qtest_init("-machine none -accel tcg,split-wx=on -S");
    path = g_strdup_printf("/proc/%d/smaps", (int)qtest_pid(s));
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        unsigned long long lo, hi;

        if (sscanf(lines[i], "%llx-%llx ", &lo, &hi) == 2) {
            jit = strstr(lines[i], "tcg-jit") != NULL;
        } else if (jit && g_str_has_prefix(lines[i], "VmFlags:")) {
            g_autofree char *flags = g_strdup_printf("%s ", lines[i] + 8);

            g_assert_nonnull(strstr(flags, " nh "));
            g_assert_null(strstr(flags, " hg "));
            seen++;
        }
    }
    g_assert_cmpint(seen, >=, 2);
    qtest_quit(s);
}
#endif

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
#ifdef CONFIG_LINUX
    qtest_add_func("/tcg/code-buffer-has-no-huge-page-advice",
                   test_code_buffer_has_no_huge_page_advice);
#endif
    return g_test_run();
}
