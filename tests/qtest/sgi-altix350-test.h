/* SPDX-License-Identifier: BSD-3-Clause */
/* What the Altix 350 qtests share: the refusal log and startup-error check. */
#ifndef SGI_ALTIX350_TEST_H
#define SGI_ALTIX350_TEST_H

#include "libqtest.h"
#include "qobject/qdict.h"

static char *tmp_dir;
static char *unimp_log;
static unsigned unimp_serial;
static unsigned unimp_seen;

/* Each machine logs what it refuses to a file; assert_unmodelled() reads it. */
static inline void unimp_log_new(void)
{
    g_free(unimp_log);
    unimp_log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, unimp_serial++);
    unimp_seen = 0;
}

static inline void assert_running(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    QDict *status = qdict_get_qdict(reply, "return");

    g_assert_cmpstr(qdict_get_str(status, "status"), ==, "running");
    qobject_unref(reply);
}

static inline unsigned log_count(const char *needle)
{
    g_autofree char *contents = NULL;
    const char *p;
    unsigned n = 0;

    if (!g_file_get_contents(unimp_log, &contents, NULL, NULL)) {
        return 0;
    }
    for (p = contents; (p = strstr(p, needle)); p++) {
        n++;
    }
    return n;
}

static inline unsigned unimp_count(void)
{
    return log_count("unsupported");
}

/* A refused access is logged and the VM keeps running. */
static inline void assert_unmodelled(QTestState *qts)
{
    for (unsigned i = 0; i < 100 && unimp_count() <= unimp_seen; i++) {
        g_usleep(100000);
    }
    g_assert_cmpuint(unimp_count(), >, unimp_seen);
    unimp_seen = unimp_count();
    assert_running(qts);
}

/*
 * Expect a startup failure with this stderr text. A machine that starts
 * gets "quit" and exits 0, so a regression fails instead of hanging.
 */
static inline void expect_startup_error(const char *args, const char *text)
{
    g_autofree char *cmd = g_strdup_printf("%s -machine altix350 -display none "
                                           "-S -monitor stdio %s",
                                           getenv("QTEST_QEMU_BINARY"), args);
    static const char quit[] = "quit\n";
    g_auto(GStrv) argv = NULL;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL;
    g_autoptr(GString) err = g_string_new(NULL);
    char buf[512];
    GPid pid;
    int in_fd, err_fd, status;
    ssize_t n;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL, flags, NULL, NULL,
                                           &pid, &in_fd, NULL, &err_fd, NULL));
    /* A refused start exits first, so a short write is no failure. */
    signal(SIGPIPE, SIG_IGN);
    n = qemu_write_full(in_fd, quit, strlen(quit));
    g_assert_cmpint(n, <=, strlen(quit));
    close(in_fd);
    while ((n = read(err_fd, buf, sizeof(buf))) > 0) {
        g_string_append_len(err, buf, n);
    }
    close(err_fd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    if (!strstr(err->str, text)) {
        g_printerr("expected \"%s\", QEMU said: %s\n", text, err->str);
    }
    g_assert_nonnull(strstr(err->str, text));
}

#endif
