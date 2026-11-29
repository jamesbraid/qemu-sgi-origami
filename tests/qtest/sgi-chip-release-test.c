/*
 * A chip that embeds child devices takes them off its buses when it is
 * released. The fixture (tests/qtest/sgi-chip-release-fixture.c) releases
 * the chip during realize and fails it if the system bus kept a child; the
 * queries here then walk the lists a freed child or bus would still sit on,
 * and a migration walks every saved-state entry. Under a sanitizer build a
 * leftover is a use-after-free or a leak.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"

static void test_release(const void *chip)
{
    QTestState *qts = qtest_initf("-M none -display none "
                                  "-device sgi-chip-release-fixture,"
                                  "id=release,kind=%s",
                                  (const char *)chip);
    QDict *response = qtest_qmp(qts, "{'execute':'query-pci'}");

    g_assert_true(qdict_haskey(response, "return"));
    g_assert_true(qlist_empty(qdict_get_qlist(response, "return")));
    qobject_unref(response);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    qtest_quit(qts);
}

static void test_migrate_after_release(const void *chip)
{
    QTestState *qts = qtest_initf("-M none -display none "
                                  "-device sgi-chip-release-fixture,"
                                  "id=release,kind=%s",
                                  (const char *)chip);

    qtest_qmp_assert_success(qts, "{'execute':'migrate','arguments':"
                             "{'uri':'exec:cat >/dev/null'}}");
    for (;;) {
        QDict *reply = qtest_qmp_assert_success_ref(
            qts, "{'execute':'query-migrate'}");
        g_autofree char *status = g_strdup(qdict_get_str(reply, "status"));

        qobject_unref(reply);
        g_assert_cmpstr(status, !=, "failed");
        if (g_str_equal(status, "completed")) {
            break;
        }
        g_usleep(1000);
    }
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_data_func("sgi-chip-release/bedrock", "bedrock", test_release);
    qtest_add_data_func("sgi-chip-release/hub", "hub", test_release);
    qtest_add_data_func("sgi-chip-release/xbridge", "xbridge", test_release);
    qtest_add_data_func("sgi-chip-release/bedrock/migrate", "bedrock",
                        test_migrate_after_release);
    qtest_add_data_func("sgi-chip-release/hub/migrate", "hub",
                        test_migrate_after_release);
    qtest_add_data_func("sgi-chip-release/xbridge/migrate", "xbridge",
                        test_migrate_after_release);
    return g_test_run();
}
