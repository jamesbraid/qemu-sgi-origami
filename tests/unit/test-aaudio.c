/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include <sys/wait.h>

static void test_driver_available(void)
{
    const char *binary = g_getenv("QEMU_AUDIO_TEST_BINARY");
    g_autofree char *output = NULL;
    g_autofree char *errors = NULL;
    GError *error = NULL;
    int status;
    char arg_driver[] = "-audiodev";
    char arg_help[] = "help";
    char *argv[] = { (char *)binary, arg_driver, arg_help, NULL };

    g_assert_nonnull(binary);
    g_assert_true(g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL,
                               &output, &errors, &status, &error));
    g_assert_no_error(error);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, 0);
    g_assert_nonnull(strstr(output, "aaudio"));
}


static void test_host_mute(void)
{
    const char *binary = g_getenv("QEMU_AUDIO_TEST_BINARY");
    char *argv[] = { (char *)binary, (char *)"-machine", (char *)"none",
                     (char *)"-display", (char *)"none", (char *)"-nodefaults",
                     (char *)"-audiodev", (char *)"aaudio,id=hostaudio",
                     (char *)"-qmp", (char *)"stdio", NULL };
    const char requests[] =
        "{\"execute\":\"qmp_capabilities\"}\n"
        "{\"execute\":\"qom-get\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"muted\"}}\n"
        "{\"execute\":\"qom-set\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"muted\",\"value\":true}}\n"
        "{\"execute\":\"qom-get\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"muted\"}}\n"
        "{\"execute\":\"qom-set\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"muted\",\"value\":false}}\n"
        "{\"execute\":\"qom-get\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"muted\"}}\n"
        "{\"execute\":\"qom-get\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"output-state\"}}\n"
        "{\"execute\":\"qom-get\",\"arguments\":{\"path\":\"/audiodevs/hostaudio\",\"property\":\"last-error\"}}\n"
        "{\"execute\":\"quit\"}\n";
    GError *error = NULL;
    GString *output = g_string_new(NULL);
    GPid pid;
    int in, out, status;
    ssize_t n;
    char buf[512];
    size_t sent = 0;
    const char *first_false, *then_true;

    g_assert_nonnull(binary);
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL,
                                           G_SPAWN_DO_NOT_REAP_CHILD,
                                           NULL, NULL, &pid, &in, &out, NULL,
                                           &error));
    g_assert_no_error(error);
    while (sent < sizeof(requests) - 1) {
        n = write(in, requests + sent, sizeof(requests) - 1 - sent);
        g_assert_cmpint(n, >, 0);
        sent += n;
    }
    close(in);
    while ((n = read(out, buf, sizeof(buf))) > 0) {
        g_string_append_len(output, buf, n);
    }
    g_assert_cmpint(n, ==, 0);
    close(out);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, 0);
    g_assert_null(strstr(output->str, "\"error\""));
    first_false = strstr(output->str, "\"return\": false");
    g_assert_nonnull(first_false);
    then_true = strstr(first_false + 1, "\"return\": true");
    g_assert_nonnull(then_true);
    g_assert_nonnull(strstr(then_true + 1, "\"return\": false"));
    g_assert_nonnull(strstr(output->str, "\"return\": \"idle\""));
    g_assert_nonnull(strstr(output->str, "\"return\": \"\""));
    g_string_free(output, true);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/aaudio/driver-available", test_driver_available);
    g_test_add_func("/aaudio/host-mute", test_host_mute);
    return g_test_run();
}
