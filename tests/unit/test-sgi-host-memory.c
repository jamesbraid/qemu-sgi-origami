/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The memory the big launch qtests need from their host, for the process
 * counts CI runs them at. The literals are MiB and launch sizes of the
 * Origin 3800 and its 62 GiB runner.
 */
#include "qemu/osdep.h"
#include "../qtest/sgi-test.h"

#define RUNNER_MIB 64222    /* MemTotal of a 62.7 GiB runner */

static void test_processes_follow_the_environment(void)
{
    g_unsetenv("QEMU_TEST_PROCESSES");
    g_assert_cmpuint(sgi_test_processes(), ==, 1);
    g_setenv("QEMU_TEST_PROCESSES", "4", true);
    g_assert_cmpuint(sgi_test_processes(), ==, 4);
    g_setenv("QEMU_TEST_PROCESSES", "0", true);
    g_assert_cmpuint(sgi_test_processes(), ==, 1);
    g_setenv("QEMU_TEST_PROCESSES", "many", true);
    g_assert_cmpuint(sgi_test_processes(), ==, 1);
    g_unsetenv("QEMU_TEST_PROCESSES");
}

/* One process still leaves room for a peer, as the guard always did. */
static void test_one_process_needs_a_peer(void)
{
    g_assert_cmpuint(sgi_launch_need_mib(128, 1), ==, 2 * 25600);
    g_assert_cmpuint(sgi_launch_need_mib(128, 2), ==, 2 * 25600);
    g_assert_cmpuint(sgi_launch_need_mib(37, 1), ==, 2 * (1024 + 192 * 37));
}

static void test_each_process_adds_a_launch(void)
{
    g_assert_cmpuint(sgi_launch_need_mib(128, 4), ==, 4 * 25600);
    g_assert_cmpuint(sgi_launch_need_mib(0, 4), ==, 4 * 1024);
}

/* The CI runner: one process holds 128 nodes, four hold up to 78. */
static void test_the_big_runner_holds_four_up_to_78_nodes(void)
{
    g_assert_cmpuint(sgi_launch_need_mib(128, 1), <=, RUNNER_MIB);
    g_assert_cmpuint(sgi_launch_need_mib(128, 4), >, RUNNER_MIB);
    g_assert_cmpuint(sgi_launch_need_mib(78, 4), <=, RUNNER_MIB);
    g_assert_cmpuint(sgi_launch_need_mib(79, 4), >, RUNNER_MIB);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi/host-memory/processes",
                    test_processes_follow_the_environment);
    g_test_add_func("/sgi/host-memory/one-process-needs-a-peer",
                    test_one_process_needs_a_peer);
    g_test_add_func("/sgi/host-memory/each-process-adds-a-launch",
                    test_each_process_adds_a_launch);
    g_test_add_func("/sgi/host-memory/big-runner",
                    test_the_big_runner_holds_four_up_to_78_nodes);
    return g_test_run();
}
