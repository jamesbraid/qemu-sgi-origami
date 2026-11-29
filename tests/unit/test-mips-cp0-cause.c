/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * cp0_cause_word_update() under two writers: a device thread toggling an IP
 * bit and a CPU thread toggling BD, CE and a software interrupt bit. A plain
 * read-modify-write loses one side's bits; the update must not.
 */

#include "qemu/osdep.h"
#include "qemu/thread.h"
#include "target/mips/cp0-cause.h"

#define IP7     (1U << 15)
#define SOFT_IP (1U << 8)
#define BD_CE   ((1U << 31) | (3U << 28))
#define LOOPS   2000000

static int32_t cause;
static unsigned lost;

typedef struct {
    uint32_t bits;
} Writer;

static void *writer_run(void *opaque)
{
    Writer *w = opaque;
    unsigned seen_lost = 0;

    for (int i = 0; i < LOOPS; i++) {
        cp0_cause_word_update(&cause, 0, w->bits);
        if ((qatomic_read(&cause) & w->bits) != w->bits) {
            seen_lost++;
        }
        cp0_cause_word_update(&cause, w->bits, 0);
        if (qatomic_read(&cause) & w->bits) {
            seen_lost++;
        }
    }
    qatomic_add(&lost, seen_lost);
    return NULL;
}

static void test_two_writers(void)
{
    Writer dev = { .bits = IP7 };
    Writer cpu = { .bits = BD_CE | SOFT_IP };
    QemuThread t_dev, t_cpu;

    cause = 0;
    lost = 0;
    qemu_thread_create(&t_dev, "cause-dev", writer_run, &dev,
                       QEMU_THREAD_JOINABLE);
    qemu_thread_create(&t_cpu, "cause-cpu", writer_run, &cpu,
                       QEMU_THREAD_JOINABLE);
    qemu_thread_join(&t_dev);
    qemu_thread_join(&t_cpu);

    g_assert_cmpuint(lost, ==, 0);
    g_assert_cmphex((uint32_t)cause, ==, 0);
}

static void test_clear_then_set(void)
{
    int32_t word = 0x4001;

    g_assert_cmphex(cp0_cause_word_update(&word, 0x1, 0x2), ==, 0x4001);
    g_assert_cmphex((uint32_t)word, ==, 0x4002);
    /* A bit named in both is cleared first, so it ends set. */
    g_assert_cmphex(cp0_cause_word_update(&word, 0x2, 0x2), ==, 0x4002);
    g_assert_cmphex((uint32_t)word, ==, 0x4002);
    /* The sign bit survives the int32_t word. */
    cp0_cause_word_update(&word, 0, 1U << 31);
    g_assert_cmphex((uint32_t)word, ==, 0x80004002);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/mips/cp0-cause/clear-then-set", test_clear_then_set);
    g_test_add_func("/mips/cp0-cause/two-writers", test_two_writers);
    return g_test_run();
}
