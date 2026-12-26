/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* RM7000A CPU policy, exercised by original synthetic instructions. */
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
#define FIXTURE "RM7000A,rm7000a-ep=5,rm7000a-se=0,rm7000a-te=0,rm7000a-si=1"
/* FIXTURE: EC 5, EP 5, SB 1, SI 1, CLK, BE, EM, EB, 16K+16K L1, K0 3. */
#define CONFIG_RESET 0x5551e4b3u
/* The same with EC 0 and SB, CLK, EM and EB clear. */
#define CONFIG_OLD 0x051084b3u
#define CONFIG_WRITABLE 0x100fu
#define CONFIG_RO (CONFIG_RESET & ~CONFIG_WRITABLE)
#define CAUSE_EXTERNAL_IP 0xfc00u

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
    sgi_wait_start(&wait, "RM7000A synthetic instruction completion");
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
    sgi_wait_start(&wait, "RM7000A reset-vector entry");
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

static QTestState *start(const char *cpu)
{
    QTestState *qts = start_stopped(cpu, "");

    wait_entry(qts, 0);
    return qts;
}

/* Watch, PerfCtrl, PerfCount and the control set have no sheet reset value. */
static void check_unspecified_reset(QTestState *qts)
{
    static const unsigned int control[] = { 18, 19, 20, 26, 27 };

    qtest_memset(qts, MAILBOX + 0x100, 0xff, 0x30);
    for (unsigned int i = 0; i < 2; i++) {
        emit(0x40280000 | (18 + i) << 11); /* dmfc0 t0, Watch1 or Watch2 */
        emit(0xff480100 + i * 8);
    }
    cp0_read(22, 0x110);
    cp0_read(24, 0x114);
    cp0_read(25, 0x118);
    for (unsigned int i = 0; i < G_N_ELEMENTS(control); i++) {
        emit(0x40480000 | control[i] << 11); /* cfc0 t0, reg */
        emit(0xaf48011c + i * 4);
    }
    execute(qts);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x100), ==, 0);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x108), ==, 0);
    for (unsigned int i = 0; i < 3 + G_N_ELEMENTS(control); i++) {
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x110 + i * 4), ==, 0);
    }
    /* Leave every one nonzero, so the next pass shows reset clearing it. */
    constant64(8, UINT64_C(0xe000000012345678));
    emit(0x40a89000); /* dmtc0 t0, Watch1 */
    emit(0x40a89800); /* dmtc0 t0, Watch2 */
    cp0_write(22, 0x705);
    cp0_write(24, 0x1ff8);
    cp0_write(25, 5);
    for (unsigned int i = 0; i < G_N_ELEMENTS(control); i++) {
        constant(8, 0xa5a5ffffu ^ i * 0x111);
        emit(0x40c80000 | control[i] << 11); /* ctc0 t0, reg */
    }
    execute(qts);
}

/* Contract: PRId and FCR0 are the inferred O2 350 MHz words (A2). */
static void test_reset(void)
{
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < 2; i++) {
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x24), ==, CONFIG_RESET);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x28), ==, 0x2733);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x2c), ==, 0);
        g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x30), <=, 47);
        cp0_write(12, 0x24400004); /* CU1 and FR, preserving kernel/ERL. */
        emit(0x44480000); /* cfc1 t0, fcr0 */
        emit(0xaf480034);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x34), ==, 0x2720);
        cp0_write(16, 0xffffffff);
        execute(qts);
        check_unspecified_reset(qts);
        qtest_system_reset(qts);
        wait_entry(qts, i + 1);
    }
    qtest_quit(qts);
}

/* SE (bit 3) and TE (bit 12) are separate switches; the rest is read-only. */
static void test_config(void)
{
    static const struct { uint32_t write, expect; } cases[] = {
        { 0, 0 }, { 0xffffffff, CONFIG_WRITABLE }, { 0x8, 0x8 },
        { 0x1000, 0x1000 }, { 0x7, 0x7 }, { 0x7fffeff0, 0 },
        { 0x80000000, 0 },
    };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        cp0_write(16, cases[i].write);
        cp0_read(16, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==,
                        CONFIG_RO | cases[i].expect);
    }
    qtest_quit(qts);
}

static void test_legal_modes(void)
{
    static const struct { unsigned int ep, se, te, si; } modes[] = {
        { 0, 0, 0, 0 }, { 8, 1, 1, 3 }, { 1, 1, 0, 2 }, { 7, 0, 1, 0 },
    };

    for (unsigned int i = 0; i < G_N_ELEMENTS(modes); i++) {
        g_autofree char *cpu = g_strdup_printf(
            "RM7000A,rm7000a-ep=%u,rm7000a-se=%u,rm7000a-te=%u,rm7000a-si=%u",
            modes[i].ep, modes[i].se, modes[i].te, modes[i].si);
        QTestState *qts = start(cpu);

        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x24), ==,
                        (CONFIG_RESET & ~0x0f301008u) | modes[i].ep << 24 |
                        modes[i].si << 20 | modes[i].se << 3 |
                        modes[i].te << 12);
        qtest_quit(qts);
    }
}

static void test_invalid_modes(void)
{
    static const struct {
        const char *cpu;
        const char *error;
    } cases[] = {
        { "RM7000A", "rm7000a-ep must be explicitly supplied" },
        { "RM7000A,rm7000a-ep=0,rm7000a-te=0,rm7000a-si=0",
          "rm7000a-se must be explicitly supplied" },
        { "RM7000A,rm7000a-ep=0,rm7000a-se=0,rm7000a-si=0",
          "rm7000a-te must be explicitly supplied" },
        { "RM7000A,rm7000a-ep=0,rm7000a-se=0,rm7000a-te=0",
          "rm7000a-si must be explicitly supplied" },
        { "RM7000A,rm7000a-ep=9,rm7000a-se=0,rm7000a-te=0,rm7000a-si=0",
          "rm7000a-ep must be in 0..8" },
        { "RM7000A,rm7000a-ep=0,rm7000a-se=2,rm7000a-te=0,rm7000a-si=0",
          "rm7000a-se must be in 0..1" },
        { "RM7000A,rm7000a-ep=0,rm7000a-se=0,rm7000a-te=0,rm7000a-si=4",
          "rm7000a-si must be in 0..3" },
    };

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        const char *args[] = { qtest_qemu_binary(NULL), "-M", "malta",
            "-cpu", cases[i].cpu, "-display", "none", "-S", NULL };
        g_autofree char *error = NULL;
        int status;

        g_assert_true(sgi_spawn_refused((char **)args, 0, NULL, &error,
                                        &status, NULL));
        g_assert_false(g_spawn_check_exit_status(status, NULL));
        g_test_message("%s: %s", cases[i].cpu, error);
        g_assert_nonnull(strstr(error, cases[i].error));
    }
}

static void test_immutable_modes(void)
{
    static const char *names[] = {
        "rm7000a-ep", "rm7000a-se", "rm7000a-te", "rm7000a-si",
    };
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
    qtest_quit(qts);
}

/* 48 pairs on the module (mode bit 24 clear, inferred): 47 usable, 48 not. */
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
    qtest_quit(qts);
}

/* Status is the R5000 mask. Cause IV (bit 24) and IP15:8 are not modelled. */
static void test_status_cause(void)
{
    QTestState *qts = start(FIXTURE);

    for (unsigned int bit = 0; bit < 32; bit++) {
        uint32_t value = 1u << bit;

        cp0_write(12, value | 4); /* ERL keeps the mask test in kernel. */
        cp0_read(12, 0x40);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==,
                        (value & 0xf653ffffu) | 4);
    }
    cp0_write(12, 0x00400004);
    cp0_write(13, 0xffffffff);
    cp0_read(13, 0x40);
    cp0_write(13, 0x01000000); /* IV alone */
    cp0_read(13, 0x44);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & ~CAUSE_EXTERNAL_IP, ==,
                    0x300);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44) & ~CAUSE_EXTERNAL_IP, ==,
                    0);
    qtest_quit(qts);
}

static void test_mul(void)
{
    QTestState *qts = start(FIXTURE);

    constant(8, 3);
    constant(9, 7);
    emit(0x71095002); /* mul t2, t0, t1 */
    emit(0xaf4a0040);
    execute(qts);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x40), ==, 21);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    qtest_quit(qts);
}

/* WAIT must neither trap nor fall through; only an NMI leaves it. */
static void test_wait(void)
{
    QTestState *qts = start(FIXTURE);
    g_autoptr(QDict) cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    QDict *cpu = qobject_to(QDict,
        qlist_peek(qdict_get_qlist(cpus, "return")));
    SgiWait wait;

    cp0_write(12, 0x00400004); /* interrupts off, so only an NMI wakes it */
    constant(8, 1);
    emit(0xaf480044); /* about to WAIT */
    emit(0x42000020); /* wait */
    emit(0xaf480048); /* must not run */
    emit(0);
    submit(qts);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "RM7000A WAIT start");
    while (!qtest_readl(qts, MAILBOX + 0x44)) {
        sgi_wait_pause(&wait, 1000);
    }
    g_usleep(200000); /* a Reserved Instruction would trap at once */
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x48), ==, 0);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    qtest_set_irq_in(qts, qdict_get_str(cpu, "qom-path"), "nmi", 0, 1);
    qtest_set_irq_in(qts, qdict_get_str(cpu, "qom-path"), "nmi", 0, 0);
    wait_entry(qts, 1);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x48), ==, 0);
    qtest_quit(qts);
}

/*
 * WAIT with IE clear: a raised line whose IM bit is set ends it without
 * taking the interrupt, as OpenBSD idles this part. A line with its IM bit
 * clear leaves it halted.
 */
static void wait_ie_clear(uint32_t status, bool wakes)
{
    const char *fixture = "/machine/peripheral/reset-fixture";
    QTestState *qts = start(FIXTURE);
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
    sgi_wait_start(&wait, "RM7000A WAIT entry with IE clear");
    while (qtest_readl(qts, MAILBOX + 0x40) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    /* Host time only bounds the check: a CPU that ignored WAIT runs on. */
    g_usleep(G_USEC_PER_SEC);
    g_assert_cmpuint(qtest_readl(qts, MAILBOX + 0x44), ==, 0);
    qtest_set_irq_in(qts, fixture, "external-irq", 3, 1);
    if (wakes) {
        sgi_wait_start(&wait, "RM7000A WAIT wake-up with IE clear");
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
    qtest_quit(qts);
}

static void test_wait_ie_clear(void)
{
    wait_ie_clear(0x00402000, true); /* BEV, IM5 (Cause bit 13) */
}

static void test_wait_im_clear(void)
{
    wait_ie_clear(0x00400000, false); /* BEV, every IM bit clear */
}

/* Control-space registers 18, 19, 20, 26 and 27 read back what CTC0 wrote. */
static void test_control_space(void)
{
    static const unsigned int regs[] = { 18, 19, 20, 26, 27 };
    QTestState *qts = start(FIXTURE);
    uint32_t resume;

    for (unsigned int pass = 0; pass < 2; pass++) {
        for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
            constant(8, (pass ? 0x5a5a0000u : 0xa5a5ffffu) ^ (i * 0x111));
            emit(0x40c80000 | regs[i] << 11); /* ctc0 t0, reg */
        }
        for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
            emit(0x40480000 | regs[i] << 11); /* cfc0 t0, reg */
            emit(0xaf480040 + i * 4);
        }
        execute(qts);
        for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
            g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40 + i * 4), ==,
                            (pass ? 0x5a5a0000u : 0xa5a5ffffu) ^ (i * 0x111));
        }
    }
    /* No other control register exists: CFC0 and CTC0 refuse, not read zero. */
    cp0_write(12, 0x00400000);
    for (unsigned int reg = 0; reg < 32; reg++) {
        if (reg == 18 || reg == 19 || reg == 20 || reg == 26 || reg == 27) {
            continue;
        }
        for (unsigned int ctc = 0; ctc < 2; ctc++) {
            qtest_writel(qts, MAILBOX + 0x90, 0);
            resume = 0xa0000000 | (next_code + (length + 3) * 4);
            qtest_writel(qts, MAILBOX + 0xa0, resume);
            emit((ctc ? 0x40c80000 : 0x40480000) | reg << 11);
            emit(0);
            emit(0);
            execute(qts);
            g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0x28);
        }
    }
    qtest_quit(qts);
}

/* Make a trap on the next emitted instruction resume right after it. */
static void resume_after_next(unsigned int reg)
{
    constant(reg, 0xa0000000 | (next_code + (length + 4) * 4));
    emit(0xaf400000 | reg << 16 | 0xa0); /* sw reg, 0xa0(k0) */
}

/* MAD and MADU accumulate into HI and LO. The rest of MIPS32 stays reserved. */
static void test_mad_madu(void)
{
    static const uint32_t reserved[] = {
        0x71090004, /* msub t0, t1 */
        0x71090005, /* msubu t0, t1 */
        0x71084020, /* clz t0, t0 */
        0x71084021, /* clo t0, t0 */
    };
    QTestState *qts = start(FIXTURE);

    cp0_write(12, 0x00400000); /* ERL clear, so a trap returns through EPC */
    emit(0x00000011); /* mthi zero */
    emit(0x00000013); /* mtlo zero */
    constant(8, 0xfffffffd);
    constant(9, 7);
    /* A trap resumes after the instruction, so a missing flag fails below. */
    resume_after_next(11);
    emit(0x71090000); /* mad t0, t1: -3 * 7 */
    emit(0x00005012); /* mflo t2 */
    emit(0xaf4a0040);
    emit(0x00005010); /* mfhi t2 */
    emit(0xaf4a0044);
    resume_after_next(11);
    emit(0x71090001); /* madu t0, t1: 0xfffffffd * 7 */
    emit(0x00005012);
    emit(0xaf4a0048);
    emit(0x00005010);
    emit(0xaf4a004c);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0xffffffeb);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48), ==, 0xffffffd6);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x4c), ==, 6);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);

    for (unsigned int i = 0; i < G_N_ELEMENTS(reserved); i++) {
        qtest_writel(qts, MAILBOX + 0x90, 0);
        qtest_writel(qts, MAILBOX + 0xa0,
                     0xa0000000 | (next_code + (length + 3) * 4));
        emit(reserved[i]);
        emit(0);
        emit(0);
        execute(qts);
        g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90) & 0x7c, ==, 0x28);
    }
    qtest_quit(qts);
}

/* Info reads without a trap; the counter and watch registers store only. */
static void test_data_space(void)
{
    const uint64_t watch = UINT64_C(0xe000000012345678);
    QTestState *qts = start(FIXTURE);

    cp0_write(7, 0xffffffff);
    cp0_read(7, 0x40);
    cp0_write(22, 0x00000705);
    cp0_write(24, 0x00001ff8);
    cp0_write(25, 5);
    emit(0x240a4000); /* addiu t2, zero, 0x4000 */
    emit(0x254affff); /* addiu t2, t2, -1 */
    emit(0x1540fffe); /* bne t2, zero, -2 */
    emit(0);
    cp0_read(22, 0x44);
    cp0_read(24, 0x48);
    cp0_read(25, 0x4c);
    constant64(8, watch);
    emit(0x40a89000); /* dmtc0 t0, Watch1 */
    emit(0x40289000); /* dmfc0 t0, Watch1 */
    emit(0xff480060); /* sd t0, 96(k0) */
    cp0_read(18, 0x50);
    cp0_write(19, 0x80000000); /* mtc0 sign-extends into the 64-bit register */
    emit(0x40289800); /* dmfc0 t0, Watch2 */
    emit(0xff480068);
    /* Reads with bit 31 set are sign-extended through MFC0 and DMFC0. */
    cp0_write(25, 0x80000001);
    emit(0x4008c800); /* mfc0 t0, PerfCount */
    emit(0xff480070); /* sd t0, 112(k0) */
    emit(0x4028c800); /* dmfc0 t0, PerfCount */
    emit(0xff480078);
    emit(0x40089800); /* mfc0 t0, Watch2 */
    emit(0xff480080);
    constant(8, 0x80000001);
    emit(0x40c8a000); /* ctc0 t0, IntControl */
    emit(0x4048a000); /* cfc0 t0, IntControl */
    emit(0xff480088);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0x705);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x48), ==, 0x1ff8);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x4c), ==, 5); /* no counting */
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x60), ==, watch);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x50), ==, 0x12345678);
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x68), ==,
                    UINT64_C(0xffffffff80000000));
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x70), ==,
                    UINT64_C(0xffffffff80000001));
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x78), ==,
                    UINT64_C(0xffffffff80000001));
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x80), ==,
                    UINT64_C(0xffffffff80000000));
    g_assert_cmphex(qtest_readq(qts, MAILBOX + 0x88), ==,
                    UINT64_C(0xffffffff80000001));
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    qtest_quit(qts);
}

/* A watched load and store raise no exception: approximation A5. */
static void test_watch_no_exception(void)
{
    QTestState *qts = start(FIXTURE);

    constant64(8, UINT64_C(0xc000000000002000)); /* store and load, 0x2000 */
    emit(0x40a89000); /* dmtc0 t0, Watch1 */
    constant(9, 0xa0002000);
    emit(0x8d2a0000); /* lw t2, 0(t1) */
    emit(0xad2a0000); /* sw t2, 0(t1) */
    emit(0x24080001);
    emit(0xaf480040);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 1);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x90), ==, 0);
    qtest_quit(qts);
}

/* Cause IV (bit 24) reads zero and the write is logged as unimplemented. */
static void test_cause_iv(void)
{
    g_autofree char *dir = g_dir_make_tmp("rm7000a-cause-XXXXXX", NULL);
    g_autofree char *log_path = g_build_filename(dir, "unimp.log", NULL);
    g_autofree char *quoted = g_shell_quote(log_path);
    g_autofree char *extra = g_strdup_printf("-d unimp -D %s", quoted);
    g_autofree char *log = NULL;
    QTestState *qts = start_stopped(FIXTURE, extra);

    wait_entry(qts, 0);
    cp0_write(12, 0x00400004);
    cp0_write(13, 0x01000000);
    cp0_read(13, 0x40);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40) & 0x01000000, ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "Cause bits 0x01000000"));
    g_assert_cmpint(unlink(log_path), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void emit_cache(unsigned int op, unsigned int offset)
{
    emit(0xbd200000 | op << 16 | offset); /* cache op, offset(t1) */
}

/* Every CACHE op drivers issue on the RM7000 (contract PJ8) is a no-op. */
static void test_cache_ops(void)
{
    static const unsigned int ops[] = {
        0x00, 0x01, 0x03, 0x06, 0x07, 0x0a, 0x0b, 0x0d, 0x11, 0x13, 0x14,
        0x15, 0x16, 0x17, 0x19, 0x1b,
    };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < G_N_ELEMENTS(ops); i++) {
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
    qtest_quit(qts);
}

/*
 * Approximation A3: Index Store Tag then Index Load Tag on the tertiary (T)
 * and secondary (S) caches returns no earlier tag.
 */
static void test_cache_tag_gap(void)
{
    static const unsigned int stores[] = { 0x0a, 0x0b };
    static const unsigned int loads[] = { 0x06, 0x07 };
    QTestState *qts = start(FIXTURE);

    for (unsigned int i = 0; i < 2; i++) {
        cp0_write(28, 0x00123456);
        constant(9, 0x80000000);
        emit_cache(stores[i], 0);
        cp0_write(28, 0);
        constant(9, 0x80000000);
        emit_cache(loads[i], 0);
        cp0_read(28, 0x40 + i * 4);
    }
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x44), ==, 0);
    qtest_quit(qts);
}

/*
 * Approximation A6: tertiary and on-chip secondary caches are coherent RAM.
 * A cached store is seen at once through the uncached window.
 */
static void test_coherent_ram(void)
{
    QTestState *qts = start(FIXTURE);

    cp0_write(16, 3); /* K0 cached */
    constant(9, 0x80002000);
    constant(10, 0xa0002000);
    constant(8, 0xc0ffee11);
    emit(0xad280000); /* sw t0, 0(t1) */
    emit(0x8d4b0000); /* lw t3, 0(t2) */
    emit(0xaf4b0040);
    execute(qts);
    g_assert_cmphex(qtest_readl(qts, MAILBOX + 0x40), ==, 0xc0ffee11);
    qtest_quit(qts);
}

static uint64_t property(QTestState *qts, const char *path, const char *name)
{
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        path, name);

    g_assert_true(qdict_haskey(reply, "return"));
    return qdict_get_int(reply, "return");
}

/* Approximation A8: Count runs at half the pipeline clock input. */
static void test_count_divider(void)
{
    QTestState *qts = qtest_init("-M malta -m 64M -cpu " FIXTURE " -S");
    g_autoptr(QDict) cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    QDict *cpu = qobject_to(QDict,
        qlist_peek(qdict_get_qlist(cpus, "return")));
    const char *path = qdict_get_str(cpu, "qom-path");
    g_autofree char *input = g_strdup_printf("%s/clk-in", path);
    g_autofree char *count = g_strdup_printf("%s/clk-count", path);
    uint64_t input_period = property(qts, input, "qtest-clock-period");
    uint64_t count_period = property(qts, count, "qtest-clock-period");

    g_assert_cmpuint(input_period, >, 0);
    g_assert_cmpuint(count_period, ==, input_period * 2);
    qtest_quit(qts);
}

static void test_migration(gconstpointer opaque)
{
    unsigned int variant = GPOINTER_TO_INT(opaque);
    bool mismatch = variant != 0;
    g_autofree char *dir = g_dir_make_tmp("rm7000a-migration-XXXXXX", NULL);
    g_autofree char *socket = g_build_filename(dir, "state.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *incoming = g_strdup_printf("-incoming %s", uri);
    QTestState *from = variant == 2 ? start_stopped("R4000", "") :
                                     start(FIXTURE);
    const char *destination = variant == 1 ?
        "RM7000A,rm7000a-ep=5,rm7000a-se=0,rm7000a-te=0,rm7000a-si=2" :
        FIXTURE;
    QTestState *to = start_stopped(destination, incoming);

    if (variant != 2) {
        cp0_write(16, 0x1008);
        cp0_read(16, 0x40);
        constant(8, 0x1234);
        emit(0x40c8a000); /* ctc0 t0, IntControl */
        execute(from);
    }

    if (mismatch) {
        SgiWait wait;

        qtest_set_expected_status(to, 1);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        sgi_wait_start(&wait, "refused RM7000A mode mismatch migration");
        while (qtest_probe_child(to)) {
            sgi_wait_pause(&wait, 1000);
        }
    } else {
        sgi_migrate_stopped(from, uri);
        sgi_wait_migration(to, "completed");
        cp0_read(16, 0x40);
        emit(0x4048a000); /* cfc0 t0, IntControl */
        emit(0xaf480044);
        execute(to);
        g_assert_cmphex(qtest_readl(to, MAILBOX + 0x40), ==,
                        CONFIG_RO | 0x1008);
        g_assert_cmphex(qtest_readl(to, MAILBOX + 0x44), ==, 0x1234);
    }
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(socket);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A stream saved with the old Config0 is this one with that word patched. */
static void test_migration_old_config(void)
{
    g_autofree char *dir = g_dir_make_tmp("rm7000a-migration-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *stream = NULL;
    uint8_t now[4], old[4];
    gsize size, found = 0, at = 0;
    QTestState *from = start_stopped(FIXTURE, "");

    sgi_migrate_stopped(from, uri);
    qtest_quit(from);
    g_assert_true(g_file_get_contents(path, &stream, &size, NULL));
    stl_be_p(now, CONFIG_RESET);
    stl_be_p(old, CONFIG_OLD);
    for (gsize i = 0; i + sizeof(now) <= size; i++) {
        if (!memcmp(stream + i, now, sizeof(now))) {
            at = i;
            found++;
        }
    }
    g_assert_cmpuint(found, ==, 1);

    /* Unpatched first: it must load for the refusal to mean anything. */
    for (int patched = 0; patched < 2; patched++) {
        QTestState *to = start_stopped(FIXTURE, "-incoming defer");

        if (patched) {
            memcpy(stream + at, old, sizeof(old));
            g_assert_true(g_file_set_contents(path, stream, size, NULL));
        }
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming',"
            "'arguments':{'uri':%s,'exit-on-error':false}}", uri);
        sgi_wait_migration(to, patched ? "failed" : "completed");
        qtest_quit(to);
    }
    g_unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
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
    fd = g_file_open_tmp("rm7000a-cpu-code-XXXXXX", &image_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, sizeof(image)), ==, sizeof(image));
    close(fd);
    qtest_add_func("/rm7000a/missing-invalid-modes", test_invalid_modes);
    if (qtest_has_accel("tcg") &&
        qtest_has_device("mips-cpu-exception-fixture")) {
        qtest_add_func("/rm7000a/reset", test_reset);
        qtest_add_func("/rm7000a/config", test_config);
        qtest_add_func("/rm7000a/legal-modes", test_legal_modes);
        qtest_add_func("/rm7000a/immutable-modes", test_immutable_modes);
        qtest_add_func("/rm7000a/tlb", test_tlb);
        qtest_add_func("/rm7000a/status-cause", test_status_cause);
        qtest_add_func("/rm7000a/control-space", test_control_space);
        qtest_add_func("/rm7000a/data-space", test_data_space);
        qtest_add_func("/rm7000a/watch-no-exception", test_watch_no_exception);
        qtest_add_func("/rm7000a/cause-iv", test_cause_iv);
        qtest_add_func("/rm7000a/mad-madu", test_mad_madu);
        qtest_add_func("/rm7000a/mul", test_mul);
        qtest_add_func("/rm7000a/wait", test_wait);
        qtest_add_func("/rm7000a/wait-ie-clear", test_wait_ie_clear);
        qtest_add_func("/rm7000a/wait-im-clear", test_wait_im_clear);
        qtest_add_func("/rm7000a/cache-ops", test_cache_ops);
        qtest_add_func("/rm7000a/cache-tag-gap", test_cache_tag_gap);
        qtest_add_func("/rm7000a/coherent-ram", test_coherent_ram);
        qtest_add_func("/rm7000a/count-divider", test_count_divider);
        qtest_add_data_func("/rm7000a/migration", GINT_TO_POINTER(0),
                            test_migration);
        qtest_add_data_func("/rm7000a/migration-mode-mismatch",
                            GINT_TO_POINTER(1), test_migration);
        qtest_add_data_func("/rm7000a/migration-missing-profile",
                            GINT_TO_POINTER(2), test_migration);
        qtest_add_func("/rm7000a/migration-old-config",
                       test_migration_old_config);
    }
    result = g_test_run();
    unlink(image_path);
    g_free(image_path);
    return result;
}
