/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * CRIME timer reads under icount: the value is the count at the load
 * itself, and a load through an uncached base must not rewind the TB.
 * Without icount, the timer times the loop IRIX calibrates its delays with.
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "libqtest.h"
#include "sn0-user-image.h"

#define STATE_PHYS    0x3000
#define STATE_FULL    (0x40000000u + STATE_PHYS)
#define STATE_GUEST   SN0_KSEG1(STATE_PHYS)
#define DONE          0x00
#define RAM_WORD      0x1800
#define RESULTS       0x100
#define PHASE_STRIDE  0x120
#define PARK          0x1800
#define ROM_VIRT      UINT64_C(0xffffffffbfc00000)
#define KSEG1_CRIME   UINT64_C(0xffffffffb4000038)
#define KSEG1_RAM     (UINT64_C(0xffffffffa0000000) + STATE_PHYS + RAM_WORD)
#define XKPHYS(cca)   ((UINT64_C(2) << 62) | ((uint64_t)(cca) << 59) | \
                       UINT64_C(0x14000038))
#define XKPHYS_RAM(cca) ((UINT64_C(2) << 62) | ((uint64_t)(cca) << 59) | \
                         (STATE_PHYS + RAM_WORD))
#define LOOPS         32

#define R_T0 SN0_R_T0
#define R_T1 SN0_R_T1
#define R_A1 SN0_R_A1
#define R_S0 SN0_R_S0
#define R_S1 SN0_R_S1
#define R_S2 SN0_R_S2
#define R_S3 19
#define OPC_DADDIU 25

enum Shape { MID_TB, DELAY_SLOT, SAME_TB_BASE };

typedef struct Phase {
    enum Shape shape;
    uint64_t address;      /* what the loop loads from */
    bool timer;            /* the loads read the CRIME timer */
    bool rewinds;          /* the load is expected to rewind each time */
    unsigned int load_at;  /* ROM offset of the load */
    unsigned int first;    /* instructions from the timer write to load 0 */
    unsigned int stride;   /* instructions between two loads */
    unsigned int result0;  /* index of load 0 in the results array */
} Phase;

static const Phase phase_table[] = {
    /* Load in the middle of a TB, base set before the TB was translated. */
    { MID_TB, KSEG1_CRIME, true, false },
    /* Load in a branch delay slot: always the last insn of its TB. */
    { DELAY_SLOT, KSEG1_CRIME, true, false },
    /* Base register written in the same TB: the hint cannot see it. */
    { SAME_TB_BASE, KSEG1_CRIME, true, true },
    /* xkphys uncached and uncached accelerated are hinted. */
    { MID_TB, XKPHYS(2), true, false },
    { MID_TB, XKPHYS(7), true, false },
    /* Cached xkphys is not: the load still rewinds, with the same value. */
    { MID_TB, XKPHYS(3), true, true },
    { MID_TB, XKPHYS(5), true, true },
    /* Uncached RAM is not MMIO: no rewind, and the TB is not cut. */
    { MID_TB, KSEG1_RAM, false, false },
    /* The O2's uncached view aliases RAM in the xkphys windows. */
    { MID_TB, XKPHYS_RAM(2), false, false },
    { MID_TB, XKPHYS_RAM(7), false, false },
};
#define PHASES ARRAY_SIZE(phase_table)

/* Zero the timer, then branch to the loop so it starts its own TB. */
static void emit_phase_setup(SN0Image *p, unsigned int phase)
{
    unsigned int jump;

    sn0_emit_li64(p, R_A1, phase_table[phase].address);
    sn0_emit_i(p, OPC_DADDIU, R_S0, R_S1, RESULTS + phase * PHASE_STRIDE);
    sn0_emit_i(p, SN0_OPC_ORI, 0, R_S2, LOOPS);
    sn0_emit(p, mips_sd(0, R_A1, 0));
    jump = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, jump, p->pos);
}

static void emit_phase(SN0Image *p, unsigned int i, Phase *ph)
{
    unsigned int jump;

    *ph = phase_table[i];
    emit_phase_setup(p, i);
    switch (ph->shape) {
    case MID_TB:
        sn0_emit_i(p, OPC_DADDIU, R_S2, R_S2, -1);
        sn0_emit_i(p, OPC_DADDIU, R_S1, R_S1, 8);
        ph->load_at = p->pos;
        sn0_emit(p, mips_ld(R_T0, R_A1, 0));
        sn0_emit_i(p, SN0_OPC_SD, R_S1, R_T0, -8);
        jump = sn0_emit_branch(p, SN0_OPC_BNE, R_S2, 0);
        sn0_patch_branch(p, jump, ph->load_at - 8);
        ph->first = 5;
        ph->stride = 6;
        ph->result0 = 0;
        break;
    case DELAY_SLOT:
        jump = p->pos;
        sn0_emit_i(p, SN0_OPC_SD, R_S1, R_T0, 0);
        sn0_emit_i(p, OPC_DADDIU, R_S1, R_S1, 8);
        sn0_emit_i(p, OPC_DADDIU, R_S2, R_S2, -1);
        sn0_emit_i(p, SN0_OPC_BNE, R_S2, 0, 0);
        ph->load_at = p->pos;
        sn0_emit(p, mips_ld(R_T0, R_A1, 0));
        sn0_patch_branch(p, ph->load_at - 4, jump);
        sn0_emit_i(p, SN0_OPC_SD, R_S1, R_T0, 0);
        ph->first = 7;
        ph->stride = 5;
        ph->result0 = 1;
        break;
    case SAME_TB_BASE:
        jump = p->pos;
        sn0_emit_or(p, R_T1, R_S3, 0);
        sn0_emit_i(p, OPC_DADDIU, R_S2, R_S2, -1);
        sn0_emit_i(p, OPC_DADDIU, R_S1, R_S1, 8);
        ph->load_at = p->pos;
        sn0_emit(p, mips_ld(R_T0, R_T1, 0));
        sn0_emit_i(p, SN0_OPC_SD, R_S1, R_T0, -8);
        sn0_patch_branch(p, sn0_emit_branch(p, SN0_OPC_BNE, R_S2, 0), jump);
        ph->first = 6;
        ph->stride = 7;
        ph->result0 = 0;
        break;
    }
}

static void build_image(SN0Image *p, Phase *ph)
{
    /* KX is needed for xkphys; t1 stays zero until the same-TB-base loop. */
    sn0_emit_li(p, R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, R_T0, 12);
    sn0_emit_li(p, R_S0, STATE_GUEST);
    sn0_emit_li64(p, R_S3, KSEG1_CRIME);

    for (unsigned int i = 0; i < PHASES; i++) {
        emit_phase(p, i, &ph[i]);
    }

    sn0_emit_i(p, SN0_OPC_ORI, 0, R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, R_S0, R_T0, DONE);
    sn0_patch_branch(p, sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0), PARK);
    p->pos = PARK;
    sn0_emit_park(p);
}

/* The CRIME timer counts 66,666,666 Hz from the write; one insn is 8 ns. */
static uint32_t timer_after(unsigned int insns)
{
    return (uint64_t)(insns * 8) * 66666666 / 1000000000;
}

static unsigned int count_log(const char *log, const char *needle)
{
    unsigned int n = 0;

    for (const char *s = strstr(log, needle); s; s = strstr(s + 1, needle)) {
        n++;
    }
    return n;
}

static unsigned int count_rewinds(const char *log, unsigned int rom_offset)
{
    g_autofree char *needle = g_strdup_printf(
        "rewound execution of TB to %016" PRIx64, ROM_VIRT + rom_offset);

    return count_log(log, needle);
}

/* TBs that start at the insn after the load, from the "Trace" lines. */
static unsigned int count_tb_starts(const char *log, unsigned int rom_offset)
{
    g_autofree char *needle = g_strdup_printf(
        "/%016" PRIx64 "/", ROM_VIRT + rom_offset + 4);

    return count_log(log, needle);
}

static void test_timer_read(void)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    Phase ph[PHASES];
    SgiWait wait;
    QTestState *qts;
    int fd;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    build_image(image, ph);
    path = sn0_image_write(image, "o2-timer-read");
    fd = g_file_open_tmp("o2-timer-read-log-XXXXXX", &log_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-M o2,register-test-profile=on,password-clear-input=0,"
                      "rom-image=%s,rom-size=524288,"
                      "rom-offset=0,rom-pad-byte=238 "
                      "-cpu R10000 -m 64M -nodefaults "
                      "-accel tcg,thread=single -S "
                      "-icount shift=3,align=off,sleep=off "
                      "-d exec,nochain -dfilter 0x%" PRIx64 "..0x%" PRIx64
                      " -D %s",
                      path, ROM_VIRT, ROM_VIRT + PARK - 4, log_path);
    unlink(path);
    qtest_writel(qts, STATE_FULL + DONE, 0);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "CRIME timer read loops");
    while (qtest_readl(qts, STATE_FULL + DONE) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");

    for (unsigned int i = 0; i < PHASES; i++) {
        for (unsigned int j = 0; ph[i].timer && j < LOOPS; j++) {
            uint64_t got = qtest_readq(qts, STATE_FULL + RESULTS +
                                       i * PHASE_STRIDE +
                                       (ph[i].result0 + j) * 8);

            g_assert_cmphex(got, ==,
                            timer_after(ph[i].first + j * ph[i].stride));
        }
    }
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    for (unsigned int i = 0; i < PHASES; i++) {
        g_test_message("phase %u", i);
        g_assert_cmpuint(count_rewinds(log, ph[i].load_at), ==,
                         ph[i].rewinds ? LOOPS : 0);
        if (ph[i].shape == MID_TB) {
            g_assert_cmpuint(count_tb_starts(log, ph[i].load_at), ==,
                             ph[i].timer ? LOOPS : 0);
        }
    }
    g_assert_cmpint(unlink(log_path), ==, 0);
}

#define DELAY_PASSES 50000

/* Time DELAY_PASSES of a loop of @nops no-ops twice, and store the second. */
static uint32_t time_delay_loop(const char *options, unsigned int nops,
                                bool page_end)
{
    g_autofree SN0Image *p = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    unsigned int twice, loop;
    uint32_t ticks;
    SgiWait wait;
    QTestState *qts;

    sn0_emit_li(p, R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, R_T0, 12);
    sn0_emit_li(p, R_S0, STATE_GUEST);
    sn0_emit_li64(p, R_A1, KSEG1_CRIME);
    sn0_emit_i(p, SN0_OPC_ORI, 0, R_S2, 2);
    twice = p->pos;
    /* Time spent outside the loop is not time in its next run. */
    sn0_emit_li(p, R_T0, 100000);
    loop = p->pos;
    sn0_emit_i(p, OPC_DADDIU, R_T0, R_T0, -1);
    sn0_patch_branch(p, sn0_emit_branch(p, SN0_OPC_BNE, R_T0, 0), loop);
    sn0_emit_li(p, R_S1, DELAY_PASSES);
    /* With @page_end the branch ends its page: the slot is a new block. */
    while (page_end && (p->pos + 4 + nops * 4) % 0x1000 != 0xffc) {
        sn0_emit(p, 0);
    }
    sn0_emit(p, mips_sd(0, R_A1, 0));
    loop = p->pos;
    for (unsigned int i = 0; i < nops; i++) {
        sn0_emit(p, 0);
    }
    sn0_emit_i(p, SN0_OPC_BNE, R_S1, 0, 0);
    sn0_emit_i(p, OPC_DADDIU, R_S1, R_S1, -1);
    sn0_patch_branch(p, p->pos - 8, loop);
    sn0_emit(p, mips_ld(R_T0, R_A1, 0));
    sn0_emit_i(p, SN0_OPC_SW, R_S0, R_T0, RESULTS);
    sn0_emit_i(p, OPC_DADDIU, R_S2, R_S2, -1);
    sn0_patch_branch(p, sn0_emit_branch(p, SN0_OPC_BNE, R_S2, 0), twice);
    sn0_emit_i(p, SN0_OPC_ORI, 0, R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, R_S0, R_T0, DONE);
    sn0_patch_branch(p, sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0), PARK);
    g_assert_cmpuint(p->pos, <=, PARK);
    p->pos = PARK;
    sn0_emit_park(p);

    path = sn0_image_write(p, "o2-delay-loop");
    /* The board machine takes only a whole flash. */
    g_assert_cmpint(truncate(path, 512 * KiB), ==, 0);
    qts = qtest_initf("-M o2,%s,password-clear-input=0,"
                      "rom-image=%s,rom-size=524288,"
                      "rom-offset=0,rom-pad-byte=238 "
                      "-m 64M -nodefaults -accel tcg -S", options, path);
    unlink(path);
    qtest_writel(qts, STATE_FULL + DONE, 0);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "delay loop");
    while (qtest_readl(qts, STATE_FULL + DONE) != 1) {
        sgi_wait_pause(&wait, 1000);
    }
    ticks = qtest_readl(qts, STATE_FULL + RESULTS);
    qtest_quit(qts);
    g_test_message("%s nops %u page_end %d: %u ticks", options, nops, page_end,
                   ticks);
    return ticks;
}

/* IRIX's delay loop takes the processor's cycles, not the host's. */
static void test_delay_loop(void)
{
    static const struct {
        const char *options;
        unsigned int pass_ns;
        bool page_end;
    } loops[] = {
        { "register-test-profile=on", 15, false },
        { "processor=r5000-200mhz-1mb", 45, false },
        /* Unpaced, this costs the host more than an R10000's 15 ns. */
        { "processor=r5000-200mhz-1mb", 45, true },
    };

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    for (unsigned int i = 0; i < ARRAY_SIZE(loops); i++) {
        uint32_t ticks = time_delay_loop(loops[i].options, 7,
                                         loops[i].page_end);

        /* The timer ticks every 15 ns; the first pass is not paced. */
        g_assert_cmpuint(ticks, >=,
                         (DELAY_PASSES - 100) * loops[i].pass_ns / 15);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/o2/timer-read/icount", test_timer_read);
    qtest_add_func("/o2/timer-read/delay-loop", test_delay_loop);
    return g_test_run();
}
