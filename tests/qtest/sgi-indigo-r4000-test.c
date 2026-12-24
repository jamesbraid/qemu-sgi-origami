/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo's memory map and reset fetch, and refused launches. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"
#include "sgi-launch.h"

#define PROM_BASE   UINT64_C(0x1fc00000)
#define PROM_SIZE   524288
#define RAM_BASE    UINT64_C(0x08000000)
#define CONFIG_SC   (1u << 17)
#define MC_BASE     UINT64_C(0x1fa00000)
#define INT2_BASE   UINT64_C(0x1fb801c0)
#define HPC1_BASE   UINT64_C(0x1fb80000)

/* Map 128 MiB at 0x08000000, store three words, load an unmapped address. */
static const uint32_t reset_code[] = {
    0x3c18bfa0,     /* lui   t8, 0xbfa0      kseg1 view of the controller */
    0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
    0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
    0x3c08a800,     /* lui   t0, 0xa800      kseg1 view of RAM_BASE */
    0x3c09600d,     /* lui   t1, 0x600d */
    0x3529f00d,     /* ori   t1, t1, 0xf00d */
    0xad090000,     /* sw    t1, 0(t0) */
    0x3c0aa000,     /* lui   t2, 0xa000      kseg1 view of physical 0 */
    0x3c0bcafe,     /* lui   t3, 0xcafe */
    0x356bbabe,     /* ori   t3, t3, 0xbabe */
    0xad4b0010,     /* sw    t3, 0x10(t2) */
    0x3c0ca010,     /* lui   t4, 0xa010 */
    0x8d8d0000,     /* lw    t5, 0(t4)       bus error */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* Map bank 0, enable IP2, store a marker and spin for the interrupt. */
static const uint32_t irq_code[] = {
    0x3c18bfa0,     /* lui   t8, 0xbfa0      kseg1 view of the controller */
    0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
    0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
    0x3c08a800,     /* lui   t0, 0xa800      kseg1 view of RAM_BASE */
    0x3c090040,     /* lui   t1, 0x0040 */
    0x35290401,     /* ori   t1, t1, 0x0401  Status: BEV, IM2, IE */
    0x40896000,     /* mtc0  t1, $12 */
    0x3c0a600d,     /* lui   t2, 0x600d */
    0x354af00d,     /* ori   t2, t2, 0xf00d */
    0xad0a0000,     /* sw    t2, 0(t0) */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* A fill DMA with its interrupt enabled; stores Cause at three points. */
static const uint32_t dma_irq_code[] = {
    0x3c18bfa0,     /* lui   t8, 0xbfa0      the memory controller */
    0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
    0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
    0x3c090010,     /* lui   t1, 0x10 */
    0x35290012,     /* ori   t1, t1, 0x12   cpuctrl0: reset value, INT_EN clear */
    0xaf090004,     /* sw    t1, 4(t8) */
    0x3c0abfb8,     /* lui   t2, 0xbfb8      the first HPC1 */
    0x340c0010,     /* ori   t4, zero, 0x10 */
    0xa14c01c7,     /* sb    t4, 0x1c7(t2)   INT2 local 0 mask: bit 4 */
    0x3c0b0040,     /* lui   t3, 0x40 */
    0x356b0400,     /* ori   t3, t3, 0x400  Status: BEV, IM2, interrupts off */
    0x408b6000,     /* mtc0  t3, $12 */
    0x00000000,     /* nop */
    0x3c08a800,     /* lui   t0, 0xa800      kseg1 view of RAM_BASE */
    0x340d0010,     /* ori   t5, zero, 0x10 */
    0xaf0d016c,     /* sw    t5, 0x16c(t8)   dma_ctl: interrupt enable */
    0xaf000164,     /* sw    zero, 0x164(t8) dma_cause: 0 */
    0x3c0d0800,     /* lui   t5, 0x800 */
    0x35ad0100,     /* ori   t5, t5, 0x100 */
    0xaf0d2004,     /* sw    t5, 0x2004(t8)  dma_memadr */
    0x340d005a,     /* ori   t5, zero, 0x5a */
    0xaf0d2034,     /* sw    t5, 0x2034(t8)  dma_mode: fill */
    0x3c0d0001,     /* lui   t5, 1 */
    0xaf0d201c,     /* sw    t5, 0x201c(t8)  dma_stride: zoom 1 */
    0x3c0d0001,     /* lui   t5, 1 */
    0x35ad0020,     /* ori   t5, t5, 0x20 */
    0xaf0d2014,     /* sw    t5, 0x2014(t8)  dma_size: one line of 32 bytes */
    0x3c0da5a5,     /* lui   t5, 0xa5a5 */
    0x35ada5a5,     /* ori   t5, t5, 0xa5a5 */
    0xaf0d202c,     /* sw    t5, 0x202c(t8)  dma_gio_adrs: the fill, and the start */
    0x8f0e204c,     /* lw    t6, 0x204c(t8)  dma_run */
    0x31ce0040,     /* andi  t6, t6, 0x40    running */
    0x15c0fffd,     /* bnez  t6, -3        wait for the fill */
    0x00000000,     /* nop */
    0x400f6800,     /* mfc0  t7, $13         Cause at completion */
    0xad0f0040,     /* sw    t7, 0x40(t0) */
    0x00000000,     /* nop */
    0x00000000,     /* nop */
    0x00000000,     /* nop */
    0x00000000,     /* nop */
    0x400f6800,     /* mfc0  t7, $13         Cause a while later */
    0xad0f0044,     /* sw    t7, 0x44(t0) */
    0xaf000164,     /* sw    zero, 0x164(t8) dma_cause: 0 */
    0x00000000,     /* nop */
    0x00000000,     /* nop */
    0x00000000,     /* nop */
    0x00000000,     /* nop */
    0x400f6800,     /* mfc0  t7, $13         Cause after the clear */
    0xad0f0048,     /* sw    t7, 0x48(t0) */
    0x3c0c600d,     /* lui   t4, 0x600d */
    0x358cf00d,     /* ori   t4, t4, 0xf00d */
    0xad0c0000,     /* sw    t4, 0(t0)       done */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* Reads Config, writes it, reads it again and stores both reads in RAM. */
static const uint32_t config_code[] = {
    0x3c18bfa0,     /* lui   t8, 0xbfa0      kseg1 view of the controller */
    0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
    0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
    0x3c08a800,     /* lui   t0, 0xa800      kseg1 view of RAM_BASE */
    0x40098000,     /* mfc0  t1, $16         Config */
    0xad090040,     /* sw    t1, 0x40(t0) */
    0x240a0007,     /* li    t2, 7           every bit a guest may write */
    0x408a8000,     /* mtc0  t2, $16 */
    0x00000000,     /* nop */
    0x400b8000,     /* mfc0  t3, $16 */
    0xad0b0044,     /* sw    t3, 0x44(t0) */
    0x3c0c600d,     /* lui   t4, 0x600d */
    0x358cf00d,     /* ori   t4, t4, 0xf00d */
    0xad0c0000,     /* sw    t4, 0(t0)       done */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* The PROM's speed test: a counted loop between two looks at counter 2. */
static const uint32_t speed_code[] = {
    0x3c18bfa0,     /* lui   t8, 0xbfa0     kseg1 view of the controller */
    0x3c193f20,     /* lui   t9, 0x3f20     bank 0: valid, 128 MiB */
    0xaf1900c4,     /* sw    t9, 0xc4(t8)   memory configuration 0 */
    0x3c08a800,     /* lui   t0, 0xa800     kseg1 view of RAM_BASE */
    0x3c11bfb8,     /* lui   s1, 0xbfb8     the first HPC1 */
    0x24100001,     /* li    s0, 1          time the loop twice, keep the second */
    0x240d0200,     /* li    t5, 512 */
    0x240900b4,     /* li    t1, 0xb4 */
    0xa22901ff,     /* sb    t1, 0x1ff(s1)  counter 2: mode 2, both bytes */
    0x24090010,     /* li    t1, 0x10 */
    0xa22901fb,     /* sb    t1, 0x1fb(s1)  count 10000 */
    0x24090027,     /* li    t1, 0x27 */
    0xa22901fb,     /* sb    t1, 0x1fb(s1) */
    0x1da0ffff,     /* bgtz  t5, . */
    0x25adffff,     /* addiu t5, t5, -1 */
    0x24090080,     /* li    t1, 0x80 */
    0xa22901ff,     /* sb    t1, 0x1ff(s1)  latch counter 2 */
    0x922b01fb,     /* lbu   t3, 0x1fb(s1) */
    0x922c01fb,     /* lbu   t4, 0x1fb(s1) */
    0x1600fff2,     /* bnez  s0, -14 */
    0x2610ffff,     /* addiu s0, s0, -1 */
    0xad0b0040,     /* sw    t3, 0x40(t0) */
    0xad0c0044,     /* sw    t4, 0x44(t0) */
    0x3c09600d,     /* lui   t1, 0x600d */
    0x3529f00d,     /* ori   t1, t1, 0xf00d */
    0xad090000,     /* sw    t1, 0(t0)      done */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* The general exception vector with BEV set: store a word and spin. */
static const uint32_t vector_code[] = {
    0x3c0ea800,     /* lui   t6, 0xa800 */
    0x3c0fe0e0,     /* lui   t7, 0xe0e0 */
    0x35efe0e0,     /* ori   t7, t7, 0xe0e0 */
    0xadcf0020,     /* sw    t7, 0x20(t6) */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

static char *write_code_prom(const char *dir, const char *name,
                             uint64_t size, const uint32_t *code,
                             size_t words)
{
    g_autofree uint8_t *image = g_malloc0(size);
    char *path = g_build_filename(dir, name, NULL);

    for (size_t i = 0; i < words; i++) {
        stl_be_p(image + 4 * i, code[i]);
    }
    for (size_t i = 0; i < ARRAY_SIZE(vector_code); i++) {
        stl_be_p(image + 0x380 + 4 * i, vector_code[i]);
    }
    stl_be_p(image + size - 4, 0x12345678);
    g_assert_true(g_file_set_contents(path, (char *)image, size, NULL));
    return path;
}

static char *write_prom(const char *dir, const char *name, uint64_t size)
{
    return write_code_prom(dir, name, size, reset_code,
                           ARRAY_SIZE(reset_code));
}

static void poll_word(QTestState *qts, uint64_t addr, uint32_t want)
{
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    while (qtest_readl(qts, addr) != want &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, addr), ==, want);
}

static void test_map_and_reset_fetch(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_prom(dir, "prom.bin", PROM_SIZE);
    QTestState *qts;

    qts = qtest_initf("-M indigo -bios %s -accel tcg -S", prom);
    g_assert_cmphex(qtest_readl(qts, PROM_BASE), ==, reset_code[0]);
    g_assert_cmphex(qtest_readl(qts, PROM_BASE + PROM_SIZE - 4), ==,
                    0x12345678);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* The fetch at 0xbfc00000 ran, stored to RAM and to its alias at 0. */
    poll_word(qts, RAM_BASE, 0x600df00d);
    poll_word(qts, 0x10, 0xcafebabe);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x10), ==, 0xcafebabe);
    /* The unmapped load bus-errors into the vector, which stores a word. */
    poll_word(qts, RAM_BASE + 0x20, 0xe0e0e0e0);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* INT2's output reaches IP2 whatever the MC's interrupt-enable bit says. */
static void test_mc_int2_wiring(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_code_prom(dir, "irq.bin", PROM_SIZE,
                                            irq_code, ARRAY_SIZE(irq_code));
    QTestState *qts;

    qts = qtest_initf("-M indigo -bios %s -accel tcg -S", prom);
    /* Local 0 bit 0 asserted and unmasked, before the processor runs. */
    qtest_writeb(qts, INT2_BASE + 0x07, 0x01);
    qtest_set_irq_in(qts, "/machine/int2", NULL, 0, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    /* The bit is clear, as the MC resets, and the interrupt is taken. */
    poll_word(qts, RAM_BASE + 0x20, 0xe0e0e0e0);
    g_assert_cmphex(qtest_readl(qts, MC_BASE + 0x04) & 0x2000, ==, 0);
    /* The bank word the program stored reads back through the MC. */
    g_assert_cmphex(qtest_readl(qts, MC_BASE + 0xc4), ==, 0x3f200000);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* The graphics window reads 0; an empty option slot bus-errors a read. */
static const uint32_t gio_code[] = {
    0x3c18bfa0,     /* lui   t8, 0xbfa0      kseg1 view of the controller */
    0x3c193f20,     /* lui   t9, 0x3f20      bank 0: valid, 128 MiB */
    0xaf1900c4,     /* sw    t9, 0xc4(t8)    memory configuration 0 */
    0x3c08a800,     /* lui   t0, 0xa800      kseg1 view of RAM_BASE */
    0x3c0cbf06,     /* lui   t4, 0xbf06 */
    0x358ca07c,     /* ori   t4, t4, 0xa07c  the GR2 probe address */
    0x3c0ddead,     /* lui   t5, 0xdead */
    0x8d8d0000,     /* lw    t5, 0(t4)       completes with 0 */
    0xad8d0000,     /* sw    t5, 0(t4) */
    0xad0d0030,     /* sw    t5, 0x30(t0)    the value read */
    0x3c0e600d,     /* lui   t6, 0x600d */
    0x35cef00d,     /* ori   t6, t6, 0xf00d */
    0xad0e0034,     /* sw    t6, 0x34(t0)    the window did not fault */
    0x3c0cbf40,     /* lui   t4, 0xbf40      the first option slot */
    0xad8d0000,     /* sw    t5, 0(t4)       accepted */
    0xad0e0038,     /* sw    t6, 0x38(t0)    the write did not fault */
    0x8d8d0000,     /* lw    t5, 0(t4)       bus error */
    0x1000ffff,     /* b     . */
    0x00000000,     /* nop */
};

/* A fill DMA's completion holds IP2 up until dma_cause is written 0. */
static void test_dma_interrupt_reaches_ip2(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_code_prom(dir, "dma.bin", PROM_SIZE,
                                            dma_irq_code,
                                            ARRAY_SIZE(dma_irq_code));
    QTestState *qts = qtest_initf("-M indigo -bios %s -accel tcg", prom);

    poll_word(qts, RAM_BASE, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x40) & 0x400, ==, 0x400);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x44) & 0x400, ==, 0x400);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x48) & 0x400, ==, 0);
    /* The fill wrote its constant. */
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x100), ==, 0xa5a5a5a5);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static void test_gio_windows(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_code_prom(dir, "gio.bin", PROM_SIZE,
                                            gio_code, ARRAY_SIZE(gio_code));
    QTestState *qts;

    qts = qtest_initf("-M indigo -bios %s -accel tcg -S", prom);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    poll_word(qts, RAM_BASE + 0x20, 0xe0e0e0e0);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x30), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x34), ==, 0x600df00d);
    g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x38), ==, 0x600df00d);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static bool hpc1_present(QTestState *qts, const char *name)
{
    g_autofree char *path = g_strdup_printf("/machine/%s", name);
    QDict *resp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                            "{'path': %s, 'property': 'present'}}", path);
    bool present = qdict_get_bool(resp, "return");

    qobject_unref(resp);
    return present;
}

/* Config.SC (bit 17) reads 0 from reset and a write cannot set it. */
static void test_config_secondary_cache(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_code_prom(dir, "config.bin", PROM_SIZE,
                                            config_code,
                                            ARRAY_SIZE(config_code));
    QTestState *qts = qtest_initf("-M indigo -bios %s -accel tcg", prom);

    for (int pass = 0; pass < 2; pass++) {
        poll_word(qts, RAM_BASE, 0x600df00d);
        g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x40) & CONFIG_SC, ==, 0);
        g_assert_cmphex(qtest_readl(qts, RAM_BASE + 0x44) & CONFIG_SC, ==, 0);
        qtest_writel(qts, RAM_BASE, 0);
        qtest_writel(qts, RAM_BASE + 0x40, CONFIG_SC);
        qtest_writel(qts, RAM_BASE + 0x44, CONFIG_SC);
        qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    }
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/*
 * The loop takes the R4000's four cycles a pass at 100 MHz, not the host's:
 * the PROM divides by a constant that is 0 for fewer than 6 ticks.
 */
static void test_timed_loop(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_code_prom(dir, "speed.bin", PROM_SIZE,
                                            speed_code, ARRAY_SIZE(speed_code));
    QTestState *qts = qtest_initf("-M indigo -bios %s -accel tcg", prom);
    uint32_t left;

    poll_word(qts, RAM_BASE, 0x600df00d);
    left = qtest_readl(qts, RAM_BASE + 0x40) |
           qtest_readl(qts, RAM_BASE + 0x44) << 8;
    g_assert_cmpuint(10000 - left, >=, 20);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static uint32_t cpu_config0(QTestState *qts)
{
    g_autofree char *regs = qtest_hmp(qts, "info registers");
    const char *at = strstr(regs, "Config0 0x");

    g_assert_nonnull(at);
    return g_ascii_strtoull(at + strlen("Config0 0x"), NULL, 16);
}

/* Config.SC stays 1 on a board that does not ask for the R4000SC. */
static void test_cpu_secondary_cache_property(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *bios = write_prom(dir, "bios.bin", 4096);

    for (int fitted = 0; fitted < 2; fitted++) {
        QTestState *qts = qtest_initf("-M malta -cpu R4000%s -bios %s -S "
                                      "-accel tcg",
                                      fitted ? ",r4000-sc=on" : "",
                                      bios);

        g_assert_cmphex(cpu_config0(qts) & CONFIG_SC, ==,
                        fitted ? 0 : CONFIG_SC);
        qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
        g_assert_cmphex(cpu_config0(qts) & CONFIG_SC, ==,
                        fitted ? 0 : CONFIG_SC);
        qtest_quit(qts);
    }
    unlink(bios);
    rmdir(dir);
}

/* The first HPC1 is built and answers; the other two slots are empty. */
static void test_hpc1_slots(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_prom(dir, "prom.bin", PROM_SIZE);
    QTestState *qts = qtest_initf("-M indigo -bios %s -accel tcg -S",
                                  prom);

    g_assert_true(hpc1_present(qts, "hpc1"));
    g_assert_false(hpc1_present(qts, "hpc1-second"));
    g_assert_false(hpc1_present(qts, "hpc1-third"));
    g_assert_cmphex(qtest_readl(qts, HPC1_BASE + 0xc0), ==, 0);
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

/* The machine's property @name as qom-get returns it, as a string. */
static char *machine_prop(QTestState *qts, const char *name)
{
    QDict *resp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                            "{'path': '/machine', 'property': %s}}", name);
    QObject *value = qdict_get(resp, "return");
    char *text;

    g_assert_nonnull(value);
    if (qobject_type(value) == QTYPE_QSTRING) {
        text = g_strdup(qstring_get_str(qobject_to(QString, value)));
    } else {
        text = g_strdup_printf("%" PRId64,
                               qnum_get_int(qobject_to(QNum, value)));
    }
    qobject_unref(resp);
    return text;
}

/* The standard identity inputs exist, are stored and read back. */
static void test_identity_inputs(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_prom(dir, "prom.bin", PROM_SIZE);
    g_autofree char *got = NULL;
    QTestState *qts;

    qts = qtest_initf("-M indigo,emu-id=42 -bios %s -accel tcg -S", prom);
    got = machine_prop(qts, "emu-id");
    g_assert_cmpstr(got, ==, "42");
    g_free(got);
    got = machine_prop(qts, "hostids");
    g_assert_cmpstr(got, ==, "69e102a0");
    qtest_quit(qts);

    qts = qtest_initf("-M indigo,hostid=69aabbcc,mac=08:00:69:aa:bb:cc "
                      "-bios %s -accel tcg -S", prom);
    g_free(got);
    got = machine_prop(qts, "hostid");
    g_assert_cmpstr(got, ==, "69aabbcc");
    g_free(got);
    got = machine_prop(qts, "mac");
    g_assert_cmpstr(got, ==, "08:00:69:aa:bb:cc");
    qtest_quit(qts);
    unlink(prom);
    rmdir(dir);
}

static char *write_zeroes(const char *dir, const char *name, size_t size)
{
    g_autofree char *image = g_malloc0(size);
    char *path = g_build_filename(dir, name, NULL);

    g_assert_true(g_file_set_contents(path, image, size, NULL));
    return path;
}

/* The catalogue's EEPROM store binds as nvram0, and only at its size. */
static void test_nvram_store(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_prom(dir, "prom.bin", PROM_SIZE);
    g_autofree char *store = write_zeroes(dir, "nvram.bin", 256);
    g_autofree char *short_store = write_zeroes(dir, "short.bin", 128);
    g_autofree char *got = NULL;
    g_autofree char *good_args = g_strdup_printf(
        "-M indigo,nvram0=nv -bios %s -accel tcg -S "
        "-blockdev driver=file,node-name=nv,filename=%s", prom, store);
    const char *wrong[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,nvram0=nv", "-bios",
        prom, "-blockdev", NULL, "-display", "none", "-S", "-qmp", "stdio",
        NULL,
    };
    g_autofree char *wrong_node = g_strdup_printf(
        "driver=file,node-name=nv,filename=%s", short_store);
    QTestState *qts = qtest_init(good_args);

    got = machine_prop(qts, "nvram0");
    g_assert_cmpstr(got, ==, "nv");
    qtest_quit(qts);

    wrong[6] = wrong_node;
    assert_qtest_launch_rejected(wrong, "nvram0 is 128 bytes; it must be "
                                 "exactly 256");
    unlink(prom);
    unlink(store);
    unlink(short_store);
    rmdir(dir);
}

static void test_refusals(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-indigo-r4000-XXXXXX", NULL);
    g_autofree char *prom = write_prom(dir, "prom.bin", PROM_SIZE);
    g_autofree char *small = write_prom(dir, "small.bin", PROM_SIZE / 2);
    const char *none[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-display", "none", "-S",
        "-qmp", "stdio", NULL,
    };
    const char *wrong[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", small,
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *emu_id[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,emu-id=4096", "-bios",
        prom,
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *aud1[] = {
        qtest_qemu_binary(NULL), "-M", "indigo,aud1=on", "-bios", prom,
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *kernel[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom, "-kernel",
        prom, "-display", "none", "-S", "-qmp", "stdio", NULL,
    };
    const char *memory[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", prom, "-m",
        "48M",
        "-display", "none", "-S", "-qmp", "stdio", NULL,
    };

    assert_qtest_launch_rejected(none,
                                 "indigo: no boot PROM: pass -bios");
    assert_qtest_launch_rejected(wrong, "indigo: the boot PROM must be "
                                 "524288 bytes");
    assert_qtest_launch_rejected(emu_id, "emu-id must be 0 to 4095");
    assert_qtest_launch_rejected(aud1, "aud1 is the IP12 board's setting: "
                                 "give -cpu R3000A to build that board");
    assert_qtest_launch_rejected(kernel,
                                 "indigo does not support -kernel");
    assert_qtest_launch_rejected(memory, "indigo: memory must be one of "
                                 "4, 8, 16, 32, 64, 128 MiB");
    unlink(prom);
    unlink(small);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-indigo-r4000/map-and-reset-fetch",
                   test_map_and_reset_fetch);
    qtest_add_func("/sgi-indigo-r4000/mc-int2-wiring", test_mc_int2_wiring);
    qtest_add_func("/sgi-indigo-r4000/dma-interrupt-ip2",
                   test_dma_interrupt_reaches_ip2);
    qtest_add_func("/sgi-indigo-r4000/gio-windows", test_gio_windows);
    qtest_add_func("/sgi-indigo-r4000/config-secondary-cache",
                   test_config_secondary_cache);
    qtest_add_func("/sgi-indigo-r4000/timed-loop", test_timed_loop);
    qtest_add_func("/sgi-indigo-r4000/cpu-secondary-cache-property",
                   test_cpu_secondary_cache_property);
    qtest_add_func("/sgi-indigo-r4000/hpc1-slots", test_hpc1_slots);
    qtest_add_func("/sgi-indigo-r4000/identity-inputs", test_identity_inputs);
    qtest_add_func("/sgi-indigo-r4000/nvram-store", test_nvram_store);
    qtest_add_func("/sgi-indigo-r4000/refusals", test_refusals);
    return g_test_run();
}
