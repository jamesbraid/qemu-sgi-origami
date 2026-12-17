/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Isolated Bedrock composition and processor interrupts; empty-machine
 * R10000 supplies an address space only and executes no code.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "sgi-launch.h"

#define BEDROCK_PATH "/machine/peripheral/bedrock"
#define BASE 0x10000000ULL
#define PI(n, reg) (BASE + (n) * 0x200000ULL + (reg))
#define LB(reg) (BASE + 0x600000ULL + (reg))
#define NI(reg) (BASE + 0x680000ULL + (reg))
#define XB(reg) (BASE + 0x700000ULL + (reg))
#define PI0_PATH BEDROCK_PATH "/pi0"
#define MACHINE "-M none -cpu R10000 -m 256M " \
                "-object memory-backend-ram,id=bedrock-dma,size=2M " \
                "-device sgi-bedrock,id=bedrock,processor-count=%u," \
                "dma-memory=/objects/bedrock-dma/bedrock-dma[0] -S"

#define CPU_PROTECT 0x00
#define CPU_OVERRIDE 0x08
#define IO_PROTECT 0x10
#define REGION_PRESENT 0x18
#define CPU_NUMBER 0x20
#define CACHED_ALIAS 0x28
#define RQ_TIMEOUT_MAX 0x30
#define RQ_TIMEOUT_SCALE 0x38
#define CPU_PRESENT_A 0x40
#define CPU_PRESENT_B 0x48
#define CPU_ENABLE_A 0x50
#define CPU_ENABLE_B 0x58
#define NMI_A 0x70
#define NMI_B 0x78
#define PENDING_MODIFY 0x90
#define PENDING_0 0x98
#define PENDING_1 0xa0
#define MASK_0_A 0xa8
#define MASK_1_A 0xb0
#define MASK_0_B 0xb8
#define MASK_1_B 0xc0
#define CC_PEND_SET_A 0xc8
#define CC_PEND_SET_B 0xd0
#define CC_PEND_CLR_A 0xd8
#define CC_PEND_CLR_B 0xe0
#define CC_PEND_MASK 0xe8
#define REMAP 0xf0
#define RT_COMPARE_A 0x108
#define RT_COMPARE_B 0x110
#define PROFILE_COMPARE 0x118
#define RT_PENDING_A 0x120
#define RT_PENDING_B 0x128
#define PROFILE_PENDING_A 0x130
#define PROFILE_PENDING_B 0x138
#define RT_ENABLE_A 0x140
#define RT_ENABLE_B 0x148
#define PROFILE_ENABLE_A 0x150
#define PROFILE_ENABLE_B 0x158
#define PENDING_ALIAS 0x180
#define ERROR_PENDING_WRITE 0x3f8
#define ERROR_PENDING 0x400
#define ERROR_MASK_A 0x408
#define ERROR_MASK_B 0x410
#define ERROR_STACK_A 0x418
#define ERROR_STACK_B 0x420
#define ERROR_STACK_SIZE 0x428
#define ERROR_STATUS_0_A 0x430
#define ERROR_STATUS_0_A_CLEAR 0x438
#define ERROR_STATUS_1_A 0x440
#define ERROR_STATUS_1_A_CLEAR 0x448
#define ERROR_STATUS_0_B 0x450
#define ERROR_STATUS_0_B_CLEAR 0x458
#define ERROR_STATUS_1_B 0x460
#define ERROR_STATUS_1_B_CLEAR 0x468
#define ERR_CHECK_ENABLE 0x490
#define NACK_COUNT_A 0x4a8
#define NACK_COUNT_B 0x4b0
#define NACK_COMPARE 0x4b8
#define SPOOL_MASK 0x4c0
#define SPURIOUS_HEADER_0 0x4c8
#define SPURIOUS_HEADER_1 0x4d0
#define RT_COUNTER 0x30100
#define RTC_LOCAL 0x4200
#define SOFT_RESET 0x4018
#define PERF_CNTL_A 0x40200
#define PERF_CNTR0_A 0x40208
#define PERF_CNTR1_A 0x40210
#define PERF_CNTL_B 0x50200
#define PERF_CNTR0_B 0x50208
#define PERF_CNTR1_B 0x50210
#define RT_MASK ((1ULL << 55) - 1)
/* A tick is (maximum count + 1) * 10 ns: 100 at reset, 79 once programmed. */
#define RT_TICK_NS 1010
#define RT_TICK_PROM_NS 800
#define GFX_CREDIT(slot) (0x308 + 0x28 * (slot))
#define GFX_BIAS(slot) (0x310 + 0x28 * (slot))
#define GFX_INT_COUNT(slot) (0x318 + 0x28 * (slot))
#define GFX_INT_COMPARE(slot) (0x320 + 0x28 * (slot))

static QTestState *start_processors(unsigned count, const char *extra)
{
    QTestState *s = qtest_initf(MACHINE " %s", count, extra);

    qtest_sysbus_mmio_map(s, BEDROCK_PATH, 0, BASE);
    return s;
}

static QTestState *start(const char *extra)
{
    return start_processors(1, extra);
}

static QTestState *start_clock(const char *extra)
{
    QTestState *s = start(extra);

    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    return s;
}

static void ensure_clock_running(QTestState *s)
{
    g_autoptr(QDict) response =
        qtest_qmp(s, "{'execute':'query-status'}");
    QDict *status = qdict_get_qdict(response, "return");

    if (!qdict_get_bool(status, "running")) {
        qtest_qmp_assert_success(s, "{'execute':'cont'}");
    }
}

static void test_identity_storage_and_width(void)
{
    QTestState *s = start("");
    const uint8_t bytes[8] = { 0x01, 0x23, 0x45, 0x67,
                               0x89, 0xab, 0xcd, 0xef };
    uint8_t actual[8];

    /*
     * A qtest access has no issuing processor; the model takes it as slot A,
     * so bit 0 reads 0 and bit 1 carries the interface.
     */
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_NUMBER)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, CPU_NUMBER)), ==, 2);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PRESENT_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PRESENT_B)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, CPU_PRESENT_A)), ==, 0);

    qtest_writeq(s, PI(0, REGION_PRESENT), 0x55aa55aa55aa55aaULL);
    qtest_writeq(s, PI(0, CACHED_ALIAS), UINT64_MAX);
    qtest_writeq(s, PI(0, CPU_ENABLE_A), UINT64_MAX);
    qtest_writeq(s, PI(0, CPU_ENABLE_B), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, REGION_PRESENT)), ==,
                    0x55aa55aa55aa55aaULL);
    g_assert_cmphex(qtest_readq(s, PI(0, CACHED_ALIAS)), ==, 0xf);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_ENABLE_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_ENABLE_B)), ==, 1);

    qtest_memwrite(s, PI(0, CPU_PROTECT), bytes, sizeof(bytes));
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PROTECT)), ==,
                    0x0123456789abcdefULL);
    qtest_memread(s, PI(0, CPU_PROTECT), actual, sizeof(actual));
    g_assert_cmpmem(actual, sizeof(actual), bytes, sizeof(bytes));
    qtest_writeb(s, PI(0, CPU_PROTECT) + 7, 0);
    qtest_writew(s, PI(0, CPU_PROTECT) + 6, 0);
    qtest_writel(s, PI(0, CPU_PROTECT) + 4, 0);
    qtest_writeq(s, PI(0, CPU_PROTECT) + 1, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PROTECT)), ==,
                    0x0123456789abcdefULL);

    qtest_writeq(s, PI(0, CPU_PROTECT), 0);
    qtest_writeq(s, PI(0, CPU_OVERRIDE), 0x1234);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PROTECT)), ==, 0);
    qtest_writeq(s, PI(0, CPU_OVERRIDE), 0x53474972756c6573ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PROTECT)), ==, 1);
    qtest_writeq(s, PI(0, IO_PROTECT), 0x55aa55aa55aa55aaULL);
    g_assert_cmphex(qtest_readq(s, PI(0, IO_PROTECT)), ==,
                    0x55aa55aa55aa55aaULL);
    qtest_quit(s);
}

/*
 * Presence follows the configured count, filling interface 0 before interface
 * 1. A second pair's interface depends on board wiring; this population
 * order is model policy until the machine defines it.
 */
static void test_processor_presence(void)
{
    for (unsigned count = 1; count <= 4; count++) {
        QTestState *s = start_processors(count, "");

        g_assert_cmphex(qtest_readq(s, PI(0, CPU_PRESENT_A)), ==, count >= 1);
        g_assert_cmphex(qtest_readq(s, PI(0, CPU_PRESENT_B)), ==, count >= 2);
        g_assert_cmphex(qtest_readq(s, PI(1, CPU_PRESENT_A)), ==, count >= 3);
        g_assert_cmphex(qtest_readq(s, PI(1, CPU_PRESENT_B)), ==, count >= 4);
        qtest_quit(s);
    }
}

static void test_sparse_processor_presence(void)
{
    QTestState *s = start_processors(2,
        "-global sgi-bedrock.processor-mask=5");

    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PRESENT_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PRESENT_B)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, CPU_PRESENT_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(1, CPU_PRESENT_B)), ==, 0);
    qtest_quit(s);
}

static void test_invalid_processor_masks(void)
{
    const char *const too_few[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000",
        "-device", "sgi-bedrock,processor-count=2,processor-mask=1",
        "-display", "none", "-accel", "qtest", NULL,
    };
    const char *const outside_slots[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000",
        "-device", "sgi-bedrock,processor-count=2,processor-mask=17",
        "-display", "none", "-accel", "qtest", NULL,
    };
    const char *const *cases[] = { too_few, outside_slots };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *error_output = NULL;
        int wait_status = 0;

        g_assert_true(sgi_spawn_refused((char **)cases[i], 0, NULL,
                                        &error_output, &wait_status, NULL));
        g_assert_false(g_spawn_check_exit_status(wait_status, NULL));
        g_assert_nonnull(strstr(error_output,
            "Bedrock processor mask must select exactly 2 of four slots"));
    }
}

static void test_initial_enable_rejects_empty_slot(void)
{
    const char *const args[] = {
        qtest_qemu_binary(NULL), "-M", "none", "-cpu", "R10000",
        "-object", "memory-backend-ram,id=bedrock-dma,size=2M",
        "-device", "sgi-bedrock,processor-count=2,processor-mask=5,"
                   "cpu-enable-initial-mask=2,"
                   "dma-memory=/objects/bedrock-dma/bedrock-dma[0]",
        "-display", "none", "-accel", "qtest",
        "-S", "-qmp", "stdio", NULL,
    };

    assert_launch_rejected(args,
        "Bedrock initial CPU enable mask selects an empty slot");
}

static void test_sparse_irq_and_nmi_slots(void)
{
    QTestState *s = start_processors(2,
        "-global sgi-bedrock.processor-mask=5");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    qtest_writeq(s, PI(1, PENDING_MODIFY), 0x107);
    qtest_writeq(s, PI(1, MASK_0_A), 1ULL << 7);
    g_assert_true(qtest_get_irq(s, 10));
    g_assert_false(qtest_get_irq(s, 5));
    qtest_writeq(s, PI(1, MASK_0_A), 0);
    g_assert_false(qtest_get_irq(s, 10));
    qtest_quit(s);

    s = start_processors(2, "-global sgi-bedrock.processor-mask=5");
    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "nmi");
    qtest_set_irq_in(s, BEDROCK_PATH, "pi-nmi", 2, 1);
    g_assert_true(qtest_get_irq(s, 2));
    g_assert_false(qtest_get_irq(s, 1));
    qtest_set_irq_in(s, BEDROCK_PATH, "pi-nmi", 2, 0);
    g_assert_false(qtest_get_irq(s, 2));
    qtest_quit(s);
}

/*
 * Losing main power lowers every line into the processors, and nothing
 * raises one while the Bedrock is off: a line left high would keep an off
 * node's processor interrupted, or reach a live peer's view. The pending
 * state is kept, so power returning re-raises exactly what is still
 * pending and unmasked. An NMI request arriving while off is dropped.
 */
static void test_main_power_lowers_the_lines(void)
{
    QTestState *s = start("");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x107);
    qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 7);
    g_assert_true(qtest_get_irq(s, 0));

    qtest_set_irq_in(s, BEDROCK_PATH, "main-power", 0, 0);
    g_assert_false(qtest_get_irq(s, 0));
    /* A second source arriving while off stays down. */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x105);
    qtest_writeq(s, PI(0, MASK_0_A), (1ULL << 7) | (1ULL << 5));
    g_assert_false(qtest_get_irq(s, 0));

    qtest_set_irq_in(s, BEDROCK_PATH, "main-power", 0, 1);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_writeq(s, PI(0, PENDING_MODIFY), 7);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 5);
    g_assert_false(qtest_get_irq(s, 0));
    qtest_quit(s);

    s = start("");
    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "nmi");
    qtest_set_irq_in(s, BEDROCK_PATH, "main-power", 0, 0);
    qtest_set_irq_in(s, BEDROCK_PATH, "pi-nmi", 0, 1);
    qtest_set_irq_in(s, BEDROCK_PATH, "pi-nmi", 0, 0);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 0);
    qtest_set_irq_in(s, BEDROCK_PATH, "main-power", 0, 1);
    qtest_set_irq_in(s, BEDROCK_PATH, "pi-nmi", 0, 1);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_quit(s);
}

/* How many lines of the trace file at @path mention @event. */
static unsigned int trace_count(const char *path, const char *event)
{
    g_autofree char *text = NULL;
    unsigned int n = 0;

    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    for (const char *at = text; (at = strstr(at, event)); at++) {
        n++;
    }
    return n;
}

/*
 * A processor raises its interrupt flag for every drive of one line while
 * another is pending and masked, a lower of a line already low included, so
 * only changes and raises reach it.
 */
static void test_redundant_lowers_are_not_driven(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *path = NULL;
    g_autofree char *quoted = NULL;
    QTestState *s;
    int fd = g_file_open_tmp("sn1-bedrock-pi-XXXXXX", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);
    quoted = g_shell_quote(path);
    s = qtest_initf(MACHINE " -trace enable=sgi_bedrock_irq_drive -D %s", 1,
                    quoted);
    qtest_sysbus_mmio_map(s, BEDROCK_PATH, 0, BASE);

    /* Every write recomputes the lines; none is high, so none is driven. */
    for (unsigned i = 0; i < 4; i++) {
        qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 7);
    }
    g_assert_cmpuint(trace_count(path, "sgi_bedrock_irq_drive"), ==, 0);

    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x107);
    g_assert_cmpuint(trace_count(path, "processor line 0 driven 1"), ==, 1);
    /* A raise of a high line still reaches the processor. */
    qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 7);
    g_assert_cmpuint(trace_count(path, "processor line 0 driven 1"), ==, 2);

    qtest_writeq(s, PI(0, PENDING_MODIFY), 7);
    g_assert_cmpuint(trace_count(path, "processor line 0 driven 0"), ==, 1);
    qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 7);
    g_assert_cmpuint(trace_count(path, "sgi_bedrock_irq_drive"), ==, 3);
    qtest_quit(s);
    g_assert_cmpint(unlink(path), ==, 0);
}

static void test_pending_modify_and_reflection(void)
{
    QTestState *s = start("");

    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x107);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 1ULL << 7);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x007);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);
    qtest_writeq(s, PI(0, PENDING_ALIAS), 0x14a);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 10);
    qtest_writeq(s, PI(0, PENDING_ALIAS), 0x04a);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);
    /* The alias at 0x180 and the register at 0x90 are interchangeable. */
    qtest_writeq(s, PI(0, PENDING_ALIAS), 0x107);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 1ULL << 7);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x14a);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 10);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x007);
    qtest_writeq(s, PI(0, PENDING_ALIAS), 0x04a);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);

    qtest_writeq(s, PI(0, PENDING_0), UINT64_MAX);
    qtest_writeq(s, PI(0, PENDING_1), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);

    /* A reflected bit cannot be set by software while its source is low. */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x177);
    qtest_writeq(s, PI(0, PENDING_ALIAS), 0x17e);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);

    qtest_writeq(s, LB(0x4040), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 55);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 1ULL << 55);
    /* Nor cleared while the source is high, by a modify or a direct store. */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x077);
    qtest_writeq(s, PI(1, PENDING_ALIAS), 0x077);
    qtest_writeq(s, PI(0, PENDING_1), 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 55);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 1ULL << 55);
    qtest_writeq(s, LB(0x4048), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 0);

    /*
     * Bit 62 reflects the network interface's error line. The interface
     * raises it from port errors nothing can produce without a link, so drive
     * the parent's input directly: that proves the processor interface's half
     * of the path and invents no network register.
     */
    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    qtest_set_irq_in(s, BEDROCK_PATH, "ni-error", 0, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 62);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 1ULL << 62);
    qtest_writeq(s, PI(1, PENDING_MODIFY), 0x07e);
    qtest_writeq(s, PI(1, PENDING_1), 0);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 1ULL << 62);
    qtest_writeq(s, PI(1, MASK_1_B), 1ULL << 62);
    g_assert_true(qtest_get_irq(s, 16));
    g_assert_false(qtest_get_irq(s, 11));
    qtest_set_irq_in(s, BEDROCK_PATH, "ni-error", 0, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 0);
    g_assert_false(qtest_get_irq(s, 16));

    /*
     * Bit 54 reflects the crossbar's first-error valid bit in both
     * interfaces. Inject through the PI0 output queue error register and
     * service in the documented order: the queue's clear, then first error
     * clear; the bit holds until the second.
     */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x176);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);
    qtest_writeq(s, XB(0x20), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 54);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 1ULL << 54);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x076);
    qtest_writeq(s, PI(1, PENDING_ALIAS), 0x076);
    qtest_writeq(s, PI(1, PENDING_1), 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 54);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 1ULL << 54);
    qtest_writeq(s, PI(1, MASK_1_A), 1ULL << 54);
    g_assert_true(qtest_get_irq(s, 11));
    qtest_writeq(s, XB(0x120), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 1ULL << 54);
    g_assert_true(qtest_get_irq(s, 11));
    qtest_writeq(s, XB(0x190), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 0);
    g_assert_false(qtest_get_irq(s, 11));
    qtest_quit(s);
}

/*
 * The coherency-pending registers. The public SN1 header settles the set
 * path: a store to a set register raises the bit for the storing processor's
 * region, regardless of the data written. The model uses this interface's
 * request region (region 0 by default) for that source, as the protection
 * override does. The clear register is data-bit write-one-to-clear, and both
 * the set and clear aliases read the backing word. Each region word's
 * masked-nonzero result drives pending 0 bit 5 (A) and bit 6 (B), which reach
 * the processor through bank-0 mask like any other bit. A modify write OR's
 * into those two positions rather than being masked out by the result, so a
 * directly-set source coexists with the coherency result.
 */
static void test_coherency_pending(void)
{
    QTestState *s = start("");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");

    /*
     * A set store raises the source region's bit whatever data it carries:
     * data 0x4 does not select bit 2. Both aliases read the backing word.
     */
    qtest_writeq(s, PI(0, CC_PEND_SET_A), 0x4);
    qtest_writeq(s, PI(0, CC_PEND_SET_B), 0);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_SET_A)), ==, 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_CLR_A)), ==, 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_SET_B)), ==, 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_CLR_B)), ==, 0x1);

    /* A zero mask gates both results, so no bit reaches pending 0. */
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);

    /* The mask admits region 0, so both results reach pending 0. */
    qtest_writeq(s, PI(0, CC_PEND_MASK), 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_MASK)), ==, 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==,
                    (1ULL << 5) | (1ULL << 6));

    /* Each result reaches its processor through bank-0 mask bit 5 or 6. */
    qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 5);
    qtest_writeq(s, PI(0, MASK_0_B), 1ULL << 6);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_true(qtest_get_irq(s, 5));

    /* Clear is data-bit write-one-to-clear: a bit not written stays. */
    qtest_writeq(s, PI(0, CC_PEND_CLR_A), 0x2);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_SET_A)), ==, 0x1);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_writeq(s, PI(0, CC_PEND_CLR_A), 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_SET_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 1ULL << 6);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_true(qtest_get_irq(s, 5));

    /*
     * A modify write reaches bit 5 or 6 like any other bank-0 bit and OR's
     * with the coherency result rather than being suppressed by it: this is
     * how an XBridge head lands its own error interrupt there. The set bit
     * raises A's line alongside B's still-standing coherency result.
     */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x105);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==,
                    (1ULL << 5) | (1ULL << 6));
    g_assert_true(qtest_get_irq(s, 0));

    /* Clearing that modify bit leaves the coherency result standing. */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x005);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 1ULL << 6);
    g_assert_false(qtest_get_irq(s, 0));

    /* Clearing B's region word drops its result and line. */
    qtest_writeq(s, PI(0, CC_PEND_CLR_B), 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);
    g_assert_false(qtest_get_irq(s, 5));

    /* The interfaces are independent: PI1's words do not reach PI0. */
    qtest_writeq(s, PI(1, CC_PEND_SET_A), 0);
    qtest_writeq(s, PI(1, CC_PEND_MASK), 0x1);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_0)), ==, 1ULL << 5);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);

    /* The local reset clears the region words and the mask. */
    qtest_writeq(s, NI(0x08), 4);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_SET_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_MASK)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, CC_PEND_SET_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, CC_PEND_MASK)), ==, 0);
    qtest_quit(s);
}

/*
 * The set path raises the storing processor's region bit, and the model takes
 * the source region from this interface's request region. Forcing that region
 * away from its default discriminates the region-source reading from a
 * data-bit one: data 0x1 would select bit 0 under a data reading, but the set
 * bit follows the forced region instead.
 */
static void test_coherency_pending_source_region(void)
{
    QTestState *s = start("-global sgi-bedrock-pi.request-region=3");

    qtest_writeq(s, PI(0, CC_PEND_SET_A), 0x1);
    g_assert_cmphex(qtest_readq(s, PI(0, CC_PEND_SET_A)), ==, 1ULL << 3);
    qtest_writeq(s, PI(0, CC_PEND_MASK), 1ULL << 3);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 1ULL << 5);
    /* A mask over any other region leaves the result low. */
    qtest_writeq(s, PI(0, CC_PEND_MASK), 1ULL << 2);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);
    qtest_quit(s);
}

static void test_masks_remap_and_isolation(void)
{
    static const struct {
        unsigned reg;
        uint64_t written;
        uint64_t expected;
    } masks[] = {
        { MASK_0_A, 0x0123456789abcdefULL, 0x0123456789abcdefULL },
        { MASK_1_A, 0xfedcba9876543210ULL, 0xfedcba9876543210ULL },
        { MASK_0_B, 0xa5a5a5a5a5a5a5a5ULL, 0xa5a5a5a5a5a5a5a5ULL },
        { MASK_1_B, 0x5a5a5a5a5a5a5a5aULL, 0x5a5a5a5a5a5a5a5aULL },
        { ERROR_MASK_A, UINT64_MAX, (1ULL << 35) - 1 },
        { ERROR_MASK_B, UINT64_MAX ^ 1, ((1ULL << 35) - 1) ^ 1 },
    };
    QTestState *s = start("");

    /* Each mask retains a write; the Itanium port spins on this readback. */
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned i = 0; i < ARRAY_SIZE(masks); i++) {
            qtest_writeq(s, PI(pi, masks[i].reg), masks[i].written ^ pi);
        }
    }
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned i = 0; i < ARRAY_SIZE(masks); i++) {
            g_assert_cmphex(qtest_readq(s, PI(pi, masks[i].reg)), ==,
                            masks[i].expected ^ pi);
            qtest_writeq(s, PI(pi, masks[i].reg), 0);
        }
    }

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x107);
    qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 7);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_false(qtest_get_irq(s, 5));
    g_assert_false(qtest_get_irq(s, 10));
    qtest_writeq(s, PI(0, MASK_0_A), 0);
    g_assert_false(qtest_get_irq(s, 0));

    qtest_writeq(s, PI(0, MASK_0_B), 1ULL << 7);
    g_assert_true(qtest_get_irq(s, 5));
    qtest_writeq(s, PI(0, MASK_0_B), 0);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x007);

    qtest_writeq(s, PI(1, PENDING_MODIFY), 0x107);
    qtest_writeq(s, PI(1, MASK_0_A), 1ULL << 7);
    g_assert_true(qtest_get_irq(s, 10));
    g_assert_false(qtest_get_irq(s, 0));

    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x145);
    qtest_writeq(s, PI(0, MASK_1_A), 1ULL << 5);
    g_assert_true(qtest_get_irq(s, 1));
    /*
     * The remap field retains its bits. Which of bank 1 bits 31:0 a field
     * value redirects to hardware interrupt 0 is not stated, so no line is
     * asserted here until the decode is known.
     */
    qtest_writeq(s, PI(0, REMAP), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, REMAP)), ==, 0x1f);
    qtest_writeq(s, PI(0, REMAP), 0);

    /* The crossbar error reaches every processor through its bank-1 mask. */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x045);
    qtest_writeq(s, PI(0, MASK_1_A), 0);
    qtest_writeq(s, XB(0x20), 1);
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned cpu = 0; cpu < 2; cpu++) {
            unsigned line = pi * 10 + cpu * 5 + 1;
            unsigned mask = cpu ? MASK_1_B : MASK_1_A;

            g_assert_false(qtest_get_irq(s, line));
            qtest_writeq(s, PI(pi, mask), 1ULL << 54);
            g_assert_true(qtest_get_irq(s, line));
            qtest_writeq(s, PI(pi, mask), 0);
            g_assert_false(qtest_get_irq(s, line));
        }
    }
    qtest_writeq(s, XB(0x120), 1);
    qtest_writeq(s, XB(0x190), 1);

    qtest_writeq(s, PI(0, ERROR_PENDING_WRITE), (1ULL << 3) | (1ULL << 26));
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_PENDING)), ==,
                    (1ULL << 3) | (1ULL << 26));
    qtest_writeq(s, PI(0, ERROR_PENDING_WRITE), 0);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_PENDING)), ==, 0);
    qtest_writeq(s, PI(0, ERROR_PENDING_WRITE), 1ULL << 24);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_PENDING)), ==, 0);
    qtest_writeq(s, PI(0, ERROR_PENDING_WRITE), (1ULL << 3) | (1ULL << 26));
    qtest_writeq(s, PI(0, ERROR_MASK_A), 1ULL << 3);
    qtest_writeq(s, PI(0, ERROR_MASK_B), 1ULL << 26);
    g_assert_true(qtest_get_irq(s, 4));
    g_assert_true(qtest_get_irq(s, 9));
    qtest_writeq(s, PI(0, ERROR_PENDING), 1ULL << 3);
    g_assert_false(qtest_get_irq(s, 4));
    g_assert_true(qtest_get_irq(s, 9));
    qtest_writeq(s, PI(0, ERROR_PENDING), 1ULL << 26);
    g_assert_false(qtest_get_irq(s, 9));
    qtest_quit(s);
}

/*
 * Hardware reset values are unknown. Model power-on policy sets protection
 * and region-present words to all ones. It clears cached alias, masks,
 * pending banks and timers, and runs the counter. Read before any write.
 * Whether system reset restores soft-reset survivors remains unspecified.
 */
static void test_power_on_values(void)
{
    static const struct {
        unsigned reg;
        uint64_t value;
    } expected[] = {
        { CPU_PROTECT, UINT64_MAX }, { IO_PROTECT, UINT64_MAX },
        { REGION_PRESENT, UINT64_MAX }, { CACHED_ALIAS, 0 },
        { CPU_ENABLE_A, 0 }, { CPU_ENABLE_B, 0 },
        { PENDING_0, 0 }, { PENDING_1, 0 },
        { CC_PEND_SET_A, 0 }, { CC_PEND_SET_B, 0 }, { CC_PEND_MASK, 0 },
        { MASK_0_A, 0 }, { MASK_1_A, 0 }, { MASK_0_B, 0 }, { MASK_1_B, 0 },
        { REMAP, 0 }, { ERROR_PENDING, 0 },
        { ERROR_MASK_A, 0 }, { ERROR_MASK_B, 0 },
        { ERROR_STACK_A, 0 }, { ERROR_STACK_B, 0 }, { ERROR_STACK_SIZE, 0 },
        { ERR_CHECK_ENABLE, 0 },
        { RQ_TIMEOUT_MAX, 0 }, { RQ_TIMEOUT_SCALE, 0x64 },
        { RT_COMPARE_A, 0 }, { RT_COMPARE_B, 0 }, { PROFILE_COMPARE, 0 },
        { RT_PENDING_A, 0 }, { RT_PENDING_B, 0 },
        { PROFILE_PENDING_A, 0 }, { PROFILE_PENDING_B, 0 },
        { RT_ENABLE_A, 0 }, { RT_ENABLE_B, 0 },
        { PROFILE_ENABLE_A, 0 }, { PROFILE_ENABLE_B, 0 },
        { RT_COUNTER, 0 },
    };
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned i = 0; i < ARRAY_SIZE(expected); i++) {
            g_assert_cmphex(qtest_readq(s, PI(pi, expected[i].reg)), ==,
                            expected[i].value);
        }
    }
    qtest_clock_step(s, 2 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 2);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 2);
    qtest_quit(s);
}

/*
 * Registers that survive a soft reset (the model equates that
 * reset with the network interface's local reset), and registers whose reset
 * value is unknown, which the model clears.
 */
static void write_reset_probe(QTestState *s)
{
    qtest_writeq(s, PI(0, CPU_PROTECT), 0x1234);
    qtest_writeq(s, PI(0, IO_PROTECT), 0x5678);
    qtest_writeq(s, PI(0, REGION_PRESENT), 0x9abc);
    qtest_writeq(s, PI(0, CACHED_ALIAS), 7);
    qtest_writeq(s, PI(0, CPU_ENABLE_A), 1);
    qtest_writeq(s, PI(0, CPU_ENABLE_B), 1);
    qtest_writeq(s, PI(0, ERROR_STACK_A), UINT64_MAX);
    qtest_writeq(s, PI(0, ERROR_STACK_B), 0x123456780ULL);
    qtest_writeq(s, PI(0, ERROR_STACK_SIZE), UINT64_MAX);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 0x107);
    qtest_writeq(s, PI(0, MASK_0_A), 1ULL << 7);
    qtest_writeq(s, PI(1, PENDING_MODIFY), 0x14a);
    qtest_writeq(s, PI(1, MASK_1_B), 1ULL << 10);
    qtest_writeq(s, PI(0, REMAP), 0x1f);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 0x5678);
    qtest_writeq(s, PI(0, RT_ENABLE_A), 1);
    qtest_writeq(s, PI(0, ERROR_MASK_A), 1ULL << 3);
    qtest_writeq(s, PI(0, PERF_CNTR1_B), 0x77);
    qtest_writeq(s, PI(1, PERF_CNTL_A), 0x55);
    qtest_writeq(s, XB(0x20), 1);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==,
                    (1ULL << 10) | (1ULL << 54));
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_true(qtest_get_irq(s, 16));
}

static void check_reset_probe(QTestState *s)
{
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_PROTECT)), ==, 0x1234);
    g_assert_cmphex(qtest_readq(s, PI(0, IO_PROTECT)), ==, 0x5678);
    g_assert_cmphex(qtest_readq(s, PI(0, REGION_PRESENT)), ==, 0x9abc);
    g_assert_cmphex(qtest_readq(s, PI(0, CACHED_ALIAS)), ==, 7);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_ENABLE_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_ENABLE_B)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_STACK_A)), ==,
                    0x1fffffff8ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_STACK_B)), ==,
                    0x123456780ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_STACK_SIZE)), ==, 0xf);
    /*
     * Hardware reset values are unknown. The model clears them, including
     * the timer. A reset that retained any would not reset this unit.
     */
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, MASK_0_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, PENDING_1)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, MASK_1_B)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, REMAP)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COMPARE_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_ENABLE_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_MASK_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PERF_CNTR1_B)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, PERF_CNTL_A)), ==, 0);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_false(qtest_get_irq(s, 16));
}

static void test_local_reset(void)
{
    QTestState *s = start("");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    write_reset_probe(s);
    qtest_writeq(s, LB(0x8008), 0xfeed);
    qtest_writeq(s, LB(0x8000), 0xbeef);
    qtest_writeq(s, NI(0x38), 0xa55a);
    qtest_writeq(s, NI(0x08), 4);
    check_reset_probe(s);
    /*
     * Local-block scratch 0 resets to zero and scratch 1 is not reset: both
     * are the header's words. The network interface's channel age has no
     * stated reset value; zero is the model's choice.
     */
    g_assert_cmphex(qtest_readq(s, LB(0x8000)), ==, 0);
    g_assert_cmphex(qtest_readq(s, LB(0x8008)), ==, 0xfeed);
    g_assert_cmphex(qtest_readq(s, NI(0x38)), ==, 0);

    /* The local block's soft-reset register reaches the same parent reset. */
    write_reset_probe(s);
    qtest_writeq(s, LB(0x4018), 1);
    check_reset_probe(s);
    qtest_quit(s);
}

/*
 * The model captures no error, counts no negative acknowledgement and spools
 * nothing, so these registers can only be shown to read zero, to retain the
 * named fields, to accept the Itanium port's initialisation
 * writes, and to keep or lose their values across a reset. None of that
 * establishes what the hardware captures.
 */
static void test_error_capture_registers(void)
{
    static const unsigned status[] = {
        ERROR_STATUS_0_A, ERROR_STATUS_0_A_CLEAR,
        ERROR_STATUS_1_A, ERROR_STATUS_1_A_CLEAR,
        ERROR_STATUS_0_B, ERROR_STATUS_0_B_CLEAR,
        ERROR_STATUS_1_B, ERROR_STATUS_1_B_CLEAR,
    };
    QTestState *s = start("");

    for (unsigned i = 0; i < ARRAY_SIZE(status); i++) {
        g_assert_cmphex(qtest_readq(s, PI(0, status[i])), ==, 0);
    }
    /*
     * Status registers are capture, not storage: a direct write is dropped.
     */
    qtest_writeq(s, PI(0, ERROR_STATUS_0_A), UINT64_MAX);
    qtest_writeq(s, PI(0, ERROR_STATUS_1_B), UINT64_MAX);
    /* The Itanium port writes all ones to both clear aliases at init. */
    qtest_writeq(s, PI(0, ERROR_STATUS_0_A_CLEAR), UINT64_MAX);
    qtest_writeq(s, PI(0, ERROR_STATUS_1_A_CLEAR), UINT64_MAX);
    qtest_writeq(s, PI(1, ERROR_STATUS_0_B_CLEAR), UINT64_MAX);
    qtest_writeq(s, PI(1, ERROR_STATUS_1_B_CLEAR), UINT64_MAX);
    for (unsigned i = 0; i < ARRAY_SIZE(status); i++) {
        g_assert_cmphex(qtest_readq(s, PI(0, status[i])), ==, 0);
        g_assert_cmphex(qtest_readq(s, PI(1, status[i])), ==, 0);
    }

    qtest_writeq(s, PI(0, NACK_COUNT_A), UINT64_MAX);
    qtest_writeq(s, PI(0, NACK_COUNT_B), 0x12345);
    qtest_writeq(s, PI(0, NACK_COMPARE), UINT64_MAX);
    qtest_writeq(s, PI(0, SPOOL_MASK), UINT64_MAX);
    /*
     * The error-check enable keeps its six control bits over reserved ones.
     */
    qtest_writeq(s, PI(0, ERR_CHECK_ENABLE), UINT64_MAX);
    qtest_writeq(s, PI(0, SPURIOUS_HEADER_0), 0x8123456789abcdefULL);
    qtest_writeq(s, PI(0, SPURIOUS_HEADER_1), 0x0fedcba987654321ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, NACK_COUNT_A)), ==, 0x1fffff);
    g_assert_cmphex(qtest_readq(s, PI(0, NACK_COUNT_B)), ==, 0x12345);
    g_assert_cmphex(qtest_readq(s, PI(0, NACK_COMPARE)), ==, 0xfffff);
    g_assert_cmphex(qtest_readq(s, PI(0, SPOOL_MASK)), ==, 0x3f);
    g_assert_cmphex(qtest_readq(s, PI(0, ERR_CHECK_ENABLE)), ==, 0x3f);
    g_assert_cmphex(qtest_readq(s, PI(0, SPURIOUS_HEADER_0)), ==,
                    0x8123456789abcdefULL);
    g_assert_cmphex(qtest_readq(s, PI(0, SPURIOUS_HEADER_1)), ==,
                    0x0fedcba987654321ULL);
    g_assert_cmphex(qtest_readq(s, PI(1, NACK_COUNT_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, SPURIOUS_HEADER_0)), ==, 0);

    /*
     * The counter is enabled (bit 20) and its stored count equals the
     * compare, the state that would raise a processor-nack on hardware. The
     * model's bus never negatively acknowledges, so the count is stored, not
     * reached by counting, and pending 1 bits 56 and 57 stay clear: the model
     * does not synthesise the nack pending from a written count.
     */
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_1)) &
                    ((1ULL << 56) | (1ULL << 57)), ==, 0);

    /*
     * The spurious headers are "not cleared at reset" in the header's words.
     * The nack and spool-mask reset values are unknown; the model reads them
     * as zero, its choice for every unknown reset value.
     */
    qtest_writeq(s, NI(0x08), 4);
    g_assert_cmphex(qtest_readq(s, PI(0, SPURIOUS_HEADER_0)), ==,
                    0x8123456789abcdefULL);
    g_assert_cmphex(qtest_readq(s, PI(0, SPURIOUS_HEADER_1)), ==,
                    0x0fedcba987654321ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, NACK_COUNT_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, NACK_COUNT_B)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, NACK_COMPARE)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, SPOOL_MASK)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, ERR_CHECK_ENABLE)), ==, 0);
    qtest_quit(s);
}

/*
 * The request-buffer timeout controls are stored R/W registers. The model
 * runs no request-buffer timeout, so it keeps the low eight bits of the
 * maximum and the low 24 of the scale, reads the reserved bits back as zero,
 * and resets the maximum to zero and the scale to the PROM table's 0x64.
 */
static void test_request_buffer_timeout(void)
{
    QTestState *s = start("");

    qtest_writeq(s, PI(0, RQ_TIMEOUT_MAX), UINT64_MAX);
    qtest_writeq(s, PI(0, RQ_TIMEOUT_SCALE), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, RQ_TIMEOUT_MAX)), ==, 0xff);
    g_assert_cmphex(qtest_readq(s, PI(0, RQ_TIMEOUT_SCALE)), ==, 0xffffff);

    /* The firmware's own values land intact in both interfaces. */
    qtest_writeq(s, PI(1, RQ_TIMEOUT_SCALE), 0x20000);
    g_assert_cmphex(qtest_readq(s, PI(1, RQ_TIMEOUT_SCALE)), ==, 0x20000);
    g_assert_cmphex(qtest_readq(s, PI(1, RQ_TIMEOUT_MAX)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RQ_TIMEOUT_SCALE)), ==, 0xffffff);

    /* The scale resets to the PROM table's 0x64; the maximum is unknown. */
    qtest_writeq(s, NI(0x08), 4);
    g_assert_cmphex(qtest_readq(s, PI(0, RQ_TIMEOUT_MAX)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RQ_TIMEOUT_SCALE)), ==, 0x64);
    g_assert_cmphex(qtest_readq(s, PI(1, RQ_TIMEOUT_SCALE)), ==, 0x64);
    qtest_quit(s);
}

/*
 * A store with bit 0 set to NMI A or B pulses that slot's NMI line once, the
 * store Linux's SEND_NMI makes. The trigger predicate is in no public
 * source; a store with bit 0 clear, such as the 0x100 the stock PROM sends
 * to the Hub-special window at the same offsets, stays inert.
 */
static void test_nmi(void)
{
    QTestState *s = start_processors(4, "");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "nmi");
    for (unsigned pi = 0; pi < 2; pi++) {
        qtest_writeq(s, PI(pi, NMI_A), 0x100);
        qtest_writeq(s, PI(pi, NMI_B), UINT64_MAX - 1);
        qtest_writeq(s, PI(pi, NMI_A), 0);
    }
    for (unsigned line = 0; line < 4; line++) {
        g_assert_cmpuint(qtest_get_irq_raise_count(s, line), ==, 0);
    }

    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned slot = 0; slot < 2; slot++) {
            unsigned target = pi * 2 + slot;

            qtest_writeq(s, PI(pi, slot ? NMI_B : NMI_A),
                         target & 1 ? UINT64_MAX : 1);
            for (unsigned line = 0; line < 4; line++) {
                g_assert_cmpuint(qtest_get_irq_raise_count(s, line), ==,
                                 line <= target);
                /* An edge: the line does not stay asserted. */
                g_assert_false(qtest_get_irq(s, line));
            }
        }
    }
    /* Each store is its own NMI. */
    qtest_writeq(s, PI(1, NMI_B), 1);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 3), ==, 2);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 2), ==, 1);
    qtest_quit(s);
}

/* The header says the error-pending register is not cleared at reset. */
static void test_error_pending_survives_reset(void)
{
    QTestState *s = start("");

    qtest_writeq(s, PI(0, ERROR_PENDING_WRITE), (1ULL << 3) | (1ULL << 26));
    qtest_writeq(s, PI(1, ERROR_PENDING_WRITE), 1ULL << 34);
    qtest_writeq(s, NI(0x08), 4);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_PENDING)), ==,
                    (1ULL << 3) | (1ULL << 26));
    g_assert_cmphex(qtest_readq(s, PI(1, ERROR_PENDING)), ==, 1ULL << 34);
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_PENDING)), ==,
                    (1ULL << 3) | (1ULL << 26));
    g_assert_cmphex(qtest_readq(s, PI(1, ERROR_PENDING)), ==, 1ULL << 34);
    qtest_quit(s);
}

static void test_real_time_comparators(void)
{
    QTestState *s = start_clock("");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    qtest_clock_set(s, 0);
    qtest_clock_step(s, RT_TICK_NS / 2);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 1);
    qtest_writeq(s, PI(0, RT_ENABLE_A), 1);
    qtest_clock_step(s, RT_TICK_NS / 2 - 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    qtest_clock_step(s, 2);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    g_assert_true(qtest_get_irq(s, 2));
    qtest_writeq(s, PI(0, RT_PENDING_A), 0);

    qtest_writeq(s, PI(0, RT_COUNTER), 0);
    qtest_writeq(s, PI(0, RT_COMPARE_A), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COMPARE_A)), ==, RT_MASK);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 3);
    qtest_writeq(s, PI(0, RT_ENABLE_A), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_ENABLE_A)), ==, 1);
    qtest_clock_step(s, 2 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 2);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    g_assert_false(qtest_get_irq(s, 2));
    qtest_clock_step(s, 3 * RT_TICK_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 5);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_B)), ==, 0);
    g_assert_true(qtest_get_irq(s, 2));
    qtest_writeq(s, PI(0, RT_PENDING_A), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    g_assert_false(qtest_get_irq(s, 2));

    qtest_writeq(s, PI(1, RT_COUNTER), 10);
    qtest_writeq(s, PI(1, RT_COMPARE_B), 12);
    qtest_writeq(s, PI(1, RT_ENABLE_B), 1);
    qtest_clock_step(s, 2 * RT_TICK_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_PENDING_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_PENDING_B)), ==, 1);
    g_assert_true(qtest_get_irq(s, 17));
    g_assert_false(qtest_get_irq(s, 12));
    qtest_writeq(s, PI(1, RT_PENDING_B), 0);
    g_assert_false(qtest_get_irq(s, 17));

    /* Both interfaces count the one clock the local block supplies. */
    qtest_writeq(s, PI(0, RT_COUNTER), 100);
    qtest_writeq(s, PI(1, RT_COUNTER), 100);
    qtest_clock_step(s, 3 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 103);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 103);
    qtest_quit(s);
}

/* The real-time compare matches on equality, so equal to the counter is now. */
static void test_real_time_compare_stored_equal_matches_at_once(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0);
    /* Zero on a counter of zero is equal too, as after a reset. */
    qtest_writeq(s, PI(0, RT_COMPARE_A), 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    qtest_writeq(s, PI(0, RT_PENDING_A), 0);
    qtest_clock_step(s, 2 * RT_TICK_NS);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 2);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_B)), ==, 0);
    qtest_writeq(s, PI(0, RT_PENDING_A), 0);

    /* Behind the counter waits for the wrap. */
    qtest_writeq(s, PI(0, RT_COMPARE_A), 1);
    qtest_clock_step(s, 1000 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    qtest_quit(s);
}

/* The local block's control stops the node's counters and restarts them. */
static void test_local_control_stops_and_restarts_counters(void)
{
    const uint64_t stop = 0x4f0, run = 0x1000004f1;
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 20);
    qtest_writeq(s, PI(1, RT_COUNTER), 20);
    qtest_clock_step(s, 2 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 22);

    /* Both interfaces hold; the control still reads back as stored. */
    qtest_writeq(s, LB(RTC_LOCAL), stop);
    g_assert_cmphex(qtest_readq(s, LB(RTC_LOCAL)), ==, stop);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 22);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 22);

    /* A store while held sets the held count only. */
    qtest_writeq(s, PI(0, RT_COUNTER), 100);
    qtest_writeq(s, PI(1, RT_COUNTER), 100);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 100);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 100);

    qtest_writeq(s, LB(RTC_LOCAL), run);
    qtest_clock_step(s, 8 * RT_TICK_PROM_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 108);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 108);
    qtest_quit(s);
}

/* The counter ticks (maximum count + 1) * 10 ns, retimed where it stands. */
static void test_counter_rate_follows_maximum_count(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 30);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 10);

    /* Maximum count 159: 1600 ns a tick, from the count it had. */
    qtest_writeq(s, LB(RTC_LOCAL), 0x1000009f1);
    qtest_clock_step(s, 10 * 1600);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 20);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);

    /* Maximum count 0: 10 ns a tick, and the compare still lands on time. */
    qtest_writeq(s, LB(RTC_LOCAL), 0x100000001);
    qtest_clock_step(s, 9 * 10);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    qtest_clock_step(s, 10);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 30);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    qtest_quit(s);
}

/* A held counter matches nothing, and one stopped on the tick still does. */
static void test_held_counter_compares_match_after_the_restart(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 5);
    qtest_writeq(s, PI(0, PROFILE_COMPARE), 6);
    qtest_clock_step(s, 2 * RT_TICK_NS);
    qtest_writeq(s, LB(RTC_LOCAL), 0x4f0);
    qtest_clock_step(s, 100 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 2);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_A)), ==, 0);

    /* Equal to the held count is no tick: nothing latches. */
    qtest_writeq(s, PI(0, RT_COMPARE_B), 2);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_B)), ==, 0);

    qtest_writeq(s, LB(RTC_LOCAL), 0x1000004f1);
    qtest_clock_step(s, 2 * RT_TICK_PROM_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    qtest_clock_step(s, 2 * RT_TICK_PROM_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 6);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_A)), ==, 1);
    qtest_quit(s);
}

/* The local block's own reset puts its control back, and the counters run. */
static void test_local_block_reset_restarts_held_counters(void)
{
    QTestState *s = start_clock("");
    uint64_t held, held1;

    qtest_clock_set(s, 0);
    qtest_writeq(s, LB(RTC_LOCAL), 0x4f0);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    held = qtest_readq(s, PI(0, RT_COUNTER));
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, held);

    qtest_writeq(s, LB(SOFT_RESET), 1);
    g_assert_cmphex(qtest_readq(s, LB(RTC_LOCAL)), ==, 0x100000640);
    held = qtest_readq(s, PI(0, RT_COUNTER));
    held1 = qtest_readq(s, PI(1, RT_COUNTER));
    qtest_clock_step(s, 3 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, held + 3);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, held1 + 3);
    qtest_quit(s);
}

/* A reset of the node returns the counters to running. */
static void test_reset_returns_held_counters_to_running(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, LB(RTC_LOCAL), 0x4f0);
    qtest_clock_step(s, 10 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 0);
    qtest_system_reset(s);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    qtest_clock_step(s, 3 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 3);
    qtest_quit(s);
}

/* The deadline is the next count boundary even when written just before it. */
static void test_real_time_compare_at_tick_edge(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0);
    qtest_clock_step(s, RT_TICK_NS - 1);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 1);
    qtest_writeq(s, PI(0, RT_ENABLE_A), 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 0);
    qtest_clock_step(s, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_PENDING_A)), ==, 1);
    qtest_quit(s);
}

static void test_profile_and_counter_wrap(void)
{
    QTestState *s = start_clock("");

    qtest_irq_intercept_out_named(s, BEDROCK_PATH, "hardware-irq");
    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0);
    qtest_writeq(s, PI(0, PROFILE_COMPARE), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_COMPARE)), ==, UINT32_MAX);
    qtest_writeq(s, PI(0, PROFILE_COMPARE), 4);
    qtest_writeq(s, PI(0, PROFILE_ENABLE_A), 1);
    qtest_writeq(s, PI(0, PROFILE_ENABLE_B), 1);
    qtest_clock_step(s, 4 * RT_TICK_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_B)), ==, 1);
    g_assert_true(qtest_get_irq(s, 3));
    g_assert_true(qtest_get_irq(s, 8));
    qtest_writeq(s, PI(0, PROFILE_PENDING_A), 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_B)), ==, 1);
    g_assert_false(qtest_get_irq(s, 3));
    g_assert_true(qtest_get_irq(s, 8));
    qtest_writeq(s, PI(0, PROFILE_PENDING_B), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_B)), ==, 0);
    g_assert_false(qtest_get_irq(s, 8));

    qtest_writeq(s, PI(1, RT_COUNTER), 20);
    qtest_writeq(s, PI(1, PROFILE_COMPARE), 22);
    qtest_writeq(s, PI(1, PROFILE_ENABLE_A), 1);
    qtest_clock_step(s, 2 * RT_TICK_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(1, PROFILE_PENDING_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(1, PROFILE_PENDING_B)), ==, 1);
    g_assert_true(qtest_get_irq(s, 13));
    g_assert_false(qtest_get_irq(s, 18));
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_A)), ==, 0);

    qtest_writeq(s, PI(1, RT_COUNTER), RT_MASK - 1);
    qtest_writeq(s, PI(1, RT_COMPARE_A), 1);
    qtest_writeq(s, PI(1, RT_ENABLE_A), 1);
    qtest_clock_step(s, 2 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_PENDING_A)), ==, 0);
    qtest_clock_step(s, RT_TICK_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_COUNTER)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(1, RT_PENDING_A)), ==, 1);
    g_assert_true(qtest_get_irq(s, 12));
    qtest_quit(s);
}

static void test_timer_reset_model(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0x1234);
    qtest_writeq(s, PI(0, RT_COMPARE_A), 0x5678);
    qtest_writeq(s, PI(0, PROFILE_COMPARE), 0x9abc);
    qtest_writeq(s, PI(0, RT_ENABLE_A), 1);
    qtest_writeq(s, PI(0, PROFILE_ENABLE_A), 1);
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COMPARE_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_COMPARE)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_ENABLE_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_ENABLE_A)), ==, 0);
    qtest_clock_step(s, (UINT64_C(1) << 32) * RT_TICK_NS + 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_A)), ==, 1);
    g_assert_cmphex(qtest_readq(s, PI(0, PROFILE_PENDING_B)), ==, 1);
    qtest_quit(s);
}

/*
 * A Bedrock migrated while off arrives off, with its lines low even though
 * the processor interfaces' own loads re-raise what is pending, and power
 * returning raises them.
 */
static void test_unpowered_migrates_with_lines_low(void)
{
    GError *error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("sn1-bedrock-pi-power-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start("");
    to = start("-incoming defer");
    qtest_irq_intercept_out_named(from, BEDROCK_PATH, "hardware-irq");
    qtest_writeq(from, PI(0, PENDING_MODIFY), 0x107);
    qtest_writeq(from, PI(0, MASK_0_A), 1ULL << 7);
    g_assert_true(qtest_get_irq(from, 0));
    qtest_set_irq_in(from, BEDROCK_PATH, "main-power", 0, 0);
    g_assert_false(qtest_get_irq(from, 0));
    qtest_irq_intercept_out_named(to, BEDROCK_PATH, "hardware-irq");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, PI(0, PENDING_0)), ==, 1ULL << 7);
    g_assert_false(qtest_get_irq(to, 0));
    qtest_set_irq_in(to, BEDROCK_PATH, "main-power", 0, 1);
    g_assert_true(qtest_get_irq(to, 0));
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    g_assert_cmpint(rmdir(directory), ==, 0);
}

static void test_migration_recomputes_outputs(void)
{
    GError *error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("sn1-bedrock-pi-migration-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start("");
    to = start("-incoming defer");
    ensure_clock_running(from);
    qtest_irq_intercept_out_named(from, BEDROCK_PATH, "hardware-irq");
    qtest_writeq(from, PI(0, PENDING_MODIFY), 0x107);
    qtest_writeq(from, PI(0, MASK_0_A), 1ULL << 7);
    qtest_writeq(from, PI(1, PENDING_MODIFY), 0x168);
    qtest_writeq(from, PI(1, MASK_1_B), 1ULL << 40);
    qtest_writeq(from, LB(0x4040), 1ULL << 3);
    qtest_writeq(from, XB(0x20), 1);
    qtest_writeq(from, PI(1, MASK_1_A), (1ULL << 54) | (1ULL << 55));
    qtest_writeq(from, PI(0, RT_COUNTER), 100);
    qtest_writeq(from, PI(0, RT_COMPARE_B), 110);
    qtest_writeq(from, PI(0, RT_ENABLE_B), 1);
    qtest_writeq(from, PI(1, SPURIOUS_HEADER_1), 0x8000000000000abcULL);
    qtest_clock_step(from, 4 * RT_TICK_NS);
    g_assert_true(qtest_get_irq(from, 0));
    g_assert_true(qtest_get_irq(from, 11));
    g_assert_true(qtest_get_irq(from, 16));
    qtest_irq_intercept_out_named(to, BEDROCK_PATH, "hardware-irq");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    /* The source completes when its state is sent, not when it is loaded. */
    sgi_wait_migration(to, "completed");
    ensure_clock_running(to);
    g_assert_cmphex(qtest_readq(to, PI(0, PENDING_0)), ==, 1ULL << 7);
    g_assert_cmphex(qtest_readq(to, PI(1, PENDING_1)), ==,
                    (1ULL << 40) | (1ULL << 54) | (1ULL << 55));
    g_assert_cmphex(qtest_readq(to, PI(1, SPURIOUS_HEADER_1)), ==,
                    0x8000000000000abcULL);
    g_assert_true(qtest_get_irq(to, 0));
    g_assert_true(qtest_get_irq(to, 11));
    g_assert_true(qtest_get_irq(to, 16));
    g_assert_false(qtest_get_irq(to, 5));
    g_assert_cmphex(qtest_readq(to, PI(0, RT_PENDING_B)), ==, 0);
    qtest_clock_step(to, 1);
    g_assert_cmphex(qtest_readq(to, PI(0, RT_PENDING_B)), ==, 0);
    qtest_clock_step_next(to);
    g_assert_cmphex(qtest_readq(to, PI(0, RT_PENDING_B)), ==, 1);
    g_assert_true(qtest_get_irq(to, 7));
    qtest_writeq(to, PI(0, RT_PENDING_B), 0);
    g_assert_false(qtest_get_irq(to, 7));
    qtest_writeq(to, PI(0, MASK_0_A), 0);
    qtest_writeq(to, PI(1, PENDING_MODIFY), 0x068);
    qtest_writeq(to, LB(0x4048), 1ULL << 3);
    g_assert_false(qtest_get_irq(to, 0));
    g_assert_true(qtest_get_irq(to, 11));
    g_assert_false(qtest_get_irq(to, 16));
    /* The crossbar's error level was re-driven on the destination. */
    qtest_writeq(to, XB(0x120), 1);
    qtest_writeq(to, XB(0x190), 1);
    g_assert_cmphex(qtest_readq(to, PI(1, PENDING_1)), ==, 0);
    g_assert_false(qtest_get_irq(to, 11));
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    g_assert_cmpint(rmdir(directory), ==, 0);
}

static void test_migration_preserves_counter_phase(void)
{
    GError *error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("sn1-bedrock-pi-phase-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start_clock("");
    to = start("-incoming defer");
    qtest_clock_set(from, 0);
    qtest_writeq(from, PI(0, RT_COUNTER), 0);
    qtest_writeq(from, PI(0, RT_COMPARE_A), 1);
    qtest_writeq(from, PI(0, RT_ENABLE_A), 1);
    qtest_clock_step(from, RT_TICK_NS / 2);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    ensure_clock_running(to);
    qtest_irq_intercept_out_named(to, BEDROCK_PATH, "hardware-irq");
    g_assert_cmphex(qtest_readq(to, PI(0, RT_COUNTER)), ==, 0);
    qtest_clock_step(to, RT_TICK_NS / 2 - 1);
    g_assert_cmphex(qtest_readq(to, PI(0, RT_COUNTER)), ==, 0);
    g_assert_cmphex(qtest_readq(to, PI(0, RT_PENDING_A)), ==, 0);
    qtest_clock_step(to, 2);
    g_assert_cmphex(qtest_readq(to, PI(0, RT_COUNTER)), ==, 1);
    g_assert_cmphex(qtest_readq(to, PI(0, RT_PENDING_A)), ==, 1);
    g_assert_true(qtest_get_irq(to, 2));
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    g_assert_cmpint(rmdir(directory), ==, 0);
}

/*
 * The CPU-enable registers drive the interface's cpu-enable outputs, line 0
 * for processor A and 1 for B, at bit 0 of each write. The registers survive
 * the local reset and the level is driven again after it; that half installs
 * the intercept after the write, so only the re-drive can raise the line the
 * test observes.
 */
static void test_cpu_enable_lines(void)
{
    QTestState *s = start("");

    qtest_irq_intercept_out_named(s, PI0_PATH, "cpu-enable");
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_false(qtest_get_irq(s, 1));
    qtest_writeq(s, PI(0, CPU_ENABLE_A), 1);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_false(qtest_get_irq(s, 1));
    qtest_writeq(s, PI(0, CPU_ENABLE_B), UINT64_MAX);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_true(qtest_get_irq(s, 1));
    qtest_writeq(s, PI(0, CPU_ENABLE_A), 0);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_true(qtest_get_irq(s, 1));
    qtest_writeq(s, PI(0, CPU_ENABLE_B), 2);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_false(qtest_get_irq(s, 1));
    qtest_quit(s);

    s = start("");
    qtest_writeq(s, PI(0, CPU_ENABLE_A), 1);
    qtest_irq_intercept_out_named(s, PI0_PATH, "cpu-enable");
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, NI(0x08), 4);
    g_assert_cmphex(qtest_readq(s, PI(0, CPU_ENABLE_A)), ==, 1);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_false(qtest_get_irq(s, 1));
    qtest_quit(s);
}

/* A migration destination drives the migrated CPU-enable bits after load. */
static void test_cpu_enable_migration(void)
{
    GError *error = NULL;
    g_autofree char *directory =
        g_dir_make_tmp("sn1-bedrock-pi-cpu-enable-XXXXXX", &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(directory, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start("");
    to = start("-incoming defer");
    ensure_clock_running(from);
    qtest_writeq(from, PI(0, CPU_ENABLE_A), 1);
    qtest_writeq(from, PI(0, CPU_ENABLE_B), 0);
    qtest_irq_intercept_out_named(to, PI0_PATH, "cpu-enable");
    g_assert_false(qtest_get_irq(to, 0));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming', 'arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, PI(0, CPU_ENABLE_A)), ==, 1);
    g_assert_true(qtest_get_irq(to, 0));
    g_assert_false(qtest_get_irq(to, 1));
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    g_assert_cmpint(rmdir(directory), ==, 0);
}

/*
 * The processor number's slot bit comes from whichever processor issued the
 * read, so a qtest cannot exercise it: every qtest access goes through
 * first_cpu's address space with no issuing processor set, and the model
 * answers slot A whatever the base is. The A-versus-B discrimination lives in
 * a ROM test, executed by the second processor.
 * What is checkable here is that the fallback is stable and that nothing else
 * leaks into the register: moving the node's processor base must not change a
 * qtest's answer, and only the interface bit may be set.
 */
static void test_cpu_number_fallback(void)
{
    static const unsigned bases[] = { 0, 2, 6 };

    for (unsigned i = 0; i < ARRAY_SIZE(bases); i++) {
        g_autofree char *extra =
            g_strdup_printf("-global sgi-bedrock.cpu-base=%u", bases[i]);
        QTestState *s = start_processors(4, extra);

        g_assert_cmphex(qtest_readq(s, PI(0, CPU_NUMBER)), ==, 0);
        g_assert_cmphex(qtest_readq(s, PI(1, CPU_NUMBER)), ==, 2);

        /* Reserved above bit 1, and unchanged by a reset. */
        qtest_system_reset(s);
        g_assert_cmphex(qtest_readq(s, PI(0, CPU_NUMBER)) & ~3ULL, ==, 0);
        g_assert_cmphex(qtest_readq(s, PI(1, CPU_NUMBER)), ==, 2);
        qtest_quit(s);
    }
}

/*
 * SGI Performer reads PI_RT_COUNTER through a 32-bit user mapping. Sub-8-byte
 * reads of the counter must return the correct big-endian half, while 4-byte
 * writes and 4-byte reads of other registers must be rejected.
 */
static void test_rt_counter_access_width(void)
{
    QTestState *s = start_clock("");

    qtest_clock_set(s, 0);
    qtest_writeq(s, PI(0, RT_COUNTER), 0x00123456789abcdeULL);
    qtest_writeq(s, PI(1, RT_COUNTER), 0x00123456789abcdeULL);
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COUNTER)), ==,
                    0x00123456789abcdeULL);

    /* 4-byte reads return the corresponding big-endian half. */
    g_assert_cmphex(qtest_readl(s, PI(0, RT_COUNTER)), ==, 0x00123456);
    g_assert_cmphex(qtest_readl(s, PI(0, RT_COUNTER) + 4), ==, 0x789abcde);

    /* Clock advances reflect in 4-byte reads. */
    qtest_clock_step(s, 5 * RT_TICK_NS);
    g_assert_cmphex(qtest_readl(s, PI(0, RT_COUNTER) + 4), ==, 0x789abce3);

    /* PI1 supports the same 4-byte counter reads. */
    g_assert_cmphex(qtest_readl(s, PI(1, RT_COUNTER)), ==, 0x00123456);
    g_assert_cmphex(qtest_readl(s, PI(1, RT_COUNTER) + 4), ==, 0x789abce3);

    /*
     * 4-byte writes to RT_COUNTER are rejected and do not modify the counter.
     */
    qtest_writel(s, PI(0, RT_COUNTER), 0xdeadbeef);
    g_assert_cmphex(qtest_readl(s, PI(0, RT_COUNTER)), ==, 0x00123456);
    qtest_writel(s, PI(0, RT_COUNTER) + 4, 0xdeadbeef);
    g_assert_cmphex(qtest_readl(s, PI(0, RT_COUNTER) + 4), ==, 0x789abce3);

    /*
     * 4-byte reads of other registers are rejected (unassigned read returns 0).
     */
    g_assert_cmphex(qtest_readq(s, PI(1, CPU_NUMBER)), ==, 2);
    g_assert_cmphex(qtest_readl(s, PI(1, CPU_NUMBER) + 4), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, REGION_PRESENT)), ==, UINT64_MAX);
    g_assert_cmphex(qtest_readl(s, PI(0, REGION_PRESENT)), ==, 0);
    g_assert_cmphex(qtest_readl(s, PI(0, REGION_PRESENT) + 4), ==, 0);

    qtest_quit(s);
}

/*
 * The six performance registers of each interface (control, counter 0 and
 * counter 1, slots A and B): the public header names them and gives no
 * fields or reset values, so the model keeps what software writes, reads zero
 * after reset and counts nothing. The IRIX crash dump reads all twelve with
 * 64-bit loads.
 */
static void test_perf_registers(void)
{
    static const unsigned regs[] = {
        PERF_CNTL_A, PERF_CNTR0_A, PERF_CNTR1_A,
        PERF_CNTL_B, PERF_CNTR0_B, PERF_CNTR1_B,
    };
    QTestState *s = start_clock("");

    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
            g_assert_cmphex(qtest_readq(s, PI(pi, regs[i])), ==, 0);
        }
    }

    /* Every bit is kept, each register apart from the others and the PIs. */
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
            qtest_writeq(s, PI(pi, regs[i]),
                         0x8000000000000001ULL + (pi << 8) + (i << 4));
        }
    }
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
            g_assert_cmphex(qtest_readq(s, PI(pi, regs[i])), ==,
                            0x8000000000000001ULL + (pi << 8) + (i << 4));
        }
    }

    /* A stored counter does not move with time. */
    qtest_clock_step(s, 1000 * RT_TICK_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, PERF_CNTR0_A)), ==,
                    0x8000000000000011ULL);

    /* Only aligned 64-bit accesses reach them. */
    qtest_writel(s, PI(0, PERF_CNTR0_A), 0);
    qtest_writel(s, PI(0, PERF_CNTR0_A) + 4, 0);
    qtest_writeb(s, PI(0, PERF_CNTR0_A) + 7, 0);
    qtest_writeq(s, PI(0, PERF_CNTR0_A) + 4, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PERF_CNTR0_A)), ==,
                    0x8000000000000011ULL);
    g_assert_cmphex(qtest_readl(s, PI(0, PERF_CNTR0_A)), ==, 0);
    g_assert_cmphex(qtest_readl(s, PI(0, PERF_CNTR0_A) + 4), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PERF_CNTR0_A) + 4), ==, 0);

    /* The edges of the block are not registers: no neighbour is reached. */
    qtest_writeq(s, PI(0, 0x40218), UINT64_MAX);
    qtest_writeq(s, PI(0, 0x501f8), UINT64_MAX);
    qtest_writeq(s, PI(0, 0x50218), UINT64_MAX);
    g_assert_cmphex(qtest_readq(s, PI(0, PERF_CNTR1_A)), ==,
                    0x8000000000000021ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, PERF_CNTL_B)), ==,
                    0x8000000000000031ULL);
    g_assert_cmphex(qtest_readq(s, PI(0, 0x40218)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, 0x501f8)), ==, 0);

    /* Registers outside the performance block are untouched. */
    g_assert_cmphex(qtest_readq(s, PI(0, RT_COMPARE_A)), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, ERROR_MASK_A)), ==, 0);
    qtest_quit(s);
}

/*
 * A qtest read of a rejected access returns zero, the same as a register that
 * reads zero, so the data cannot show a hole. The memory core logs a rejected
 * access under -d invalid_mem ("Invalid read ... reason: rejected"), which
 * can: the hole offsets must be logged and the six registers must not be.
 */
static void test_perf_block_holes(void)
{
    static const uint64_t holes[] = {
        0x30108, 0x401f8, 0x40218, 0x501f8,
    };
    g_autofree char *path = g_strdup_printf("%s/sn1-pi-perf-XXXXXX.log",
                                            g_get_tmp_dir());
    g_autofree char *extra = NULL;
    char *found = NULL;
    unsigned n_before;
    QTestState *s;
    int fd = g_mkstemp(path);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    extra = g_strdup_printf("-d invalid_mem -D %s", path);
    s = start(extra);
    g_assert_true(g_file_get_contents(path, &found, NULL, NULL));
    g_assert_null(strstr(found, "Invalid"));
    g_free(found);

    for (unsigned i = 0; i < ARRAY_SIZE(holes); i++) {
        g_autofree char *needle = NULL;

        qtest_readq(s, PI(0, holes[i]));
        /* The log names the offset inside the PI region, in capitals. */
        needle = g_strdup_printf("Invalid read at addr 0x%" PRIX64
                                 ", size 8, region 'sgi-bedrock-pi', "
                                 "reason: rejected", holes[i]);
        g_assert_true(g_file_get_contents(path, &found, NULL, NULL));
        g_assert_nonnull(strstr(found, needle));
        g_free(found);
    }

    /*
     * The twelve registers are accepted: no further access is logged. The
     * log keeps the hole entries, so count them rather than looking for none.
     */
    g_assert_true(g_file_get_contents(path, &found, NULL, NULL));
    n_before = g_strv_length(g_strsplit(found, "Invalid", 0));
    g_free(found);
    for (unsigned pi = 0; pi < 2; pi++) {
        qtest_readq(s, PI(pi, PERF_CNTL_A));
        qtest_readq(s, PI(pi, PERF_CNTR1_A));
        qtest_readq(s, PI(pi, PERF_CNTL_B));
        qtest_readq(s, PI(pi, PERF_CNTR1_B));
    }
    g_assert_true(g_file_get_contents(path, &found, NULL, NULL));
    g_assert_cmpuint(g_strv_length(g_strsplit(found, "Invalid", 0)), ==,
                     n_before);
    g_free(found);
    qtest_quit(s);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/*
 * The graphics interrupt counter (SN1 hubpi.h): it counts while the
 * credit counter is at or below zero, sends the graphics interrupt,
 * pending bit 1 + slot, when it reaches the compare and is loaded with the
 * compare then; it is zeroed when the credit counter rises above the bias
 * and replaced by a software write. The model counts at 1.25 MHz whatever
 * the real-time counter's rate, and only below a nonzero bias, its choices:
 * a slot out of reset, credits and bias zero, never interrupts.
 */
static void test_gfx_interrupt_counter(void)
{
    QTestState *s = start("");

    /* Timers run only while the machine does; qtest still owns the clock. */
    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    qtest_writeq(s, PI(0, GFX_INT_COMPARE(1)), 100);
    qtest_clock_step(s, 1000 * RT_TICK_PROM_NS);
    g_assert_cmpuint(qtest_readq(s, PI(0, GFX_INT_COUNT(1))), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 0);

    qtest_writeq(s, PI(0, GFX_BIAS(1)), 5);
    qtest_writeq(s, PI(0, GFX_INT_COMPARE(1)), 100);
    qtest_writeq(s, PI(0, GFX_CREDIT(1)), 1);
    qtest_clock_step(s, 1000 * RT_TICK_PROM_NS);
    g_assert_cmpuint(qtest_readq(s, PI(0, GFX_INT_COUNT(1))), ==, 0);

    /* At zero credits it counts, one per tick. */
    qtest_writeq(s, PI(0, GFX_CREDIT(1)), 0);
    qtest_clock_step(s, 40 * RT_TICK_PROM_NS);
    g_assert_cmpuint(qtest_readq(s, PI(0, GFX_INT_COUNT(1))), ==, 40);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 0);
    qtest_clock_step(s, 60 * RT_TICK_PROM_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 4);
    g_assert_cmpuint(qtest_readq(s, PI(0, GFX_INT_COUNT(1))), ==, 100);

    /* Loaded with the compare: no second interrupt for a while. */
    qtest_writeq(s, PI(0, PENDING_MODIFY), 2);
    qtest_clock_step(s, 1000 * RT_TICK_PROM_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 0);

    /* Software zeroes it, as the kernel's handler does: it counts again. */
    qtest_writeq(s, PI(0, GFX_INT_COUNT(1)), 0);
    qtest_clock_step(s, 100 * RT_TICK_PROM_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 4);
    qtest_writeq(s, PI(0, PENDING_MODIFY), 2);

    /* Credits above the bias zero it and stop it. */
    qtest_writeq(s, PI(0, GFX_INT_COUNT(1)), 0);
    qtest_clock_step(s, 30 * RT_TICK_PROM_NS);
    qtest_writeq(s, PI(0, GFX_CREDIT(1)), 6);
    g_assert_cmpuint(qtest_readq(s, PI(0, GFX_INT_COUNT(1))), ==, 0);
    qtest_clock_step(s, 1000 * RT_TICK_PROM_NS);
    g_assert_cmpuint(qtest_readq(s, PI(0, GFX_INT_COUNT(1))), ==, 0);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 0);

    /* Slot A is its own: bit 1. */
    qtest_writeq(s, PI(0, GFX_BIAS(0)), 1);
    qtest_writeq(s, PI(0, GFX_INT_COMPARE(0)), 10);
    qtest_writeq(s, PI(0, GFX_CREDIT(0)), 0);
    qtest_clock_step(s, 10 * RT_TICK_PROM_NS);
    g_assert_cmphex(qtest_readq(s, PI(0, PENDING_0)) & 6, ==, 2);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn1/bedrock-pi/cpu-number-fallback",
                   test_cpu_number_fallback);
    qtest_add_func("sn1/bedrock-pi/identity-storage-width",
                   test_identity_storage_and_width);
    qtest_add_func("sn1/bedrock-pi/processor-presence",
                   test_processor_presence);
    qtest_add_func("sn1/bedrock-pi/sparse-processor-presence",
                   test_sparse_processor_presence);
    qtest_add_func("sn1/bedrock-pi/invalid-processor-masks",
                   test_invalid_processor_masks);
    qtest_add_func("sn1/bedrock-pi/initial-enable-rejects-empty-slot",
                   test_initial_enable_rejects_empty_slot);
    qtest_add_func("sn1/bedrock-pi/sparse-irq-and-nmi-slots",
                   test_sparse_irq_and_nmi_slots);
    qtest_add_func("sn1/bedrock-pi/main-power-lowers-the-lines",
                   test_main_power_lowers_the_lines);
    qtest_add_func("sn1/bedrock-pi/redundant-lowers-not-driven",
                   test_redundant_lowers_are_not_driven);
    qtest_add_func("sn1/bedrock-pi/pending-reflection",
                   test_pending_modify_and_reflection);
    qtest_add_func("sn1/bedrock-pi/coherency-pending",
                   test_coherency_pending);
    qtest_add_func("sn1/bedrock-pi/coherency-pending-source-region",
                   test_coherency_pending_source_region);
    qtest_add_func("sn1/bedrock-pi/masks-remap-isolation",
                   test_masks_remap_and_isolation);
    qtest_add_func("sn1/bedrock-pi/power-on-values", test_power_on_values);
    qtest_add_func("sn1/bedrock-pi/local-reset", test_local_reset);
    qtest_add_func("sn1/bedrock-pi/error-capture-registers",
                   test_error_capture_registers);
    qtest_add_func("sn1/bedrock-pi/request-buffer-timeout",
                   test_request_buffer_timeout);
    qtest_add_func("sn1/bedrock-pi/nmi", test_nmi);
    qtest_add_func("sn1/bedrock-pi/error-pending-survives-reset",
                   test_error_pending_survives_reset);
    qtest_add_func("sn1/bedrock-pi/real-time-comparators",
                   test_real_time_comparators);
    qtest_add_func("sn1/bedrock-pi/real-time-compare-stored-equal",
                   test_real_time_compare_stored_equal_matches_at_once);
    qtest_add_func("sn1/bedrock-pi/local-control-stops-counters",
                   test_local_control_stops_and_restarts_counters);
    qtest_add_func("sn1/bedrock-pi/counter-rate-follows-maximum-count",
                   test_counter_rate_follows_maximum_count);
    qtest_add_func("sn1/bedrock-pi/held-counter-compares",
                   test_held_counter_compares_match_after_the_restart);
    qtest_add_func("sn1/bedrock-pi/local-block-reset-restarts-counters",
                   test_local_block_reset_restarts_held_counters);
    qtest_add_func("sn1/bedrock-pi/reset-returns-counters-to-running",
                   test_reset_returns_held_counters_to_running);
    qtest_add_func("sn1/bedrock-pi/real-time-compare-tick-edge",
                   test_real_time_compare_at_tick_edge);
    qtest_add_func("sn1/bedrock-pi/rt-counter-access-width",
                   test_rt_counter_access_width);
    qtest_add_func("sn1/bedrock-pi/profile-counter-wrap",
                   test_profile_and_counter_wrap);
    qtest_add_func("sn1/bedrock-pi/timer-reset-model",
                   test_timer_reset_model);
    qtest_add_func("sn1/bedrock-pi/unpowered-migrates-with-lines-low",
                   test_unpowered_migrates_with_lines_low);
    qtest_add_func("sn1/bedrock-pi/migration-recomputes-outputs",
                   test_migration_recomputes_outputs);
    qtest_add_func("sn1/bedrock-pi/migration-counter-phase",
                   test_migration_preserves_counter_phase);
    qtest_add_func("sn1/bedrock-pi/cpu-enable-lines", test_cpu_enable_lines);
    qtest_add_func("sn1/bedrock-pi/perf-registers", test_perf_registers);
    qtest_add_func("sn1/bedrock-pi/perf-block-holes", test_perf_block_holes);
    qtest_add_func("sn1/bedrock-pi/gfx-interrupt-counter",
                   test_gfx_interrupt_counter);
    qtest_add_func("sn1/bedrock-pi/cpu-enable-migration",
                   test_cpu_enable_migration);
    return g_test_run();
}
