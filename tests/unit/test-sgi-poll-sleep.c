/* SPDX-License-Identifier: BSD-3-Clause */
/* Poll-sleep's detector without a machine; host time is supplied. */
#include "qemu/osdep.h"
#include "qemu/thread.h"
#include "exec/cpu-interrupt.h"
#include "hw/mips/sgi/sn-poll-sleep.h"

#define US 1000
#define MS 1000000
#define A 0x1000150
#define B 0x10000a0

static bool yes(void *opaque)
{
    return true;
}

static bool no(void *opaque)
{
    (*(unsigned int *)opaque)++;
    return false;
}

/* Reads of one value every 2 us up to @until_ns; the first sleep. */
static int64_t spin(SGIPollSleep *ps, int64_t *t, int64_t until_ns,
                    hwaddr addr, uint64_t value, bool counter)
{
    for (; *t <= until_ns; *t += 2 * US) {
        int64_t ns = sgi_poll_sleep_observe(ps, *t, addr, value, counter,
                                            yes, NULL);

        if (ns) {
            return ns;
        }
    }
    return 0;
}

static void test_unchanged_for_a_millisecond_sleeps(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0;

    g_assert_cmpint(spin(&ps, &t, MS - 2 * US, A, 7, false), ==, 0);
    g_assert_cmpint(spin(&ps, &t, 2 * MS, A, 7, false), ==, 50 * US);
    t += 50 * US;
    ps.slept_ns += 50 * US;
    /* Each sleep doubles the next, to a cap of 1 ms. */
    for (int64_t want = 100 * US; want <= MS; want *= 2) {
        g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, yes, NULL),
                        ==, want);
        t += want;
        ps.slept_ns += want;
    }
    g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, yes, NULL),
                    ==, MS);
}

static void test_a_value_that_changes_never_sleeps(void)
{
    SGIPollSleep ps = { };

    for (int64_t t = 0, v = 0; t < 20 * MS; t += 2 * US) {
        g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, v++, false, yes,
                                               NULL), ==, 0);
    }
}

static void test_a_change_restarts_the_run(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0;

    g_assert_cmpint(spin(&ps, &t, 2 * MS, A, 7, false), ==, 50 * US);
    /* The new value starts a new run. */
    t += 2 * US;
    g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 8, false, yes, NULL),
                    ==, 0);
    g_assert_cmpint(spin(&ps, &t, t + MS - 2 * US, A, 8, false), ==, 0);
    g_assert_cmpint(spin(&ps, &t, t + 2 * MS, A, 8, false), ==, 50 * US);
}

static void test_the_counter_matches_by_address_alone(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0;
    int64_t slept = 0;

    for (int64_t v = 0; t < 2 * MS && !slept; t += 2 * US) {
        slept = sgi_poll_sleep_observe(&ps, t, A, v++, true, yes, NULL);
    }
    g_assert_cmpint(slept, ==, 50 * US);
}

static void test_a_gap_in_the_reads_restarts_the_run(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0;

    g_assert_cmpint(spin(&ps, &t, 2 * MS, A, 7, false), ==, 50 * US);
    /* 500 us of other work between reads: not one poll any more. */
    t += 500 * US;
    g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, yes, NULL),
                    ==, 0);
    t += 2 * US;
    g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, yes, NULL),
                    ==, 0);
}

static void test_time_slept_is_not_a_gap(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0;

    g_assert_cmpint(spin(&ps, &t, 2 * MS, A, 7, false), ==, 50 * US);
    /* A 1 ms sleep between reads does not count as a gap. */
    t += MS;
    ps.slept_ns += MS;
    g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, yes, NULL),
                    ==, 100 * US);
}

static void test_a_refusal_restarts_the_run(void)
{
    SGIPollSleep ps = { };
    unsigned int asked = 0;
    int64_t t = 0;

    for (; t < 10 * MS; t += 2 * US) {
        g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, no,
                                               &asked), ==, 0);
    }
    /* Asked once a millisecond, not on every read. */
    g_assert_cmpuint(asked, >=, 8);
    g_assert_cmpuint(asked, <=, 10);
}

static void test_a_store_ends_the_run(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0;

    g_assert_cmpint(spin(&ps, &t, 2 * MS, A, 7, false), ==, 50 * US);
    sgi_poll_sleep_break(&ps);
    g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, yes, NULL),
                    ==, 0);
}

static void test_two_registers_in_one_loop_both_sleep(void)
{
    SGIPollSleep ps = { };
    int64_t slept_a = 0, slept_b = 0;

    for (int64_t t = 0; t < 3 * MS; t += 4 * US) {
        int64_t ns;

        ns = sgi_poll_sleep_observe(&ps, t, B, 3, false, yes, NULL);
        slept_a = slept_a ? slept_a : ns;
        ns = sgi_poll_sleep_observe(&ps, t + 2 * US, A, 7, false, yes, NULL);
        slept_b = slept_b ? slept_b : ns;
    }
    g_assert_cmpint(slept_a, ==, 50 * US);
    g_assert_cmpint(slept_b, ==, 50 * US);
}

static void test_a_counter_loop_with_work_in_it_is_left_alone(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0, v = 0;

    /* 20 us of work per counter read, 1 ms of host time per 50 reads. */
    for (; t < 20 * MS; t += 20 * US) {
        g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, v++, true, yes,
                                               NULL), ==, 0);
    }
}

static void test_a_delay_loop_still_sleeps(void)
{
    SGIPollSleep ps = { };
    int64_t t = 0, v = 0, slept = 0;

    /* A counter read every 3 us, as a PROM delay routine makes them. */
    for (; t < 2 * MS && !slept; t += 3 * US) {
        slept = sgi_poll_sleep_observe(&ps, t, A, v++, true, yes, NULL);
    }
    g_assert_cmpint(slept, ==, 50 * US);
}

static void test_a_cut_short_sleep_restarts_the_run(void)
{
    SGIPollSleep ps = { };
    unsigned int asked = 0;
    int64_t t = 0;

    g_assert_cmpint(spin(&ps, &t, 2 * MS, A, 7, false), ==, 50 * US);
    sgi_poll_sleep_restart(&ps, t);
    for (int64_t end = t + MS - 2 * US; t < end; t += 2 * US) {
        g_assert_cmpint(sgi_poll_sleep_observe(&ps, t, A, 7, false, no,
                                               &asked), ==, 0);
    }
    g_assert_cmpuint(asked, ==, 0);
}

static CPUState *fake_cpu(void)
{
    return g_malloc0(sizeof(CPUState));
}

static bool no_line(CPUState *cs)
{
    return false;
}

static bool a_line(CPUState *cs)
{
    return true;
}

static QemuEvent wait_entered;

static bool no_line_and_signal(CPUState *cs)
{
    qemu_event_set(&wait_entered);
    return false;
}

typedef struct Later {
    CPUState *cs;
    unsigned int what;
} Later;

/* Wait until sgi_poll_sleep_wait has recorded start, then fire 30 ms in. */
static void *request_later(void *opaque)
{
    Later *l = opaque;

    qemu_event_wait(&wait_entered);
    g_usleep(30 * 1000);
    if (l->what == 0) {
        qatomic_set(&l->cs->exit_request, true);
    } else {
        qatomic_or(&l->cs->interrupt_request, CPU_INTERRUPT_HALT);
    }
    return NULL;
}

static void test_a_request_during_the_sleep_ends_it(gconstpointer data)
{
    SGIPollSleep ps = { };
    CPUState *cs = fake_cpu();
    Later l = { cs, GPOINTER_TO_UINT(data) };
    QemuThread thread;
    int64_t slept;

    qemu_event_init(&wait_entered, false);
    qemu_thread_create(&thread, "later", request_later, &l,
                       QEMU_THREAD_JOINABLE);
    slept = sgi_poll_sleep_wait(&ps, cs, no_line_and_signal, 2000 * MS);
    qemu_thread_join(&thread);
    qemu_event_destroy(&wait_entered);
    g_assert_cmpint(slept, >=, 30 * MS);
    g_assert_cmpint(slept, <, 1000 * MS);
    g_assert_cmpint(ps.slept_ns, ==, slept);
    g_free(cs);
}

static void test_a_pending_line_or_request_stops_the_sleep_at_once(void)
{
    SGIPollSleep ps = { };
    CPUState *cs = fake_cpu();

    g_assert_cmpint(sgi_poll_sleep_wait(&ps, cs, a_line, 1000 * MS), ==, 0);
    qatomic_set(&cs->exit_request, true);
    g_assert_cmpint(sgi_poll_sleep_wait(&ps, cs, no_line, 1000 * MS), ==, 0);
    qatomic_set(&cs->exit_request, false);
    qatomic_or(&cs->interrupt_request, CPU_INTERRUPT_HALT);
    g_assert_cmpint(sgi_poll_sleep_wait(&ps, cs, no_line, 1000 * MS), ==, 0);
    /* A hard-interrupt flag alone is not a reason to stop. */
    qatomic_set(&cs->interrupt_request, CPU_INTERRUPT_HARD);
    g_assert_cmpint(sgi_poll_sleep_wait(&ps, cs, no_line, 200 * US), >=,
                    200 * US);
    g_free(cs);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi-poll-sleep/unchanged-for-a-millisecond-sleeps",
                    test_unchanged_for_a_millisecond_sleeps);
    g_test_add_func("/sgi-poll-sleep/changing-value-never-sleeps",
                    test_a_value_that_changes_never_sleeps);
    g_test_add_func("/sgi-poll-sleep/change-restarts-the-run",
                    test_a_change_restarts_the_run);
    g_test_add_func("/sgi-poll-sleep/counter-matches-by-address",
                    test_the_counter_matches_by_address_alone);
    g_test_add_func("/sgi-poll-sleep/gap-restarts-the-run",
                    test_a_gap_in_the_reads_restarts_the_run);
    g_test_add_func("/sgi-poll-sleep/time-slept-is-not-a-gap",
                    test_time_slept_is_not_a_gap);
    g_test_add_func("/sgi-poll-sleep/refusal-restarts-the-run",
                    test_a_refusal_restarts_the_run);
    g_test_add_func("/sgi-poll-sleep/store-ends-the-run",
                    test_a_store_ends_the_run);
    g_test_add_func("/sgi-poll-sleep/two-registers-both-sleep",
                    test_two_registers_in_one_loop_both_sleep);
    g_test_add_func("/sgi-poll-sleep/counter-loop-with-work-is-left-alone",
                    test_a_counter_loop_with_work_in_it_is_left_alone);
    g_test_add_func("/sgi-poll-sleep/delay-loop-still-sleeps",
                    test_a_delay_loop_still_sleeps);
    g_test_add_func("/sgi-poll-sleep/cut-short-sleep-restarts-the-run",
                    test_a_cut_short_sleep_restarts_the_run);
    g_test_add_data_func("/sgi-poll-sleep/exit-request-ends-the-sleep",
                         GUINT_TO_POINTER(0),
                         test_a_request_during_the_sleep_ends_it);
    g_test_add_data_func("/sgi-poll-sleep/queued-interrupt-ends-the-sleep",
                         GUINT_TO_POINTER(1),
                         test_a_request_during_the_sleep_ends_it);
    g_test_add_func("/sgi-poll-sleep/pending-line-or-request-stops-it",
                    test_a_pending_line_or_request_stops_the_sleep_at_once);
    return g_test_run();
}
