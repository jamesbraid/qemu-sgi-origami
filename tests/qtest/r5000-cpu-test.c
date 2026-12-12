/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Functional CPU policy, exercised by original synthetic instructions. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-wait.h"
#include "sgi-migrate.h"
#include "sgi-launch.h"

#define MAILBOX 0x1000
#define R5000_FIXTURE "R5000,x-r5000-ec=3,x-r5000-ep=5"
#define RM5271_FIXTURE "RM5271,x-r5000-ec=3,x-r5000-ep=5"

/*
 * Cause bits 15:10 follow the hardware interrupt lines. Malta's PIIX4 timer
 * pulses IRQ0 on the interrupt controller, nothing masks it, and the line
 * reaches Cause bit 10 once the guest has run long enough, so a Cause
 * value is compared without these bits.
 */
#define CAUSE_EXTERNAL_IP 0xfc00u
#define CONFIG_RO 0x3551e6f0u

/* The CPUs sharing these tests; run_case() selects one per test. */
typedef struct Variant {
    const char *name;
    const char *cpu;
    const char *fixture;
    uint32_t prid;
    uint32_t fcr0;
} Variant;

static const Variant variants[] = {
    { "r5000", "R5000", R5000_FIXTURE, 0x2321, 0x2310 },
    { "rm5271", "RM5271", RM5271_FIXTURE, 0x28a0, 0x28a0 },
};
static const Variant *cur = &variants[0];
#define FIXTURE (cur->fixture)

static char *image_path;
static uint32_t program[256];
static unsigned int length;
static unsigned int next_code;

static void emit(uint32_t instruction)
{
    g_assert_cmpuint(length, <, G_N_ELEMENTS(program));
    program[length++] = instruction;
}

static void constant(unsigned int reg, uint32_t value)
{
    emit(0x3c000000 | reg << 16 | value >> 16);
    emit(0x34000000 | reg << 21 | reg << 16 | (value & 0xffff));
}

static void constant64(unsigned int reg, uint64_t value)
{
    emit(0x34000000 | reg << 16 | (value >> 48));
    for (int shift = 32; shift >= 0; shift -= 16) {
        emit(reg << 16 | reg << 11 | 16 << 6 | 0x38); /* dsll */
        emit(0x34000000 | reg << 21 | reg << 16 |
             ((value >> shift) & 0xffff));
    }
}

static void cp0_read(unsigned int reg, unsigned int offset)
{
    emit(0x40080000 | reg << 11); /* mfc0 t0, reg */
    emit(0xaf480000 | offset);   /* sw t0, offset(k0) */
}

static void cp0_write(unsigned int reg, uint32_t value)
{
    constant(8, value);
    emit(0x40880000 | reg << 11); /* mtc0 t0, reg */
    for (unsigned int i = 0; i < 4; i++) {
        emit(0);
    }
}

static void submit(QTestState *qts)
{
    uint8_t bytes[sizeof(program)];

    for (unsigned int i = 0; i < length; i++) {
        stl_be_p(bytes + i * 4, program[i]);
    }
    qtest_memwrite(qts, next_code, bytes, length * 4);
    qtest_writel(qts, MAILBOX + 4, 0);
    qtest_writel(qts, MAILBOX, 0xa0000000 | next_code);
    next_code += 0x1000;
    length = 0;
}

static void execute(QTestState *qts)
{
    SgiWait wait;

    emit(0x03e00008); /* jr ra */
    emit(0);
    submit(qts);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "synthetic instruction completion");
    while (!qtest_readl(qts, MAILBOX + 4)) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_qmp_eventwait(qts, "STOP");
}

static void wait_entry(QTestState *qts, uint32_t old)
{
    SgiWait wait;

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "R5000 reset-vector entry");
    while (qtest_readl(qts, MAILBOX + 8) == old) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_qmp_eventwait(qts, "STOP");
}

static QTestState *start_stopped(const char *cpu, const char *extra)
{
    g_autofree char *quoted = g_shell_quote(image_path);
    QTestState *qts = qtest_initf("-M malta -m 64M -cpu %s -bios %s "
        "-nic none -accel tcg -S "
        "-device mips-cpu-exception-fixture,id=reset-fixture,"
        "attribute-probe-base=0x1e000000,upper-probe-base=0xffffff000 %s",
        cpu, quoted, extra);

    next_code = 0x4000;
    length = 0;
    return qts;
}

typedef struct CpuPoolEntry {
    char *cpu;
    QTestState *qts;
} CpuPoolEntry;

#define CPU_POOL_MAX 8
static CpuPoolEntry cpu_pool[CPU_POOL_MAX];
static unsigned cpu_pool_len;

static QTestState *start_fresh(const char *cpu)
{
    QTestState *qts = start_stopped(cpu, "");

    wait_entry(qts, 0);
    return qts;
}

static QTestState *start(const char *cpu)
{
    static const uint8_t zero[0x100];

    for (unsigned i = 0; i < cpu_pool_len; i++) {
        if (strcmp(cpu_pool[i].cpu, cpu) == 0) {
            QTestState *qts = cpu_pool[i].qts;

            next_code = 0x4000;
            length = 0;
            qtest_memwrite(qts, MAILBOX, zero, sizeof(zero));
            qtest_system_reset(qts);
            wait_entry(qts, 0);
            return qts;
        }
    }
    if (cpu_pool_len < CPU_POOL_MAX) {
        QTestState *qts = start_fresh(cpu);

        cpu_pool[cpu_pool_len++] = (CpuPoolEntry){
            .cpu = g_strdup(cpu),
            .qts = qts,
        };
        return qts;
    }
    return start_fresh(cpu);
}

static void finish(QTestState *qts)
{
    for (unsigned i = 0; i < cpu_pool_len; i++) {
        if (cpu_pool[i].qts == qts) {
            return;
        }
    }
    qtest_quit(qts);
}

static void cpu_pool_cleanup(void)
{
    for (unsigned i = 0; i < cpu_pool_len; i++) {
        qtest_quit(cpu_pool[i].qts);
        g_free(cpu_pool[i].cpu);
    }
    cpu_pool_len = 0;
}

static void test_reset(void)
{
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < 2; i++) {
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x20), ==, 0x00400004);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x24), ==, CONFIG_RO | 2);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x28), ==, cur->prid);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x2c), ==, 0);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x30), <=, 47);
        cp0_write(12, 0x24400004); /* CU1 and FR, preserving kernel/ERL. */
        emit(0x44480000); /* cfc1 t0, fcr0 */
        emit(0xaf480034);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x34), ==, cur->fcr0);
        cp0_write(16, 0xffffffff);
        execute(qts);
        qtest_system_reset(qts);
        wait_entry(qts, i + 1);
    }
    finish(qts);
}

static void test_config(void)
{
    static const uint32_t writes[] = {
        0, 0xffffffff, 1, 2, 3, 4, 5, 6, 7, 0x1000, 0x80000008,
        0x7fffefe0,
    };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(writes); i++) {
        cp0_write(16, writes[i]);
        cp0_read(16, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==,
                        CONFIG_RO | (writes[i] & 0x1007));
    }
    finish(qts);
}

static void test_immutable_modes(void)
{
    static const char *names[] = { "x-r5000-ec", "x-r5000-ep" };
    QTestState *qts = start(FIXTURE);
    g_autoptr(QDict) cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    QDict *cpu = qobject_to(QDict,
        qlist_peek(qdict_get_qlist(cpus, "return")));

    for (unsigned int i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autoptr(QDict) reply = qtest_qmp(qts,
            "{'execute':'qom-set','arguments':{'path':%s,"
            "'property':%s,'value':0}}", qdict_get_str(cpu, "qom-path"),
            names[i]);

        g_assert_nonnull(qdict_get_qdict(reply, "error"));
    }
    qtest_system_reset(qts);
    wait_entry(qts, 1);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x24), ==, CONFIG_RO | 2);
    finish(qts);
}

static void test_kseg0_attributes(void)
{
    static const uint32_t modes[] = { 2, 3, 2, 3 };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(modes); i++) {
        cp0_write(16, modes[i]);
        constant(9, 0x9e000000);
        emit(0x8d280000);
        emit(0xaf480040);
        execute(qts);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x40), ==, modes[i]);
    }
    finish(qts);
}

/* A MIPS II+ core annuls the delay slot of a not-taken BGEZL. */
static void test_bgezl_annuls(void)
{
    QTestState *qts = start(FIXTURE);

    emit(0x2408fffe); /* addiu t0, zero, -2 */
    emit(0x05030002); /* bgezl t0, +2: not taken */
    emit(0x21080001); /* addi t0, t0, 1: annulled */
    emit(0x21080001);
    emit(0xaf480040);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0xffffffff);
    finish(qts);
}

static uint64_t property(QTestState *qts, const char *path, const char *name)
{
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        path, name);

    g_assert_true(qdict_haskey(reply, "return"));
    return qdict_get_int(reply, "return");
}

static void test_timer(void)
{
    QTestState *qts = start(FIXTURE);
    unsigned int loop;

    cp0_write(12, 0); /* Pending IP7 must remain observable while masked. */
    cp0_write(9, 0xfffffff0);
    cp0_write(11, 0x00400000);
    loop = length;
    emit(0x40086800); /* mfc0 t0, Cause */
    emit(0x31098000); /* andi t1, t0, IP7 */
    emit(0x11200000 | ((loop - length - 1) & 0xffff));
    emit(0);
    cp0_read(13, 0x40);
    cp0_read(9, 0x44);
    cp0_write(11, 0x80000000);
    cp0_read(13, 0x48);
    cp0_read(12, 0x4c);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & 0x8000, ==, 0x8000);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), >=, 0x00400000);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), <, 0x80000000);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48) & 0x8000, ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x4c), ==, 0);
    finish(qts);
}

static void test_status(void)
{
    QTestState *qts = start(FIXTURE);

    /* Keep kernel access while testing reserved diagnostic positions. */
    cp0_write(12, 0xffffffff & ~0x18u);
    cp0_read(12, 0x40);
    cp0_write(12, 0x00400004);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0xf653ffe7);
    cp0_write(13, 0x300);
    cp0_read(13, 0x40);
    cp0_write(12, 0x0040ff04);
    cp0_read(13, 0x44);
    cp0_read(12, 0x48);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & 0x300, ==, 0x300);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44) & 0x300, ==, 0x300);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48), ==, 0x0040ff04);
    finish(qts);
}

static void test_external_pending(void)
{
    QTestState *qts = start(FIXTURE);

    for (unsigned int line = 0; line < 6; line++) {
        uint32_t pending = 1 << (line + 10);

        qtest_set_irq_in(qts, "/machine/peripheral/reset-fixture",
                         "external-irq", line, 1);
        cp0_write(12, 0x00400004); /* ERL, with every IM bit clear. */
        cp0_read(13, 0x40);
        cp0_write(12, 0x00400004 | pending);
        cp0_read(13, 0x44);
        cp0_read(12, 0x48);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & pending, ==,
                        pending);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44) & pending, ==,
                        pending);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48), ==,
                        0x00400004 | pending);
        qtest_set_irq_in(qts, "/machine/peripheral/reset-fixture",
                         "external-irq", line, 0);
        cp0_read(13, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & pending, ==, 0);
    }
    finish(qts);
}

/* The R5000 has no Cause IV: interrupts must keep the general vector. */
static void test_cause_vector(void)
{
    const char *fixture = "/machine/peripheral/reset-fixture";
    QTestState *qts = start(FIXTURE);
    SgiWait wait;
    uint32_t resume;

    qtest_writel(qts, MAILBOX + 0x40, 0xffffffff);
    qtest_writel(qts, MAILBOX + 0xb0, 0);
    cp0_write(13, 0x00c00000);
    cp0_read(13, 0x40);
    cp0_write(12, 0x00402001); /* BEV, IM5 (Cause bit 13), IE; kernel */
    resume = 0xa0000000 | (next_code + (length + 2) * 4);
    qtest_writel(qts, MAILBOX + 0xa0, resume);
    emit(0x1000ffff); /* b . */
    emit(0);
    emit(0x03e00008); /* jr ra */
    emit(0);
    submit(qts);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "R5000 Cause read-back");
    while (qtest_readl(qts, MAILBOX + 0x40) == 0xffffffff) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_set_irq_in(qts, fixture, "external-irq", 3, 1);
    sgi_wait_start(&wait, "R5000 interrupt at the general vector");
    while (qtest_readl(qts, MAILBOX + 0xb0) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_set_irq_in(qts, fixture, "external-irq", 3, 0);
    while (!qtest_readl(qts, MAILBOX + 4)) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_qmp_eventwait(qts, "STOP");
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & 0x00c00000, ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0);
    finish(qts);
}

static void test_count_divider(void)
{
    QTestState *qts = qtest_initf("-M malta -m 64M -cpu %s -S", FIXTURE);
    g_autoptr(QDict) cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    QDict *cpu = qobject_to(QDict,
        qlist_peek(qdict_get_qlist(cpus, "return")));
    const char *path = qdict_get_str(cpu, "qom-path");
    g_autofree char *input = g_strdup_printf("%s/clk-in", path);
    g_autofree char *count = g_strdup_printf("%s/clk-count", path);
    uint64_t input_period = property(qts, input, "qtest-clock-period");
    uint64_t count_period = property(qts, count, "qtest-clock-period");

    /* Malta supplies 320 MHz; the CPU policy divides that input by two. */
    g_assert_cmpuint(input_period, >, 0);
    g_assert_cmpuint(count_period, ==, input_period * 2);
    finish(qts);
}

static void test_migration(gconstpointer opaque)
{
    static const struct {
        const char *source;     /* NULL: start the R4000 reference */
        const char *destination;
        bool refused;
    } cases[] = {
        { R5000_FIXTURE, R5000_FIXTURE, false },
        { R5000_FIXTURE, "R5000,x-r5000-ec=0,x-r5000-ep=5", true },
        { NULL, R5000_FIXTURE, true },
        { R5000_FIXTURE, "R5000,x-r5000-ec=3,x-r5000-ep=0", true },
        { RM5271_FIXTURE, RM5271_FIXTURE, false },
        { RM5271_FIXTURE, "RM5271,x-r5000-ec=0,x-r5000-ep=5", true },
        { RM5271_FIXTURE, R5000_FIXTURE, true },
        { R5000_FIXTURE, RM5271_FIXTURE, true },
    };
    unsigned int variant = GPOINTER_TO_INT(opaque);
    bool mismatch = cases[variant].refused;
    g_autofree char *dir = g_dir_make_tmp("r5000-migration-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "state.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *incoming = g_strdup_printf("-incoming %s", uri);
    QTestState *from;
    QTestState *to;

    if (cases[variant].source) {
        from = start_fresh(cases[variant].source);
    } else {
        from = start_stopped("R4000", "");
    }
    to = start_stopped(cases[variant].destination, incoming);

    if (cases[variant].source) {
        cp0_write(16, 0x1005);
        cp0_read(16, 0x40);
        execute(from);
    }

    if (mismatch) {
        SgiWait wait;

        qtest_set_expected_status(to, 1);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        sgi_wait_start(&wait, "refused R5000 mode mismatch migration");
        while (qtest_probe_child(to)) {
            sgi_wait_pause(&wait, 1000);
        }
    } else {
        sgi_migrate_stopped(from, uri);
        sgi_wait_migration(to, "completed");
        cp0_read(16, 0x40);
        execute(to);
        g_assert_cmphex(qtest_readl(to, MAILBOX + 0x40), ==,
                        CONFIG_RO | 0x1005);
        qtest_system_reset(to);
        wait_entry(to, 1);
        g_assert_cmphex(qtest_readl(to, MAILBOX + 0x24), ==, CONFIG_RO | 2);
    }
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(socket);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_invalid_modes(void)
{
    static const struct {
        const char *cpu;
        const char *error;
    } cases[] = {
        { "%s", "x-r5000-ec must be explicitly supplied" },
        { "%s,x-r5000-ep=0", "x-r5000-ec must be explicitly supplied" },
        { "%s,x-r5000-ec=0", "x-r5000-ep must be explicitly supplied" },
        { "%s,x-r5000-ec=7,x-r5000-ep=0", "x-r5000-ec must be in 0..6" },
        { "%s,x-r5000-ec=0,x-r5000-ep=9", "x-r5000-ep must be in 0..8" },
    };

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *cpu = g_strdup_printf(cases[i].cpu, cur->cpu);
        const char *args[] = { qtest_qemu_binary(NULL), "-M", "malta",
            "-cpu", cpu, "-display", "none", "-S", NULL };
        g_autofree char *error = NULL;
        int status;

        g_assert_true(sgi_spawn_refused((char **)args, 0, NULL, &error,
                                        &status, NULL));
        g_assert_false(g_spawn_check_exit_status(status, NULL));
        g_test_message("%s: %s", cpu, error);
        g_assert_nonnull(strstr(error, cases[i].error));
    }
}

static void test_legal_modes(void)
{
    static const struct { unsigned int ec, ep; } modes[] = {
        { 0, 0 }, { 6, 8 }, { 1, 7 },
    };

    for (unsigned int i = 0; i < G_N_ELEMENTS(modes); i++) {
        g_autofree char *cpu = g_strdup_printf(
            "%s,x-r5000-ec=%u,x-r5000-ep=%u", cur->cpu, modes[i].ec,
            modes[i].ep);
        QTestState *qts = start(cpu);

        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x24), ==,
                        0x0051e6f2 | modes[i].ec << 28 | modes[i].ep << 24);
        finish(qts);
    }
}

static void test_warm_reset(gconstpointer opaque)
{
    bool nmi = GPOINTER_TO_INT(opaque);
    QTestState *qts = start(FIXTURE);
    g_autoptr(QDict) cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    QDict *cpu = qobject_to(QDict,
        qlist_peek(qdict_get_qlist(cpus, "return")));
    uint8_t loop[16];
    uint32_t resume;
    const uint64_t fpr = UINT64_C(0x0123456789abcdef);
    const uint64_t hi = UINT64_C(0x23456789abcdef01);
    const uint64_t lo = UINT64_C(0x3456789abcdef012);
    const uint64_t s0 = UINT64_C(0x456789abcdef0123);
    const uint64_t s1 = UINT64_C(0x56789abcdef01234);

    /* Seed a real delay-slot Break exception, including the read-only BD. */
    cp0_write(12, 0x24400000);
    cp0_write(11, 0x80000000);
    cp0_write(13, 0x300);
    resume = 0xa0000000 | (next_code + (length + 2) * 4);
    qtest_writel(qts, MAILBOX + 0xa0, resume);
    emit(0x10000001);
    emit(0x0000000d); /* break in the delay slot */
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & ~CAUSE_EXTERNAL_IP, ==,
                    0x80000324);

    /* The user loop and another live mapping must survive the warm entry. */
    for (unsigned int i = 0; i < 2; i++) {
        uint32_t phys = 0x200000 + i * 0x100000;

        cp0_write(0, i);
        cp0_write(10, 0x400000 + i * 0x200000);
        cp0_write(2, (phys >> 6) | 0x1f);
        cp0_write(3, ((phys + 0x1000) >> 6) | 0x1f);
        emit(0x42000002);
    }
    cp0_write(16, 0x1003);
    cp0_write(6, 47);
    cp0_write(14, 0x12345678);
    cp0_write(17, 0x89abcdef);
    constant64(8, hi);
    emit(0x01000011); /* mthi t0 */
    constant64(8, lo);
    emit(0x01000013); /* mtlo t0 */
    constant64(8, fpr);
    emit(0x44a85000); /* dmtc1 t0,f10 */
    constant(8, 0x02800003);
    emit(0x44c8f800); /* ctc1 t0,FCR31: conditions and rounding only */
    constant64(16, s0);
    constant64(17, s1);
    cp0_write(30, 0x400000);
    cp0_write(12, 0x24430014); /* CU1/FR, CE/DE, user KSU, ERL, XX=0. */
    emit(0x42000018); /* eret through ErrorEPC, preserving ordinary EPC */
    emit(0);
    submit(qts);
    /* Seed the diagnostic after ERET, which changes common QEMU LL state. */
    stl_be_p(loop, 0x3c080060);     /* t0 = mapped 0x00600000 */
    stl_be_p(loop + 4, 0xc1090000); /* ll t1,0(t0): physical 0x00300000 */
    stl_be_p(loop + 8, 0x1000ffff); /* branch to itself */
    stl_be_p(loop + 12, 0);
    qtest_memwrite(qts, 0x200000, loop, sizeof(loop));
    qtest_writel(qts, 0x300000, 0xfeed1234);
    qtest_qmp_assert_success(qts,
        "{'execute':'x-mips-debug-breakpoint','arguments':"
        "{'cpu-index':0,'pc':4194316}}");
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_qmp_eventwait(qts, "STOP");
    qtest_qmp_assert_success(qts,
        "{'execute':'x-mips-debug-breakpoint','arguments':"
        "{'cpu-index':0,'pc':4194316,'remove':true}}");
    qtest_writel(qts, MAILBOX + 0xb4, 0);
    if (nmi) {
        qtest_set_irq_in(qts, qdict_get_str(cpu, "qom-path"), "nmi", 0, 1);
        qtest_set_irq_in(qts, qdict_get_str(cpu, "qom-path"), "nmi", 0, 0);
    } else {
        qtest_set_irq_in(qts, "/machine/peripheral/reset-fixture",
                         "soft-reset", 0, 1);
        qtest_set_irq_in(qts, "/machine/peripheral/reset-fixture",
                         "soft-reset", 0, 0);
    }
    wait_entry(qts, 1);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x20), ==, 0x24530014);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x24), ==, CONFIG_RO | 0x1003);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x2c), ==, 47);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0xb4), ==, 1);
    cp0_read(13, 0x44);
    cp0_read(17, 0x48);
    emit(0x4448f800); emit(0xaf48004c); /* FCR31 */
    emit(0x40287000); emit(0xff4800c8); /* ordinary EPC */
    emit(0x44285000); emit(0xff4800d0); /* f10 */
    emit(0x4028f000); emit(0xff4800d8); /* ErrorEPC */
    emit(0x00004010); emit(0xff4800e0); /* HI */
    emit(0x00004012); emit(0xff4800e8); /* LO */
    emit(0xff5000f0); emit(0xff5100f8); /* s0, s1 */
    /* Select mapped kuseg after checking retention. */
    cp0_write(12, 0x24430000);
    constant(9, 0x600000);
    emit(0x8d280000); emit(0xaf480040);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0xfeed1234);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44) & ~CAUSE_EXTERNAL_IP, ==,
                    0x80000324);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48), ==, 0x30000);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x4c), ==, 0x02800003);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xc8), ==, 0x12345678);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xd0), ==, fpr);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xd8), ==, 0x400008);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xe0), ==, hi);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xe8), ==, lo);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xf0), ==, s0);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xf8), ==, s1);
    finish(qts);
}

static void test_tlb(void)
{
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < 48; i++) {
        uint32_t phys = 0x100000 + i * 0x2000;

        qtest_writel(qts, phys, 0x12340000 | i);
        qtest_writel(qts, phys + 0x1000, 0x56780000 | i);
        cp0_write(0, i);
        cp0_write(10, 0x400000 + i * 0x2000);
        cp0_write(2, (phys >> 6) | 0x1f);
        cp0_write(3, ((phys + 0x1000) >> 6) | 0x1f);
        emit(0x42000002); /* tlbwi */
        execute(qts);
    }
    cp0_write(16, 3); /* K0 changes must retain architectural TLB entries. */
    cp0_write(12, 0); /* kuseg must now use the architectural TLB. */
    execute(qts);
    for (unsigned int i = 0; i < 48; i++) {
        constant(9, 0x400000 + i * 0x2000);
        emit(0x8d280000); /* lw t0, 0(t1) */
        emit(0xaf480040);
        emit(0x8d281000); /* lw t0, 4096(t1) */
        emit(0xaf480044);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0x12340000 | i);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0x56780000 | i);
    }
    cp0_write(10, 0x45e000);
    emit(0x42000008); /* tlbp */
    cp0_read(0, 0x40);
    cp0_write(0, 48); /* An out-of-range index must not select slot 48. */
    cp0_read(0, 0x44);
    cp0_write(6, 47);
    cp0_read(1, 0x48);
    execute(qts);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x40), ==, 47);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 47);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x48), ==, 47);
    for (unsigned int bits = 0; bits <= 12; bits += 2) {
        uint32_t mask = ((1u << bits) - 1) << 13;

        cp0_write(5, mask);
        cp0_read(5, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, mask);
    }
    cp0_write(5, 0x80006000);
    cp0_read(5, 0x40);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0x6000);
    cp0_write(5, 0x2000); /* Unlisted field pattern: selected 4 KiB policy. */
    cp0_read(5, 0x40);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0);
    cp0_write(5, 0xa000); /* A non-contiguous field pattern is also unlisted. */
    cp0_read(5, 0x40);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0);
    cp0_write(2, 0xffffffff);
    cp0_read(2, 0x44);
    cp0_write(5, 0xffffffff);
    cp0_read(5, 0x40);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0x01ffe000);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0x3fffffff);
    finish(qts);
}

static void test_mips4(void)
{
    QTestState *qts = start(FIXTURE);
    static const uint32_t functions[] = { 0x20, 0x28, 0x30, 0x38 };
    static const uint32_t expected[] = {
        0x40e00000, 0x40a00000, 0xc0e00000, 0xc0a00000,
    };

    cp0_write(12, 0x24400004);
    constant(8, 0x3f800000); /* 1.0 */
    emit(0x44880000);       /* mtc1 t0, f0 */
    constant(8, 0x40000000); /* 2.0 */
    emit(0x44881000);       /* mtc1 t0, f2 */
    constant(8, 0x40400000); /* 3.0 */
    emit(0x44882000);       /* mtc1 t0, f4 */
    for (unsigned int i = 0; i < G_N_ELEMENTS(functions); i++) {
        /* COP1X fd=f6, fr=f0, fs=f2, ft=f4. */
        emit(0x4c000000 | 4 << 16 | 2 << 11 | 6 << 6 | functions[i]);
        emit(0x44083000); /* mfc1 t0, f6 */
        emit(0xaf480040 | i * 4);
    }
    constant(8, 0x12345678);
    constant(9, 1);
    constant(10, 0xabcdef01);
    emit(8 << 21 | 9 << 16 | 10 << 11 | 0x0b); /* movn t2,t0,t1 */
    emit(0xaf4a0050);
    constant(9, 0);
    emit(8 << 21 | 9 << 16 | 11 << 11 | 0x0a); /* movz t3,t0,t1 */
    emit(0xaf4b0054);
    constant(8, 1);
    emit(0x0008403c); /* dsll32 t0,t0,0 */
    emit(0xff480060); /* sd t0,96(k0) */
    constant(9, 0xa0001080);
    emit(0x4c000000 | 9 << 21 | 8 << 6); /* lwxc1 f8,t1(zero) */
    emit(0x44084000); /* mfc1 t0,f8 */
    emit(0xaf480058);
    constant(9, 0xa0001084);
    emit(0x4c000008 | 9 << 21 | 8 << 11); /* swxc1 f8,t1(zero) */
    qtest_writel(qts, MAILBOX + 0x80, 0x43210000);
    execute(qts);
    for (unsigned int i = 0; i < G_N_ELEMENTS(expected); i++) {
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40 + i * 4), ==,
                        expected[i]);
    }
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x50), ==, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x54), ==, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x58), ==, 0x43210000);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x84), ==, 0x43210000);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x60), ==, 1ULL << 32);
    finish(qts);
}

static void test_user_mips4(gconstpointer opaque)
{
    unsigned int mode = GPOINTER_TO_INT(opaque);
    bool enabled = mode & 1;
    bool supervisor = mode & 2;
    uint8_t code[8];
    QTestState *qts = start(FIXTURE);
    uint32_t resume;

    stl_be_p(code, supervisor ? 0x640a1234 : 0x0109500b);
    /* daddiu t2,zero,0x1234 in supervisor mode; movn t2,t0,t1 in user. */
    stl_be_p(code + 4, 0x0000000c); /* syscall returns to the kernel fixture */
    qtest_memwrite(qts, 0x200000, code, sizeof(code));
    cp0_write(0, 0);
    cp0_write(10, 0x400000);
    cp0_write(2, (0x200000 >> 6) | 0x1f);
    cp0_write(3, (0x201000 >> 6) | 0x1f);
    emit(0x42000002); /* tlbwi */
    cp0_write(14, 0x400000);
    cp0_write(12, (supervisor ? 0x0040000a : 0x00400012) |
               (enabled ? (supervisor ? 0x40 : 0x80000000u) : 0));
    constant(8, 0x12345678);
    constant(9, 1);
    constant(10, 0x11111111);
    resume = 0xa0000000 | (next_code + (length + 5) * 4);
    constant(11, resume);
    emit(0xaf4b00a0);
    emit(0x42000018); /* eret to the user mapping */
    emit(0);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==,
                    enabled ? 0x20 : 0x28);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0xa4), ==,
                    enabled ? (supervisor ? 0x1234 : 0x12345678) :
                              0x11111111);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0xb0), ==, 1);
    finish(qts);
}

static void test_address_exception(void)
{
    QTestState *qts = start(FIXTURE);
    uint32_t resume, fault_pc;

    cp0_write(12, 0x00400000);
    constant(9, 0xa0002001);
    resume = 0xa0000000 | (next_code + (length + 4) * 4);
    fault_pc = resume - 4;
    constant(11, resume);
    emit(0xaf4b00a0);
    emit(0x8d280000); /* misaligned lw t0,0(t1) */
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0x10);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x94), ==, 0xa0002001);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x98), ==, fault_pc);
    finish(qts);
}

static void test_register_masks(void)
{
    static const uint32_t lladdr[] = {
        0, 1, 0x7fffffff, 0x80000000, 0xffffffff,
    };
    QTestState *qts = start(FIXTURE);

    for (unsigned int bit = 0; bit < 32; bit++) {
        uint32_t value = 1u << bit;

        cp0_write(12, value | 4); /* ERL keeps the mask test in kernel. */
        cp0_read(12, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==,
                        (value & 0xf653ffffu) | 4);
    }
    for (unsigned int i = 0; i < 34; i++) {
        uint32_t value = i < 32 ? 1u << i : i == 32 ? 0 : 0xffffffff;
        uint32_t resume;

        cp0_write(12, 0x24400000); /* CU1/FR, BEV, kernel. */
        constant(8, value);
        emit(0x44c8f800); /* ctc1 t0,FCR31 */
        resume = 0xa0000000 | (next_code + length * 4);
        qtest_writel(qts, MAILBOX + 0xa0, resume);
        emit(0x4448f800); /* cfc1 t0,FCR31 */
        emit(0xaf480040);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==,
                        value & 0xff83ffffu);
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(lladdr); i++) {
        cp0_write(17, lladdr[i]);
        cp0_read(17, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, lladdr[i]);
    }
    constant64(8, UINT64_MAX);
    emit(0x40a88800); /* dmtc0 t0,LLAddr: high input bits are reserved. */
    cp0_read(17, 0x40);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0xffffffff);
    cp0_write(16, 3);
    constant(9, 0x80012340);
    emit(0xc1280000); /* ll t0,0(t1), used only for its diagnostic address. */
    cp0_read(17, 0x40);
    qtest_writel(qts, 0x12340, 0x12345678);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0x1234);
    finish(qts);
}

static void emit_cache(unsigned int op, unsigned int offset)
{
    emit(0xbd200000 | op << 16 | offset); /* cache op, offset(t1) */
}

/* Every CACHE op the stock PROM and kernel use must complete without a trap. */
static void test_cache_ops(void)
{
    static const unsigned int ops[] = {
        0x00, 0x01, 0x03, 0x04, 0x05, 0x07, 0x08, 0x09, 0x0b,
        0x10, 0x11, 0x13, 0x14, 0x15, 0x17, 0x19,
    };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(ops); i++) {
        cp0_write(28, 0xc0);
        cp0_write(29, 0);
        constant(9, 0x80000000);
        for (unsigned int line = 0; line < 3; line++) {
            emit_cache(ops[i], line * 0x20);
        }
        emit_cache(ops[i], 0x1fe0);
        qtest_writel(qts, MAILBOX + 0xa0,
                     0xa0000000 | (next_code + (length + 2) * 4));
        emit(0x24080001);
        emit(0xaf480040); /* reached only when no trap diverted the flow */
        qtest_writel(qts, MAILBOX + 0x40, 0);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 1);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    }
    finish(qts);
}

/* Index Store Tag then Index Load Tag: the model keeps no tag to return. */
static void test_cache_tag(void)
{
    static const unsigned int pairs[][2] = {
        { 0x08, 0x04 }, { 0x09, 0x05 }, { 0x0b, 0x07 }, /* I, D, S */
    };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(pairs); i++) {
        cp0_write(28, 0x5a5a5040);
        cp0_write(29, 0);
        constant(9, 0x80000000);
        emit_cache(pairs[i][0], 0x40);
        cp0_write(28, 0);
        emit_cache(pairs[i][1], 0x40);
        cp0_read(28, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0);
    }
    finish(qts);
}

/* A cached store is visible to an uncached read at once: caches are RAM. */
static void test_coherent_ram(void)
{
    QTestState *qts = start(FIXTURE);

    qtest_writel(qts, 0x10000, 0xdeadbeef);
    cp0_write(16, 3); /* KSEG0 cached */
    constant(9, 0x80010000);
    constant(10, 0xa0010000);
    constant(8, 0x12345678);
    emit(0x8d4b0000); /* lw t3, 0(t2): uncached, before the store */
    emit(0xaf4b0044);
    emit(0xad280000); /* sw t0, 0(t1): cached */
    emit(0x8d4b0000); /* lw t3, 0(t2): uncached, after the store */
    emit(0xaf4b0040);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0xdeadbeef);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0x12345678);
    finish(qts);
}

/* The PROM's first RAM use: tag 4 KiB at 0x80000000, then a stack fill. */
static void test_cache_early_ram(void)
{
    QTestState *qts = start(FIXTURE);

    cp0_write(29, 0);
    cp0_write(28, 0xc0);
    constant(9, 0x80000000);
    emit(0x240a0080); /* addiu t2, zero, 128 */
    emit_cache(0x09, 0);
    emit(0x25290020); /* addiu t1, t1, 32 */
    emit(0x254affff); /* addiu t2, t2, -1 */
    emit(0x1540fffc); /* bne t2, zero, loop */
    emit(0);
    constant(9, 0x80000000);
    emit(0x240a0400); /* addiu t2, zero, 1024 */
    emit(0xad2a0000); /* sw t2, 0(t1) */
    emit(0x25290004); /* addiu t1, t1, 4 */
    emit(0x254affff); /* addiu t2, t2, -1 */
    emit(0x1540fffc); /* bne t2, zero, loop */
    emit(0);
    execute(qts);
    for (unsigned int i = 0; i < 1024; i += 97) {
        g_assert_cmpuint(qtest_readl(qts, i * 4), ==, 1024 - i);
    }
    g_assert_cmpuint(qtest_readl(qts, 0xffc), ==, 1);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    finish(qts);
}

/* The PROM zeroes WatchLo and WatchHi once; neither write may log or trap. */
static void test_watch(void)
{
    g_autofree char *dir = g_dir_make_tmp("r5000-watch-XXXXXX", NULL);
    g_autofree char *log_path = g_build_filename(dir, "unimp.log", NULL);
    g_autofree char *quoted = g_shell_quote(log_path);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", quoted);
    g_autofree char *log = NULL;
    QTestState *qts = start_stopped(FIXTURE, extra);

    wait_entry(qts, 0);
    cp0_write(18, 0);
    cp0_write(19, 0);
    cp0_read(18, 0x40);
    cp0_read(19, 0x44);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    /* Nonzero writes keep the MIPS32 masks; a watched access is silent. */
    cp0_write(18, 0x1234567f);
    cp0_write(19, 0xffffffff);
    cp0_read(18, 0x48);
    cp0_read(19, 0x4c);
    cp0_write(18, 0x2007);
    constant(9, 0xa0002000);
    emit(0x8d2a0000); /* lw t2, 0(t1) */
    emit(0xad2a0000); /* sw t2, 0(t1) */
    emit(0x24080001);
    emit(0xaf480050);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48), ==, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x4c), ==, 0x40ff0ff8);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x50), ==, 1);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_null(strstr(log, "mtc0 invalid"));
    g_assert_null(strstr(log, "mfc0 invalid"));
    g_assert_cmpint(unlink(log_path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* SB is 32-byte secondary lines and FCR0 is nonzero, whatever Config writes. */
static void test_cache_identity(void)
{
    static const uint32_t writes[] = { 0, 0xffffffff };
    QTestState *qts = start(FIXTURE);

    g_assert_cmpuint(extract32(qtest_readl(qts, MAILBOX + 0x24), 22, 2),
                     ==, 1);
    for (unsigned int i = 0; i < G_N_ELEMENTS(writes); i++) {
        cp0_write(16, writes[i]);
        cp0_read(16, 0x40);
        cp0_write(12, 0x20400004 | i << 26); /* CU1 with FR clear, then set */
        emit(0x44480000); /* cfc1 t0, fcr0 */
        emit(0xaf480044);
        execute(qts);
        g_assert_cmpuint(extract32(qtest_readl(qts, MAILBOX + 0x40), 22, 2),
                         ==, 1);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, cur->fcr0);
    }
    finish(qts);
}

static void tlbp_read(QTestState *qts, uint32_t entryhi, unsigned int slot)
{
    cp0_write(10, entryhi);
    emit(0x42000008); /* tlbp */
    cp0_read(0, slot);
}

/* The refill handler probes, then writes a random entry only on a miss. */
static void test_tlb_refill(void)
{
    QTestState *qts = start(FIXTURE);

    cp0_write(5, 0);
    cp0_write(6, 0);
    for (unsigned int i = 0; i < 10; i++) {
        cp0_write(0, i);
        cp0_write(10, 0x200000 + i * 0x2000);
        cp0_write(2, 0x1f);
        cp0_write(3, 0x1f);
        emit(0x42000002); /* tlbwi */
        execute(qts);
    }
    cp0_write(6, 10);
    cp0_read(6, 0x40);
    execute(qts);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x40), ==, 10);
    for (unsigned int k = 0; k < 80; k++) {
        uint32_t hi = 0x800000 + k * 0x2000;

        cp0_write(0, 3); /* a stale Index must not leak into the probe */
        tlbp_read(qts, hi, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) >> 31, ==, 1);
        cp0_write(2, 0x1f);
        cp0_write(3, 0x1f);
        emit(0x42000006); /* tlbwr */
        cp0_read(1, 0x44);
        tlbp_read(qts, hi, 0x48);
        execute(qts);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), >=, 10);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), <=, 47);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x48), >=, 10);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x48), <=, 47);
    }
    for (unsigned int i = 0; i < 10; i++) {
        tlbp_read(qts, 0x200000 + i * 0x2000, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, i);
    }
    finish(qts);
}

static void test_physical_bound(void)
{
    QTestState *qts = start(FIXTURE);
    uint64_t beyond = UINT64_C(0x9000001000000000);
    uint32_t resume;

    cp0_write(12, 0x00400080); /* Kernel extended addressing. */
    constant64(9, UINT64_C(0x9000000ffffffffc));
    resume = 0xa0000000 | (next_code + (length + 1) * 4);
    qtest_writel(qts, MAILBOX + 0xa0, resume);
    emit(0x8d280000);
    emit(0xaf480040);
    execute(qts);
    /* The synthetic MMIO observer covers the last 4 KiB below 2^36. */
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x40), ==, 2);
    constant64(9, beyond);
    resume = 0xa0000000 | (next_code + (length + 1) * 4);
    qtest_writel(qts, MAILBOX + 0xa0, resume);
    emit(0x8d280000);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0x10);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0xc0), ==, beyond);
    finish(qts);
}

static void test_fp_admission(gconstpointer opaque)
{
    const char *cpu = opaque;
    bool r10000 = !strcmp(cpu, "R10000");
    static const struct {
        const char *name;
        uint32_t opcode;
        uint32_t condition;
        uint32_t result;
        bool r10k_unimplemented;
        bool compare;
        bool load;
        bool store;
        bool control;
    } cases[] = {
        { "movt",  0x46010091, 0, 0x3f800000, true },
        { "movz",  0x46090092, 0, 0x3f800000, true },
        { "movn",  0x46090093, 1, 0x3f800000, true },
        { "recip", 0x46000095, 0, 0x3f800000, true },
        { "rsqrt", 0x46000096, 0, 0x3f800000, true },
        { "compare-cc1", 0x46000132, 0, 0x40000000, true, true },
        { "madd",   0x4c0620a0, 0, 0x40e00000 },
        { "msub",   0x4c0620a8, 0, 0x40a00000 },
        { "nmadd",  0x4c0620b0, 0, 0xc0e00000 },
        { "nmsub",  0x4c0620b8, 0, 0xc0a00000 },
        { "lwxc1",  0x4d000080, 0, 0x40800000, false, false, true },
        { "swxc1",  0x4d000008, 0, 0x40000000, false, false, false, true },
        { "prefx",  0x4d00000f, 0, 0x40000000 },
        { "pref",   0xcd000000, 0, 0x40000000 },
        { "bc1-cc1", 0x45050001, 0, 0x40000000 },
        { "add-control", 0x46040080, 0, 0x40800000,
          false, false, false, false, true },
    };

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        for (unsigned int mode = 0; mode < 5; mode++) {
            bool usable = mode != 3;
            bool invalid = mode == 4;
            bool kernel = mode == 2;
            bool xx = mode == 1;
            bool admitted = kernel || xx || cases[i].control;
            uint32_t fcr31 = 0x00800000;
            uint32_t expected_cause;
            uint32_t expected_result = 0x40000000;
            uint32_t expected_memory = 0x40800000;
            uint32_t resume;
            uint8_t user[8];
            QTestState *qts;

            if ((mode == 3 && i != 1) ||
                (invalid && !cases[i].load && !cases[i].store)) {
                continue;
            }
            g_test_message("%s %s: mode %u", cpu, cases[i].name, mode);
            qts = start(cpu);
            stl_be_p(user, cases[i].opcode);
            stl_be_p(user + 4, 0x0000000c); /* syscall back to the fixture */
            qtest_memwrite(qts, 0x200000, user, sizeof(user));
            qtest_writel(qts, 0x300000, 0x40800000);
            cp0_write(12, 0x24400004);
            for (unsigned int n = 0; n < 2; n++) {
                uint32_t phys = 0x200000 + n * 0x100000;

                cp0_write(0, n);
                cp0_write(10, 0x400000 + n * 0x200000);
                cp0_write(2, (phys >> 6) | 0x1f);
                cp0_write(3, ((phys + 0x1000) >> 6) | 0x1f);
                emit(0x42000002);
            }
            constant(8, 0x3f800000); emit(0x44880000); /* f0=1 */
            constant(8, 0x40000000); emit(0x44881000); /* f2=2 */
            constant(8, 0x40400000); emit(0x44882000); /* f4=3 */
            constant(8, 0x40000000); emit(0x44883000); /* f6=2 */
            constant(8, fcr31); emit(0x44c8f800);
            cp0_read(8, 0xd0); /* Preserve the initial BadVAddr observation. */
            cp0_write(14, 0x400000);
            cp0_write(12, 0x04400002 | (usable ? 0x20000000 : 0) |
                       (kernel ? 0 : 0x10) | (xx ? 0x80000000u : 0));
            constant(8, invalid ? 0x80000001 : 0x600000);
            constant(9, cases[i].condition);
            constant(10, 0x11111111);
            resume = 0xa0000000 | (next_code + (length + 5) * 4);
            constant(11, resume);
            emit(0xaf4b00a0);
            emit(0x42000018);
            emit(0);
            /* Re-enable CU1 only after capturing any original refusal. */
            cp0_write(12, 0x24400000);
            emit(0x44081000); emit(0xaf480040); /* f2 */
            emit(0x4448f800); emit(0xaf480044); /* FCR31 */
            execute(qts);
            if (!usable) {
                expected_cause = 0x2c;
            } else if (admitted) {
                expected_cause = 0x20;
                if (cases[i].compare) {
                    fcr31 |= 0x02000000;
                }
            } else if (r10000 && cases[i].r10k_unimplemented) {
                expected_cause = 0x3c;
                fcr31 |= 0x00020000;
            } else {
                expected_cause = 0x28; /* Accepted functional R5000 refusal. */
            }
            if (usable && admitted) {
                expected_result = cases[i].result;
                if (cases[i].store) {
                    expected_memory = 0x3f800000;
                }
            }
            g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==,
                            expected_cause);
            g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==,
                            expected_result);
            g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, fcr31);
            g_assert_cmphex(qtest_readl(qts, 0x300000), ==, expected_memory);
            if (!admitted || !usable) {
                g_assert_cmphex(qtest_readl(qts, MAILBOX + 0xa4), ==,
                                0x11111111);
            }
            if (invalid) {
                g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x94), ==,
                                qtest_readl(qts, MAILBOX + 0xd0));
            }
            finish(qts);
        }
    }
}

/* MAD and MADU add the 64-bit product to HI:LO; MUL keeps the low word. */
static void test_rm5271_multiply(void)
{
    static const struct {
        uint32_t insn, a, b, lo, hi;
        uint64_t exp_hi, exp_lo, exp_rd;
    } cases[] = {
        /* mad: -3 * 5 + 10 */
        { 0x71090000, 0xfffffffd, 5, 10, 0,
          UINT64_MAX, UINT64_C(0xfffffffffffffffb), 0x1234 },
        /* madu: 4294967293 * 5 + 10 carries into HI */
        { 0x71090001, 0xfffffffd, 5, 10, 0,
          4, UINT64_C(0xfffffffffffffffb), 0x1234 },
        /* mad: carry out of LO */
        { 0x71090000, 0x7fffffff, 2, 0xffffffff, 0,
          1, UINT64_C(0xfffffffffffffffd), 0x1234 },
        /* madu: sign-extends the 32-bit halves of the result */
        { 0x71090001, 0xffffffff, 0xffffffff, 1, 0,
          UINT64_C(0xfffffffffffffffe), 2, 0x1234 },
        /* mul: result in rd, HI and LO untouched */
        { 0x71095802, 0xfffffff9, 3, 10, 0,
          0, 10, UINT64_C(0xffffffffffffffeb) },
        { 0x71095802, 0x10000, 0x10001, 10, 0, 0, 10, 0x10000 },
    };
    QTestState *qts = start(RM5271_FIXTURE);

    cp0_write(12, 0x00400000);
    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        constant(8, cases[i].a);
        constant(9, cases[i].b);
        constant(10, cases[i].lo);
        constant(11, 0x1234);
        constant(12, cases[i].hi);
        emit(0x01400013); /* mtlo t2 */
        emit(0x01800011); /* mthi t4 */
        /* A refusal returns to the next word: fail the compare, not hang. */
        qtest_writel(qts, MAILBOX + 0xa0,
                     0xa0000000 | (next_code + (length + 1) * 4));
        emit(cases[i].insn);
        emit(0x00006810); /* mfhi t5 */
        emit(0xff4d0040); /* sd t5,64(k0) */
        emit(0x00007012); /* mflo t6 */
        emit(0xff4e0048); /* sd t6,72(k0) */
        emit(0xff4b0050); /* sd t3,80(k0) */
        execute(qts);
        g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x40), ==,
                        cases[i].exp_hi);
        g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x48), ==,
                        cases[i].exp_lo);
        g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x50), ==,
                        cases[i].exp_rd);
    }
    finish(qts);
}

/* MAD, MADU and MUL need no privilege: run them from user mode. */
static void test_rm5271_user_multiply(void)
{
    static const struct { uint32_t insn; uint64_t hi; } cases[] = {
        { 0x71090000, UINT64_MAX }, /* mad: 10 + -3 * 5 */
        { 0x71090001, 4 },          /* madu: 10 + 4294967293 * 5 */
    };
    QTestState *qts = start(RM5271_FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        uint8_t code[12];
        uint32_t resume;

        stl_be_p(code, cases[i].insn);
        stl_be_p(code + 4, 0x71095002); /* mul t2,t0,t1 */
        stl_be_p(code + 8, 0x0000000c); /* syscall back to the fixture */
        qtest_memwrite(qts, 0x200000, code, sizeof(code));
        cp0_write(0, 0);
        cp0_write(10, 0x400000);
        cp0_write(2, (0x200000 >> 6) | 0x1f);
        cp0_write(3, (0x201000 >> 6) | 0x1f);
        emit(0x42000002); /* tlbwi */
        cp0_write(14, 0x400000);
        cp0_write(12, 0x00400012); /* BEV, EXL, user mode after eret */
        constant(8, 0xfffffffd);
        constant(9, 5);
        constant(10, 10);
        constant(12, 0);
        emit(0x01400013); /* mtlo t2 */
        emit(0x01800011); /* mthi t4 */
        resume = 0xa0000000 | (next_code + (length + 5) * 4);
        constant(11, resume);
        emit(0xaf4b00a0);
        emit(0x42000018); /* eret to the user mapping */
        emit(0);
        emit(0x00006810); /* mfhi t5 */
        emit(0xff4d0040);
        emit(0x00007012); /* mflo t6 */
        emit(0xff4e0048);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0x20);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0xa4), ==, 0xfffffff1);
        g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x40), ==, cases[i].hi);
        g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x48), ==,
                        UINT64_C(0xfffffffffffffffb));
    }
    finish(qts);
}

/* Words the CPU must refuse with Reserved Instruction (Cause ExcCode 10). */
static void test_reserved(gconstpointer opaque)
{
    static const struct {
        const char *cpu;
        const char *name;
        uint32_t insn;
    } cases[] = {
        { RM5271_FIXTURE, "msub", 0x71090004 },
        { RM5271_FIXTURE, "msubu", 0x71090005 },
        { RM5271_FIXTURE, "clz", 0x71095020 },
        { RM5271_FIXTURE, "mad with rd", 0x71095000 },
        { R5000_FIXTURE, "mad", 0x71090000 },
        { R5000_FIXTURE, "madu", 0x71090001 },
    };
    unsigned int n = GPOINTER_TO_INT(opaque);
    QTestState *qts = start(cases[n].cpu);
    uint32_t resume;

    cp0_write(12, 0x00400000);
    resume = 0xa0000000 | (next_code + (length + 4) * 4);
    constant(11, resume);
    emit(0xaf4b00a0);
    emit(cases[n].insn);
    execute(qts);
    g_test_message("%s %s", cases[n].cpu, cases[n].name);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0x28);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x98), ==, resume - 4);
    finish(qts);
}

/* WAIT stops the CPU until an enabled interrupt line is raised. */
static void test_rm5271_wait(void)
{
    const char *fixture = "/machine/peripheral/reset-fixture";
    QTestState *qts = start(RM5271_FIXTURE);
    SgiWait wait;
    uint32_t resume;

    emit(0x24080001);
    emit(0xaf480040); /* reached: about to wait */
    cp0_write(12, 0x00402001); /* BEV, IM5 (Cause bit 13), IE; kernel */
    resume = 0xa0000000 | (next_code + (length + 1) * 4);
    qtest_writel(qts, MAILBOX + 0xa0, resume);
    qtest_writel(qts, MAILBOX + 0xb0, 0);
    emit(0x42000020); /* wait */
    emit(0x24080002);
    emit(0xaf480044); /* reached only after the wake-up */
    emit(0x03e00008); /* jr ra */
    emit(0);
    submit(qts);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "RM5271 WAIT entry");
    while (qtest_readl(qts, MAILBOX + 0x40) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    /* Host time only bounds the check: a CPU that ignored WAIT runs on. */
    g_usleep(G_USEC_PER_SEC);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 0);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0xb0), ==, 0);
    qtest_set_irq_in(qts, fixture, "external-irq", 3, 1);
    sgi_wait_start(&wait, "RM5271 WAIT wake-up");
    while (qtest_readl(qts, MAILBOX + 0xb0) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_set_irq_in(qts, fixture, "external-irq", 3, 0);
    while (!qtest_readl(qts, MAILBOX + 4)) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_qmp_eventwait(qts, "STOP");
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 2);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0);
    finish(qts);
}

/*
 * WAIT with IE clear: a raised line whose IM bit is set ends it without
 * taking the interrupt, as OpenBSD idles these parts. A line with its IM bit
 * clear leaves it halted.
 */
static void wait_ie_clear(const char *cpu, uint32_t status, bool wakes)
{
    const char *fixture = "/machine/peripheral/reset-fixture";
    QTestState *qts = start(cpu);
    SgiWait wait;

    emit(0x24080001);
    emit(0xaf480040); /* reached: about to wait */
    cp0_write(12, status); /* IE clear; kernel */
    qtest_writel(qts, MAILBOX + 0xb0, 0);
    emit(0x42000020); /* wait */
    emit(0x24080002);
    emit(0xaf480044); /* reached only after the wake-up */
    emit(0x03e00008); /* jr ra */
    emit(0);
    submit(qts);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "WAIT entry with IE clear");
    while (qtest_readl(qts, MAILBOX + 0x40) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    /* Host time only bounds the check: a CPU that ignored WAIT runs on. */
    g_usleep(G_USEC_PER_SEC);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 0);
    qtest_set_irq_in(qts, fixture, "external-irq", 3, 1);
    if (wakes) {
        sgi_wait_start(&wait, "WAIT wake-up with IE clear");
        while (!qtest_readl(qts, MAILBOX + 4)) {
            sgi_wait_pause(&wait, 1000);
        }
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 2);
    } else {
        g_usleep(G_USEC_PER_SEC);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 0);
    }
    /* IE was clear throughout, so no handler ran. */
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0xb0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    finish(qts);
}

#define WAIT_STATUS_IM5 0x00402000 /* BEV, IM5 (Cause bit 13), IE clear */
#define WAIT_STATUS_NO_IM 0x00400000 /* BEV, every IM bit clear, IE clear */

static void test_wait_ie_clear(void)
{
    wait_ie_clear(FIXTURE, WAIT_STATUS_IM5, true);
}

/* The model still filters by IM: a masked line leaves WAIT halted. */
static void test_wait_im_clear(void)
{
    wait_ie_clear(FIXTURE, WAIT_STATUS_NO_IM, false);
}

/* A model without the wake rule keeps its WAIT halted, as upstream does. */
static void test_wait_ie_clear_unchanged(void)
{
    wait_ie_clear("4Kc", WAIT_STATUS_IM5, false);
}

/* Lock and vector bits read zero, are not acted on, and are logged. */
static void test_rm5271_unmodelled_bits(void)
{
    g_autofree char *dir = g_dir_make_tmp("rm5271-bits-XXXXXX", NULL);
    g_autofree char *log_path = g_build_filename(dir, "unimp.log", NULL);
    g_autofree char *quoted = g_shell_quote(log_path);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", quoted);
    g_autofree char *log = NULL;
    QTestState *qts = start_stopped(RM5271_FIXTURE, extra);

    wait_entry(qts, 0);
    cp0_write(12, 0x01c00004); /* bits 24:23 set, ERL keeps kernel mode */
    cp0_read(12, 0x40);
    cp0_write(13, 0x00c00300);
    cp0_read(13, 0x44);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0x00400004);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44) & 0x00c00300, ==, 0x300);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    finish(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "RM5271: write of Status bits 0x01800000"));
    g_assert_nonnull(strstr(log, "RM5271: write of Cause bits 0x00800000"));
    g_assert_cmpint(unlink(log_path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void run_case(gconstpointer opaque)
{
    const struct { const Variant *variant; void (*fn)(void); } *c = opaque;

    cur = c->variant;
    c->fn();
    cur = &variants[0];
}

/* Register @fn once per CPU as /<cpu>/<name>. */
static void add_shared(const char *name, void (*fn)(void))
{
    for (unsigned int i = 0; i < G_N_ELEMENTS(variants); i++) {
        g_autofree char *path = g_strdup_printf("/%s/%s", variants[i].name,
                                                name);
        struct { const Variant *variant; void (*fn)(void); } *c =
            g_malloc(sizeof(*c));

        c->variant = &variants[i];
        c->fn = fn;
        qtest_add_data_func(path, c, run_case);
    }
}

int main(int argc, char **argv)
{
    uint8_t image[0x2000] = { 0 };
    int fd, result;
    static const uint32_t code[] = {
        0x3c1aa000, 0x375a1000, /* k0 = uncached mailbox */
        0x24180000, 0x24190001, /* t8=0, t9=1 */
        0x0339c00b, 0xaf5800b4, /* kernel MIPS IV before any Status write */
        0x40086000, 0xaf480020, /* entry Status */
        0x40088000, 0xaf480024, /* entry Config */
        0x40087800, 0xaf480028, /* PRId */
        0x40083000, 0xaf48002c, /* Wired */
        0x40080800, 0xaf480030, /* Random */
        0x8f480008, 0x25080001, 0xaf480008, /* publish entry count */
        0x8f5b0000,            /* request: lw k1, 0(k0) */
        0x1360fffe, 0,        /* beq k1, zero, request */
        0xaf400000,           /* consume request */
        0x0360f809, 0,        /* jalr k1 */
        0x24080001, 0xaf480004, /* completion */
        0x1000fff7, 0,        /* request loop */
    };

    static const uint32_t handler[] = {
        0x24180000, 0x24190001, /* t8=0, t9=1 */
        0x0339c00b, 0xaf5800b0, /* movn t8,t9,t9; kernel admission marker */
        0x40186800, 0xaf580090, /* Cause */
        0x40184000, 0xaf580094, /* BadVAddr */
        0x40384000, 0xff5800c0, /* full-width BadVAddr */
        0x40187000, 0xaf580098, /* EPC */
        0xaf4a00a4,             /* user t2 result */
        0x8f5900a0, 0x40997000, /* return to test-selected kernel address */
        0x40196000,             /* Status, including CU1/FR */
        0x3c18ffff, 0x3718ffe7, /* clear only KSU */
        0x0338c824, 0x40996000,
        0, 0, 0, 0, 0x42000018, 0,
    };

    g_test_init(&argc, &argv, NULL);
    for (unsigned int i = 0; i < G_N_ELEMENTS(code); i++) {
        stl_be_p(image + 0x40 + i * 4, code[i]);
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(handler); i++) {
        stl_be_p(image + 0x380 + i * 4, handler[i]);
    }
    /* Malta owns the board-ID word at ROM offset 0x10. */
    stl_be_p(image, 0x0bf00010); /* j 0xbfc00040 */
    fd = g_file_open_tmp("r5000-cpu-code-XXXXXX", &image_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, sizeof(image)), ==, sizeof(image));
    close(fd);
    add_shared("missing-invalid-modes", test_invalid_modes);
    if (qtest_has_accel("tcg") &&
        qtest_has_device("mips-cpu-exception-fixture")) {
        add_shared("reset", test_reset);
        add_shared("legal-modes", test_legal_modes);
        add_shared("immutable-modes", test_immutable_modes);
        qtest_add_data_func("/r5000/soft-reset", GINT_TO_POINTER(0),
                            test_warm_reset);
        qtest_add_data_func("/r5000/nmi", GINT_TO_POINTER(1), test_warm_reset);
        add_shared("tlb", test_tlb);
        qtest_add_func("/r5000/tlb-refill", test_tlb_refill);
        add_shared("cache-ops", test_cache_ops);
        qtest_add_func("/r5000/cache-early-ram", test_cache_early_ram);
        add_shared("cache-identity", test_cache_identity);
        add_shared("cache-tag", test_cache_tag);
        add_shared("coherent-ram", test_coherent_ram);
        add_shared("watch", test_watch);
        qtest_add_func("/r5000/mips4", test_mips4);
        qtest_add_data_func("/r5000/fp-admission", FIXTURE, test_fp_admission);
        qtest_add_data_func("/r5000/r10000-fp-admission", "R10000",
                            test_fp_admission);
        qtest_add_data_func("/r5000/user-mips4-disabled", GINT_TO_POINTER(0),
                            test_user_mips4);
        qtest_add_data_func("/r5000/user-mips4-enabled", GINT_TO_POINTER(1),
                            test_user_mips4);
        qtest_add_func("/r5000/address-exception", test_address_exception);
        qtest_add_func("/r5000/register-masks", test_register_masks);
        qtest_add_func("/r5000/physical-bound", test_physical_bound);
        qtest_add_data_func("/r5000/supervisor64-disabled", GINT_TO_POINTER(2),
                            test_user_mips4);
        qtest_add_data_func("/r5000/supervisor64-enabled", GINT_TO_POINTER(3),
                            test_user_mips4);
        add_shared("config", test_config);
        qtest_add_func("/r5000/kseg0-attributes", test_kseg0_attributes);
        qtest_add_func("/r5000/bgezl-annuls", test_bgezl_annuls);
        add_shared("count-divider", test_count_divider);
        add_shared("timer-wrap-compare", test_timer);
        add_shared("status", test_status);
        qtest_add_func("/r5000/external-pending", test_external_pending);
        qtest_add_func("/r5000/cause-vector", test_cause_vector);
        qtest_add_data_func("/r5000/migration", GINT_TO_POINTER(0),
                            test_migration);
        qtest_add_data_func("/r5000/migration-mode-mismatch",
                            GINT_TO_POINTER(1), test_migration);
        qtest_add_data_func("/r5000/migration-missing-profile",
                            GINT_TO_POINTER(2), test_migration);
        qtest_add_data_func("/r5000/migration-ep-mismatch",
                            GINT_TO_POINTER(3), test_migration);
        qtest_add_data_func("/rm5271/migration", GINT_TO_POINTER(4),
                            test_migration);
        qtest_add_data_func("/rm5271/migration-mode-mismatch",
                            GINT_TO_POINTER(5), test_migration);
        qtest_add_data_func("/rm5271/migration-to-r5000", GINT_TO_POINTER(6),
                            test_migration);
        qtest_add_data_func("/r5000/migration-to-rm5271", GINT_TO_POINTER(7),
                            test_migration);
        qtest_add_func("/rm5271/multiply", test_rm5271_multiply);
        qtest_add_func("/rm5271/user-multiply", test_rm5271_user_multiply);
        qtest_add_func("/rm5271/wait", test_rm5271_wait);
        add_shared("wait-ie-clear", test_wait_ie_clear);
        add_shared("wait-im-clear", test_wait_im_clear);
        qtest_add_func("/4kc/wait-ie-clear", test_wait_ie_clear_unchanged);
        qtest_add_func("/rm5271/unmodelled-bits",
                       test_rm5271_unmodelled_bits);
        for (unsigned int i = 0; i < 6; i++) {
            g_autofree char *path = g_strdup_printf(
                "/%s/reserved-%u", i < 4 ? "rm5271" : "r5000", i);

            qtest_add_data_func(path, GINT_TO_POINTER(i), test_reserved);
        }
    }
    result = g_test_run();
    cpu_pool_cleanup();
    unlink(image_path);
    g_free(image_path);
    return result;
}
